# NVIDIA shader ISA: SM70 and later (Volta, Turing, Ampere, Ada, Hopper, Blackwell) instruction encodings

This file lists the 128-bit instruction encodings used from Volta (GV100, SM 7.0) onwards: Turing (SM 7.3/7.5), Ampere
(SM 8.0/8.6/8.7), Ada (SM 8.9), Hopper (SM 9.0) and Blackwell (SM 10.x, 12.x). The scheduling control fields are in the
instruction itself; see [ShaderIsa.md](ShaderIsa.md#65-volta-and-later-control-fields). Rows conditioned on the shader model
(for example `sm >= 80`) apply only to those chips. The NAK part covers all of these; the codegen part (GV100 emitter) is
used by the Gallium driver for Volta to Ada.

Codegen emitters change a few bits after writing them (for example the source-1 negate flip of a subtraction); those
adjustments are listed in [ShaderIsa.md](ShaderIsa.md#67-codegen-adjustments-applied-after-a-field-is-encoded) section 6.7
and apply on top of the codegen rows below.

Notation of the NAK tables. Each instruction has one table. A row gives the condition under which it applies
("always", or a test on the operands such as "src1 is a 32-bit immediate that does not fit 20 bits"), the bit range it
writes, counted from bit 0 of the first 32-bit word of the instruction, and what goes there. A bold row is the opcode or the
instruction form. "unused" means the slot is not encoded (left zero, or the zero register where the form needs a register);
"ZERO" means the zero register (RZ, or URZ in a uniform slot). Field names such as `ftz`, `saturate`, `rnd_mode`, `cmp_op` are
the modifiers of the operation; enumerations list each named value and the number written. The section "Helper field
encodings" at the end gives the shared enumerations (comparison operators, texture dimensions, cache operations, memory
types, atomic operations, branch offsets) that the instruction tables refer to by name.

Notation of the codegen tables. These come from the older Gallium compiler (nv50_ir). Each table is one
instruction or one shared field helper. "word 0"/"word 1" are the low and high 32-bit halves of a 64-bit instruction
(word 2 and 3 for 128-bit Volta instructions); a bit number counts from bit 0 of word 0. Where a row says
`emitNEG(pos, src)`, `emitABS(pos, src)`, `emitSAT(pos)`, `emitCC(pos)`, `emitFMZ(pos, v)`, `emitRND(pos)`, `emitGPR(pos, x)`,
`emitCBUF(...)` or `emitIMMD(pos, len, src)`, it means "the named modifier or operand field of the given source at bit pos"
(the shared helper tables at the start define each one). `src0`, `src1`, `src2` are the instruction's sources in order; a
"long immediate" is a 32-bit immediate that does not fit the 19/20-bit short form. Opcode values are written as the full
upper word (for example 0x5c580000 means bits 63:48 = 0x5c58). Where the NAK and codegen tables disagree, the codegen form is
older and may use a different but valid variant of the instruction.

## NAK encodings (SM70 to SM120)

#### FAdd

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x054** via uniform ALU form (dst = dst; src0 = src0; src1 = ZERO; src2 = src1) |
| else if src_is_zero_or_gpr(src1) | 11:0 | **opcode 0x021** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 11:0 | **opcode 0x021** via ALU form (dst = dst; src0 = src0; src1 = ZERO; src2 = src1) |
| always | 77 | saturate |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 80 | ftz |

#### FFma

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x055** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| otherwise | 11:0 | **opcode 0x023** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| always | 76 | dnz |
| always | 77 | saturate |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 80 | ftz |

#### FMnMx

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x050** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| if is_uniform() | 89:87 | min: uniform predicate (UPT = 7) |
| if is_uniform() | 90 | min: invert |
| otherwise | 11:0 | **opcode 0x009** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 89:87 | min: predicate (PT = 7) |
| otherwise | 90 | min: invert |
| always | 65 | false |
| always | 80 | ftz |
| always | 81 | nan |
| always | 82 | xorsign |

#### FMul

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x056** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = ZERO) |
| otherwise | 11:0 | **opcode 0x020** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = ZERO) |
| always | 76 | dnz |
| always | 77 | saturate |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 80 | ftz |
| always | 86:84 | 0x4 |

#### FSet

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x052** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| if is_uniform() | 89:87 | True: uniform predicate (UPT = 7) |
| if is_uniform() | 90 | True: invert |
| otherwise | 11:0 | **opcode 0x00a** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 89:87 | True: predicate (PT = 7) |
| otherwise | 90 | True: invert |
| always | 79:76 | set_float_cmp_op: cmp_op |
| always | 80 | ftz |

#### FSetP

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x053** via uniform ALU form (dst = unused; src0 = src0; src1 = src1; src2 = unused) |
| if is_uniform() | 83:81 | dst: uniform predicate dst (UPT = 7 when unused) |
| if is_uniform() | 86:84 | unused: uniform predicate dst (UPT = 7 when unused) |
| if is_uniform() | 89:87 | accum: uniform predicate (UPT = 7) |
| if is_uniform() | 90 | accum: invert |
| otherwise | 11:0 | **opcode 0x00b** via ALU form (dst = unused; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 83:81 | dst: predicate dst (PT = 7 when unused) |
| otherwise | 86:84 | unused: predicate dst (PT = 7 when unused) |
| otherwise | 89:87 | accum: predicate (PT = 7) |
| otherwise | 90 | accum: invert |
| always | 75:74 | set_pred_set_op: set_op |
| always | 79:76 | set_float_cmp_op: cmp_op |
| always | 80 | ftz |

#### FSwzAdd

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x822** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 31:24 | src0: GPR (RZ = 255) |
| always | 71:64 | src1: GPR (RZ = 255) |
| always | - | where subop = 0x0 |
| for each (i, swz_op) in ops.iter().enumerate() | - | subop \|= swz_op << ((ops.len() - i - 1)  2) |
| always | 39:32 | subop |
| always | 77 | set_tex_ndv: deriv_mode |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 80 | ftz |

#### MuFu

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x108** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused, type src_types()[0]) |
| if e.sm >= 90 | 72 | op_type: F32 = 0, F16 = 1, F64 = not encodable |
| otherwise | 73 | op_type == F16 |
| always | 79:74 | op: Cos = 0, Sin = 1, Exp2 = 2, Log2 = 3, Rcp = 4, Rsq = 5, Rcp64H = 6, Rsq64H = 7, Sqrt = 8, Tanh if e.sm >= 75 = 9, Tanh = not encodable |

#### DAdd

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x029** via ALU form (dst = dst; src0 = src0; src1 = unused; src2 = src1) |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### DFma

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x02b** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### DMul

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x028** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### DSetP

| Condition | Bits | Field |
|---|---|---|
| if src_is_zero_or_gpr(src1) | 11:0 | **opcode 0x02a** via ALU form (dst = unused; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 11:0 | **opcode 0x02a** via ALU form (dst = unused; src0 = src0; src1 = unused; src2 = src1) |
| always | 75:74 | set_pred_set_op: set_op |
| always | 79:76 | set_float_cmp_op: cmp_op |
| always | 83:81 | dst: predicate dst (PT = 7 when unused) |
| always | 86:84 | unused: predicate dst (PT = 7 when unused) |
| always | 89:87 | accum: predicate (PT = 7) |
| always | 90 | accum: invert |

#### HAdd2

| Condition | Bits | Field |
|---|---|---|
| if src_is_zero_or_gpr(src1) | 11:0 | **opcode 0x030** via FP16x2 ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 11:0 | **opcode 0x030** via FP16x2 ALU form (dst = dst; src0 = src0; src1 = unused; src2 = src1) |
| always | 77 | saturate |
| always | 78 | f32 |
| always | 80 | ftz |
| always | 85 | false |

#### HFma2

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x031** via FP16x2 ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| always | 76 | dnz |
| always | 77 | saturate |
| always | 78 | f32 |
| always | 79 | false |
| always | 80 | ftz |
| always | 85 | false |

#### HMul2

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x032** via FP16x2 ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| always | 76 | dnz |
| always | 77 | saturate |
| always | 78 | false |
| always | 79 | false |
| always | 80 | ftz |
| always | 85 | false |

#### HSet2

| Condition | Bits | Field |
|---|---|---|
| if src_is_zero_or_gpr(src1) | 11:0 | **opcode 0x033** via FP16x2 ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 11:0 | **opcode 0x033** via FP16x2 ALU form (dst = dst; src0 = src0; src1 = unused; src2 = src1) |
| always | 65 | false |
| always | 70:69 | set_pred_set_op: set_op |
| always | 71 | true |
| always | 79:76 | set_float_cmp_op: cmp_op |
| always | 80 | ftz |
| always | 89:87 | accum: predicate (PT = 7) |
| always | 90 | accum: invert |

#### HSetP2

| Condition | Bits | Field |
|---|---|---|
| if src_is_zero_or_gpr(src1) | 11:0 | **opcode 0x034** via FP16x2 ALU form (dst = unused; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 11:0 | **opcode 0x034** via FP16x2 ALU form (dst = unused; src0 = src0; src1 = unused; src2 = src1) |
| always | 65 | false |
| always | 70:69 | set_pred_set_op: set_op |
| always | 71 | horizontal |
| always | 79:76 | set_float_cmp_op: cmp_op |
| always | 80 | ftz |
| always | 83:81 | dst0: predicate dst (PT = 7 when unused) |
| always | 86:84 | dst1: predicate dst (PT = 7 when unused) |
| always | 89:87 | accum: predicate (PT = 7) |
| always | 90 | accum: invert |

#### HMnMx2

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x040** via FP16x2 ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| always | 78 | false |
| always | 80 | ftz |
| always | 81 | nan |
| always | 82 | xorsign |
| always | 85 | false |
| always | 89:87 | min: predicate (PT = 7) |
| always | 90 | min: invert |

#### BMsk

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x09b** via uniform ALU form (dst = dst; src0 = pos; src1 = width; src2 = unused) |
| otherwise | 11:0 | **opcode 0x01b** via ALU form (dst = dst; src0 = pos; src1 = width; src2 = unused) |
| always | 75 | wrap |

#### BRev

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x0be** via uniform ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |
| otherwise | 11:0 | **opcode 0x101** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |

#### Flo

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x0bd** via uniform ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |
| otherwise | 11:0 | **opcode 0x100** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |
| always | 83:81 | unused: predicate dst (PT = 7 when unused) |
| always | 74 | return_shift_amount as u8 |
| always | 73 | signed as u8 |
| always | - | where not_mod = matches!(src.src_mod, BNot) |
| always | 63 | not_mod |

#### IAbs

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x04d** via uniform ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |
| otherwise | 11:0 | **opcode 0x013** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |

#### IAdd3

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x090** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| otherwise | 11:0 | **opcode 0x010** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| always | 89:87 | false: predicate (PT = 7) |
| always | 90 | false: invert |
| always | 79:77 | false: predicate (PT = 7) |
| always | 80 | false: invert |
| always | 83:81 | overflow[0]: predicate dst (PT = 7 when unused) |
| always | 86:84 | overflow[1]: predicate dst (PT = 7 when unused) |

#### IAdd3X

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x090** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| if is_uniform() | 89:87 | carry[0]: uniform predicate (UPT = 7) |
| if is_uniform() | 90 | carry[0]: invert |
| if is_uniform() | 79:77 | carry[1]: uniform predicate (UPT = 7) |
| if is_uniform() | 80 | carry[1]: invert |
| otherwise | 11:0 | **opcode 0x010** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| otherwise | 89:87 | carry[0]: predicate (PT = 7) |
| otherwise | 90 | carry[0]: invert |
| otherwise | 79:77 | carry[1]: predicate (PT = 7) |
| otherwise | 80 | carry[1]: invert |
| always | 74 | true |
| always | 83:81 | overflow[0]: predicate dst (PT = 7 when unused) |
| always | 86:84 | overflow[1]: predicate dst (PT = 7 when unused) |

#### IDp4

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x026** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| always | 73 | src_types[0]: U8 = false, I8 = true, _ = not encodable |
| always | 74 | src_types[1]: U8 = false, I8 = true, _ = not encodable |

#### IMad

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x0a4** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| otherwise | 11:0 | **opcode 0x024** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| always | 83:81 | unused: predicate dst (PT = 7 when unused) |
| always | 73 | signed |

#### IMad64

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x0a5** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| otherwise | 11:0 | **opcode 0x025** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| always | 83:81 | unused: predicate dst (PT = 7 when unused) |
| always | 73 | signed |

#### IMnMx

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x085** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| if is_uniform() | 89:87 | min: uniform predicate (UPT = 7) |
| if is_uniform() | 90 | min: invert |
| if is_uniform() | 74 | false |
| if is_uniform() | 79:77 | false: uniform predicate (UPT = 7) |
| if is_uniform() | 80 | false: invert |
| if is_uniform() | 83:81 | unused: uniform predicate dst (UPT = 7 when unused) |
| if is_uniform() | 86:84 | unused: uniform predicate dst (UPT = 7 when unused) |
| otherwise | 11:0 | **opcode 0x017** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 89:87 | min: predicate (PT = 7) |
| otherwise | 90 | min: invert |
| otherwise; if e.sm >= 120 | 74 | false |
| otherwise; if e.sm >= 120 | 79:77 | false: predicate (PT = 7) |
| otherwise; if e.sm >= 120 | 80 | false: invert |
| otherwise; if e.sm >= 120 | 83:81 | unused: predicate dst (PT = 7 when unused) |
| otherwise; if e.sm >= 120 | 86:84 | unused: predicate dst (PT = 7 when unused) |
| always | 73 | cmp_type: U32 = false, I32 = true |

#### ISetP

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x08c** via uniform ALU form (dst = unused; src0 = src0; src1 = src1; src2 = unused) |
| if is_uniform() | 70:68 | low_cmp: uniform predicate (UPT = 7) |
| if is_uniform() | 71 | low_cmp: invert |
| if is_uniform() | 89:87 | accum: uniform predicate (UPT = 7) |
| if is_uniform() | 90 | accum: invert |
| otherwise | 11:0 | **opcode 0x00c** via ALU form (dst = unused; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 70:68 | low_cmp: predicate (PT = 7) |
| otherwise | 71 | low_cmp: invert |
| otherwise | 89:87 | accum: predicate (PT = 7) |
| otherwise | 90 | accum: invert |
| always | 72 | ex |
| always | 73 | cmp_type: U32 = 0, I32 = 1 |
| always | 75:74 | set_pred_set_op: set_op |
| always | 78:76 | set_int_cmp_op: cmp_op |
| always | 83:81 | dst: predicate dst (PT = 7 when unused) |
| always | 86:84 | unused: predicate dst (PT = 7 when unused) |

#### Lea

| Condition | Bits | Field |
|---|---|---|
| always | - | where zero = 0 |
| always | - | where c = if dst_high { |
| if is_uniform() | 11:0 | **opcode 0x091** via uniform ALU form (dst = dst; src0 = a; src1 = b; src2 = c) |
| otherwise | 11:0 | **opcode 0x011** via ALU form (dst = dst; src0 = a; src1 = b; src2 = c) |
| always | 72 | intermediate_mod.is_ineg() |
| always | 79:75 | shift |
| always | 80 | dst_high |
| always | 83:81 | overflow: predicate dst (PT = 7 when unused) |
| always | 74 | false |

#### LeaX

| Condition | Bits | Field |
|---|---|---|
| always | - | where c = if dst_high { |
| if is_uniform() | 11:0 | **opcode 0x091** via uniform ALU form (dst = dst; src0 = a; src1 = b; src2 = c) |
| if is_uniform() | 89:87 | carry: uniform predicate (UPT = 7) |
| if is_uniform() | 90 | carry: invert |
| otherwise | 11:0 | **opcode 0x011** via ALU form (dst = dst; src0 = a; src1 = b; src2 = c) |
| otherwise | 89:87 | carry: predicate (PT = 7) |
| otherwise | 90 | carry: invert |
| always | 72 | intermediate_mod.is_bnot() |
| always | 79:75 | shift |
| always | 80 | dst_high |
| always | 83:81 | overflow: predicate dst (PT = 7 when unused) |
| always | 74 | true |

#### Lop3

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x092** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| if is_uniform() | 89:87 | False: uniform predicate (UPT = 7) |
| if is_uniform() | 90 | False: invert |
| otherwise | 11:0 | **opcode 0x012** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = src2) |
| otherwise | 89:87 | False: predicate (PT = 7) |
| otherwise | 90 | False: invert |
| always | 79:72 | op.lut |
| always | 80 | false |
| always | 83:81 | 7 |

#### PopC

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x0bf** via uniform ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |
| otherwise | 11:0 | **opcode 0x109** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |
| always | - | where not_mod = matches!(src.src_mod, BNot) |
| always | 63 | not_mod |

#### Shf

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x099** via uniform ALU form (dst = dst; src0 = low; src1 = shift; src2 = high) |
| otherwise | 11:0 | **opcode 0x019** via ALU form (dst = dst; src0 = low; src1 = shift; src2 = high) |
| always | 74:73 | data_type: I64 = 0, U64 = 1, I32 = 2, U32 = 3, _ = not encodable |
| always | 75 | wrap |
| always | 76 | right |
| always | 80 | dst_high |

#### F2F

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x5b** via uniform ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused, type src_types()[0]) |
| otherwise | - | where opcode = if src_type.bits() <= 32 && dst_type.bits() <= 32 { |
| otherwise | 11:0 | **opcode opcode** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused, type src_types()[0]) |
| always | 76:75 | (dst_type.bits() / 8).ilog2() |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 80 | ftz |
| always | 85:84 | (src_type.bits() / 8).ilog2() |

#### F2FP

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x0ba** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = ZERO) |
| if is_uniform() | - | where dst_type = F16 |
| if is_uniform() | - | where src_type = F32 |
| if is_uniform() | 76:75 | (dst_type.bits() / 8).ilog2() |
| if is_uniform() | 85:84 | (src_type.bits() / 8).ilog2() |
| otherwise | 11:0 | **opcode 0x03e** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = ZERO) |
| always | 78 | false |
| always | 72 | false |
| always | 80:79 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### F2I

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x5c** via uniform ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused, type src_types()[0]) |
| otherwise | - | where opcode = if src_type.bits() <= 32 && dst_type.bits() <= 32 { |
| otherwise | 11:0 | **opcode opcode** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused, type src_types()[0]) |
| always | 72 | dst_type.is_signed() |
| always | 76:75 | (dst_type.bits() / 8).ilog2() |
| always | 77 | false |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 80 | ftz |
| always | 85:84 | (src_type.bits() / 8).ilog2() |

#### I2F

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x05a** via uniform ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |
| otherwise; if src_type.bits() <= 32 && dst_type.bits() <= 32 | 11:0 | **opcode 0x106** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |
| otherwise; otherwise | 11:0 | **opcode 0x112** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |
| always | 61:60 | 0 |
| always | 74 | src_type.is_signed() |
| always | 76:75 | (dst_type.bits() / 8).ilog2() |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 85:84 | (src_type.bits() / 8).ilog2() |

#### FRnd

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x5d** via uniform ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused, type src_types()[0]) |
| otherwise | - | where opcode = if src_type.bits() <= 32 && dst_type.bits() <= 32 { |
| otherwise | 11:0 | **opcode opcode** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused, type src_types()[0]) |
| always | 85:84 | (src_type.bits() / 8).ilog2() |
| always | 80 | ftz |
| always | 79:78 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 76:75 | (dst_type.bits() / 8).ilog2() |

#### Mov

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0xc82** |
| if is_uniform() | 21:16 | dst: UGPR (URZ = 63; 8 bits on SM100+) |
| if is_uniform() | - | where src = from_src(e, (src), true) |
| if is_uniform() | - | where form = match src { |
| if is_uniform();  is register | - | encode_alu_ureg(reg, Other) |
| if is_uniform();  is register;  is immediate | - | encode_alu_imm(imm) |
| if is_uniform();  is register | 11:9 | form |
| if is_uniform(); otherwise | 11:0 | **opcode 0x002** via ALU form (dst = dst; src0 = unused; src1 = src; src2 = unused) |
| if is_uniform(); otherwise | 75:72 | quad_lanes |

#### Prmt

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x96** via uniform ALU form (dst = dst; src0 = src0; src1 = sel; src2 = src1) |
| otherwise | 11:0 | **opcode 0x16** via ALU form (dst = dst; src0 = src0; src1 = sel; src2 = src1) |
| always | 74:72 | mode: Index = 0, Forward4Extract = 1, Backward4Extract = 2, Replicate8 = 3, EdgeClampLeft = 4, EdgeClampRight = 5, Replicate16 = 6 |

#### Sel

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x087** via uniform ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| if is_uniform() | 89:87 | cond: uniform predicate (UPT = 7) |
| if is_uniform() | 90 | cond: invert |
| otherwise | 11:0 | **opcode 0x007** via ALU form (dst = dst; src0 = src0; src1 = src1; src2 = unused) |
| otherwise | 89:87 | cond: predicate (PT = 7) |
| otherwise | 90 | cond: invert |

#### Sgxt

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x09a** via uniform ALU form (dst = dst; src0 = a; src1 = bits; src2 = unused) |
| otherwise | 11:0 | **opcode 0x01a** via ALU form (dst = dst; src0 = a; src1 = bits; src2 = unused) |
| always | 73 | signed |
| always | 75 | false |

#### Shfl

| Condition | Bits | Field |
|---|---|---|
| lane is GPR or RZ | 11:0 | **opcode 0x389** |
| lane is GPR or RZ | 39:32 | lane: GPR (RZ = 255) |
| lane is GPR or RZ | 71:64 | c: GPR (RZ = 255) |
| lane is immediate | 11:0 | **opcode 0x589** |
| lane is immediate | 39:32 | lane: GPR (RZ = 255) |
| lane is immediate | 52:40 | imm_c |
|  is GPR or RZ | 11:0 | **opcode 0x989** |
|  is GPR or RZ | 57:53 | imm_lane |
|  is GPR or RZ | 71:64 | c: GPR (RZ = 255) |
|  is immediate | 11:0 | **opcode 0xf89** |
|  is immediate | 52:40 | imm_c |
|  is immediate | 57:53 | imm_lane |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 83:81 | in_bounds: predicate dst (PT = 7 when unused) |
| always | 31:24 | src: GPR (RZ = 255) |
| always | 59:58 | op: Idx = 0, Up = 1, Down = 2, Bfly = 3 |

#### PLop3

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x89c** |
| if is_uniform() | 70:68 | src2: uniform predicate (UPT = 7) |
| if is_uniform() | 71 | src2: invert |
| if is_uniform() | 79:77 | src1: uniform predicate (UPT = 7) |
| if is_uniform() | 80 | src1: invert |
| if is_uniform() | 89:87 | src0: uniform predicate (UPT = 7) |
| if is_uniform() | 90 | src0: invert |
| otherwise | 11:0 | **opcode 0x81c** |
| otherwise; if src2  .as_reg() .is_some_and(\|r\| r.is_uniform()) | 70:68 | src2: uniform predicate (UPT = 7) |
| otherwise; if src2  .as_reg() .is_some_and(\|r\| r.is_uniform()) | 71 | src2: invert |
| otherwise; if src2  .as_reg() .is_some_and(\|r\| r.is_uniform()) | 67 | true |
| otherwise; otherwise | 70:68 | src2: predicate (PT = 7) |
| otherwise; otherwise | 71 | src2: invert |
| otherwise | 79:77 | src1: predicate (PT = 7) |
| otherwise | 80 | src1: invert |
| otherwise | 89:87 | src0: predicate (PT = 7) |
| otherwise | 90 | src0: invert |
| always | 23:16 | ops[1].lut |
| always | 66:64 | ops[0].lut & 0x7 |
| always | 76:72 | ops[0].lut >> 3 |
| always | 83:81 | dst0: predicate dst (PT = 7 when unused) |
| always | 86:84 | dst1: predicate dst (PT = 7 when unused) |

#### R2UR

| Condition | Bits | Field |
|---|---|---|
| if e.sm >= 100 | 11:0 | **opcode 0x2ca** |
| otherwise | 11:0 | **opcode 0x3c2** |
| always | 21:16 | dst: UGPR (URZ = 63; 8 bits on SM100+) |
| always | 31:24 | src: GPR (RZ = 255) |
| always | 83:81 | unused: predicate dst (PT = 7 when unused) |

#### Redux

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x3c4** |
| always | 21:16 | dst: UGPR (URZ = 63; 8 bits on SM100+) |
| always | 31:24 | src: GPR (RZ = 255) |
| always | 73 | op: Min(cmp_type) \| Max(cmp_type) = { cmp_type == I32 } _ => false |
| always | 80:78 | op: And = 0, Or = 1, Xor = 2, Sum = 3, Min(_) = 4, Max(_) = 5 |

#### Tex

| Condition | Bits | Field |
|---|---|---|
| tex is c[] constant | 11:0 | **opcode 0xb60** |
| tex is c[] constant | 58:40 | set_tex_cb_ref: cb |
| tex is Bindless; if e.sm >= 100 | 11:0 | **opcode 0xd61** |
| tex is Bindless; if e.sm >= 100 | 91 | true |
| tex is Bindless; otherwise | 11:0 | **opcode 0x361** |
| tex is Bindless; otherwise | 59 | true |
| always | 23:16 | dst0: GPR (RZ = 255) |
| if let register = dst1 | 71:64 | reg: GPR (RZ = 255) |
| otherwise | 71:64 | 255 |
| always | 83:81 | fault: predicate dst (PT = 7 when unused) |
| always | 31:24 | src0: GPR (RZ = 255) |
| always | 39:32 | src1: GPR (RZ = 255) |
| if e.sm >= 100 | 45:40 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| if e.sm >= 100 | 53:48 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| always | 60 | scalar |
| always | 63:61 | set_tex_dim: dim |
| always | 75:72 | set_tex_channel_mask: channel_mask |
| if e.sm >= 100 | 57:56 | offset_mode: unused = 0, AddOffI = 1, PerPx = not encodable |
| if e.sm >= 100 | 77:76 | set_tex_deriv_mode: deriv_mode |
| otherwise | 76 | offset_mode == AddOffI |
| otherwise | 77 | set_tex_ndv: deriv_mode |
| always | 78 | z_cmpr |
| always | 86:84 | set_eviction_priority: mem_eviction_priority |
| if e.sm >= 100 | 59, 89:87 | lod_mode split over two fields: bit 0 of the value in bit 59, bits 3:1 in 89:87 (Auto = 0, Zero = 1, Bias = 2, Lod = 3, Clamp = 4, BiasClamp = 5) |
| otherwise | 89:87 | set_tex_lod_mode: lod_mode |
| always | 90 | nodep |

#### Tld

| Condition | Bits | Field |
|---|---|---|
| tex is c[] constant | 11:0 | **opcode 0xb66** |
| tex is c[] constant | 58:40 | set_tex_cb_ref: cb |
| tex is Bindless; if e.sm >= 100 | 11:0 | **opcode 0xd67** |
| tex is Bindless; if e.sm >= 100 | 91 | true |
| tex is Bindless; otherwise | 11:0 | **opcode 0x367** |
| tex is Bindless; otherwise | 59 | true |
| always | 23:16 | dst0: GPR (RZ = 255) |
| if let register = dst1 | 71:64 | reg: GPR (RZ = 255) |
| otherwise | 71:64 | 255 |
| always | 83:81 | fault: predicate dst (PT = 7 when unused) |
| always | 31:24 | src0: GPR (RZ = 255) |
| always | 39:32 | src1: GPR (RZ = 255) |
| if e.sm >= 100 | 45:40 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| if e.sm >= 100 | 53:48 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| if e.sm >= 100 | 57:56 | offset_mode: unused = 0, AddOffI = 1, PerPx = not encodable |
| otherwise | 76 | offset_mode == AddOffI |
| always | 60 | scalar |
| always | 63:61 | set_tex_dim: dim |
| always | 75:72 | set_tex_channel_mask: channel_mask |
| if e.sm >= 120 | 77 | is_ms |
| otherwise | 78 | is_ms |
| always | 86:84 | set_eviction_priority: mem_eviction_priority |
| if e.sm >= 100 | 59, 89:87 | lod_mode split over two fields: bit 0 of the value in bit 59, bits 3:1 in 89:87 (Auto = 0, Zero = 1, Bias = 2, Lod = 3, Clamp = 4, BiasClamp = 5) |
| otherwise | 89:87 | set_tex_lod_mode: lod_mode |
| always | 90 | nodep |

#### Tld4

| Condition | Bits | Field |
|---|---|---|
| tex is c[] constant | 11:0 | **opcode 0xb63** |
| tex is c[] constant | 58:40 | set_tex_cb_ref: cb |
| tex is Bindless; if e.sm >= 100 | 11:0 | **opcode 0xd64** |
| tex is Bindless; if e.sm >= 100 | 91 | true |
| tex is Bindless; otherwise | 11:0 | **opcode 0x364** |
| tex is Bindless; otherwise | 59 | true |
| always | 23:16 | dst0: GPR (RZ = 255) |
| if let register = dst1 | 71:64 | reg: GPR (RZ = 255) |
| otherwise | 71:64 | 255 |
| always | 83:81 | fault: predicate dst (PT = 7 when unused) |
| always | 31:24 | src0: GPR (RZ = 255) |
| always | 39:32 | src1: GPR (RZ = 255) |
| if e.sm >= 100 | 45:40 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| if e.sm >= 100 | 53:48 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| always | 60 | scalar |
| always | 63:61 | set_tex_dim: dim |
| always | 75:72 | set_tex_channel_mask: channel_mask |
| always | 77:76 | offset_mode: unused = 0, AddOffI = 1, PerPx = 2 |
| always | 78 | z_cmpr |
| always | 86:84 | set_eviction_priority: mem_eviction_priority |
| always | 88:87 | comp |
| always | 90 | nodep |

#### Tmml

| Condition | Bits | Field |
|---|---|---|
| tex is c[] constant | 11:0 | **opcode 0xb69** |
| tex is c[] constant | 58:40 | set_tex_cb_ref: cb |
| tex is Bindless | 11:0 | **opcode 0x36a** |
| tex is Bindless | 59 | true |
| always | 23:16 | dst0: GPR (RZ = 255) |
| if let register = dst1 | 71:64 | reg: GPR (RZ = 255) |
| otherwise | 71:64 | 255 |
| always | 31:24 | src0: GPR (RZ = 255) |
| always | 39:32 | src1: GPR (RZ = 255) |
| if e.sm >= 100 | 45:40 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| always | 63:61 | set_tex_dim: dim |
| always | 75:72 | set_tex_channel_mask: channel_mask |
| if e.sm >= 100 | 77:76 | set_tex_deriv_mode: deriv_mode |
| otherwise | 77 | set_tex_ndv: deriv_mode |
| always | 90 | nodep |

#### Txd

| Condition | Bits | Field |
|---|---|---|
| tex is c[] constant | 11:0 | **opcode 0xb6c** |
| tex is c[] constant | 58:40 | set_tex_cb_ref: cb |
| tex is Bindless; if e.sm >= 100 | 11:0 | **opcode 0xd6d** |
| tex is Bindless; if e.sm >= 100 | 91 | true |
| tex is Bindless; otherwise | 11:0 | **opcode 0x36d** |
| tex is Bindless; otherwise | 59 | true |
| always | 23:16 | dst0: GPR (RZ = 255) |
| if let register = dst1 | 71:64 | reg: GPR (RZ = 255) |
| otherwise | 71:64 | 255 |
| always | 83:81 | fault: predicate dst (PT = 7 when unused) |
| always | 31:24 | src0: GPR (RZ = 255) |
| always | 39:32 | src1: GPR (RZ = 255) |
| if e.sm >= 100 | 45:40 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| if e.sm >= 100 | 53:48 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| if e.sm >= 100 | 57:56 | offset_mode: unused = 0, AddOffI = 1, PerPx = not encodable |
| otherwise | 76 | offset_mode == AddOffI |
| always | 63:61 | set_tex_dim: dim |
| always | 75:72 | set_tex_channel_mask: channel_mask |
| always | 86:84 | set_eviction_priority: mem_eviction_priority |
| always | 90 | nodep |

#### Txq

| Condition | Bits | Field |
|---|---|---|
| tex is c[] constant | 11:0 | **opcode 0xb6f** |
| tex is c[] constant | 58:40 | set_tex_cb_ref: cb |
| tex is Bindless | 11:0 | **opcode 0x370** |
| tex is Bindless | 59 | true |
| always | 23:16 | dst0: GPR (RZ = 255) |
| if let register = dst1 | 71:64 | reg: GPR (RZ = 255) |
| otherwise | 71:64 | 255 |
| always | 31:24 | src: GPR (RZ = 255) |
| if e.sm >= 100 | 45:40 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| always | 63:62 | query: Dimension = 0, TextureType = 1, SamplerPos = 2 |
| always | 75:72 | set_tex_channel_mask: channel_mask |
| always | 90 | nodep |

#### SuLd

| Condition | Bits | Field |
|---|---|---|
| image_access is Binary(mem_type) | 11:0 | **opcode 0x99a** |
| image_access is Binary(mem_type) | 75:73 | set_mem_type: mem_type |
| image_access is Formatted(channel_mask) | 11:0 | **opcode 0x998** |
| image_access is Formatted(channel_mask) | 75:72 | set_image_channel_mask: channel_mask |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 31:24 | coord: GPR (RZ = 255) |
| always | 71:64 | handle: GPR (RZ = 255) |
| always | 83:81 | fault: predicate dst (PT = 7 when unused) |
| if e.sm >= 120 | 53:48 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| always | 63:61 | set_image_dim: image_dim |
| always | 80:77 | set_mem_order: mem_order |
| always | 86:84 | set_eviction_priority: mem_eviction_priority |

#### SuSt

| Condition | Bits | Field |
|---|---|---|
| image_access is Binary(mem_type) | 11:0 | **opcode 0x99e** |
| image_access is Binary(mem_type) | 75:73 | set_mem_type: mem_type |
| image_access is Formatted(channel_mask) | 11:0 | **opcode 0x99c** |
| image_access is Formatted(channel_mask) | 75:72 | set_image_channel_mask: channel_mask |
| always | 31:24 | coord: GPR (RZ = 255) |
| always | 39:32 | data: GPR (RZ = 255) |
| always | 71:64 | handle: GPR (RZ = 255) |
| if e.sm >= 120 | 53:48 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| always | 63:61 | set_image_dim: image_dim |
| always | 80:77 | set_mem_order: mem_order |
| always | 86:84 | set_eviction_priority: mem_eviction_priority |

#### SuAtom

| Condition | Bits | Field |
|---|---|---|
| if dst.is_none() | 11:0 | **opcode 0x3a0** |
| if dst.is_none() | 89:87 | set_atom_op: atom_op |
| else if let CmpExch(cmp_src) = atom_op | 11:0 | **opcode 0x396** |
| otherwise | 11:0 | **opcode 0x394** |
| otherwise | 90:87 | set_atom_op: atom_op |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 31:24 | coord: GPR (RZ = 255) |
| always | 39:32 | data: GPR (RZ = 255) |
| always | 71:64 | handle: GPR (RZ = 255) |
| always | 83:81 | fault: predicate dst (PT = 7 when unused) |
| if e.sm >= 120 | 53:48 | URZ/RZ: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| always | 63:61 | set_image_dim: image_dim |
| always | 80:77 | set_mem_order: mem_order |
| always | 86:84 | set_eviction_priority: mem_eviction_priority |
| always | 72 | false |
| always | 75:73 | set_atom_type: atom_type (surface form, always the 3-bit table) |

#### Ld

| Condition | Bits | Field |
|---|---|---|
| always | - | where has_ugpr = e.sm >= 73 |
| access.space is Global(_); if has_ugpr | 11:0 | **opcode 0x981** |
| access.space is Global(_); if has_ugpr | 31:24 | addr: address GPR |
| access.space is Global(_); if has_ugpr | 90 | addr is 64-bit (register pair) |
| access.space is Global(_); if has_ugpr | 37:32 | uniform_addr: address UGPR |
| access.space is Global(_); if has_ugpr | 72 | uniform_addr is 64-bit |
| access.space is Global(_); if has_ugpr | 66:64 | pred: predicate stored as 7 - index |
| access.space is Global(_); if has_ugpr | 67 | pred: invert |
| access.space is Global(_); otherwise | 11:0 | **opcode 0x381** |
| access.space is Global(_); otherwise | 31:24 | addr: address GPR |
| access.space is Global(_); otherwise | 72 | addr is 64-bit (register pair) |
| access.space is Global(_) | 83:81 | unused: predicate dst (PT = 7 when unused) |
| access.space is Global(_) | 75:73, 80:77, 86:84 | set_mem_access: access (type, order, eviction priority) |
| access.space is Local | 11:0 | **opcode 0x983** |
| access.space is Local | 31:24 | addr: GPR (RZ = 255) |
| access.space is Local; if has_ugpr | 37:32 | uniform_addr: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| access.space is Local | 86:84 | 1 |
| access.space is Local | 75:73 | set_mem_type: access.mem_type |
| access.space is Shared | 11:0 | **opcode 0x984** |
| access.space is Shared | 31:24 | addr: GPR (RZ = 255) |
| access.space is Shared; if has_ugpr | 37:32 | uniform_addr: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| access.space is Shared | 75:73 | set_mem_type: access.mem_type |
| access.space is Shared | 79:78 | stride.encode_sm75() |
| access.space is Shared | 87 | false |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 63:40 | offset |
| always | 91 | has_ugpr |

#### Ldc

| Condition | Bits | Field |
|---|---|---|
| cb.buf is Binding(idx); if is_uniform(); if e.sm >= 100 | 11:0 | **opcode 0x7ac** |
| cb.buf is Binding(idx); if is_uniform(); if e.sm >= 100 | 91 | true |
| cb.buf is Binding(idx); if is_uniform(); if e.sm >= 100 | 29:24 | offset: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| cb.buf is Binding(idx); if is_uniform(); otherwise | 11:0 | **opcode 0xab9** |
| cb.buf is Binding(idx); if is_uniform(); otherwise | 91 | false |
| cb.buf is Binding(idx); if is_uniform() | 21:16 | dst: UGPR (URZ = 63; 8 bits on SM100+) |
| cb.buf is Binding(idx); otherwise | 11:0 | **opcode 0xb82** |
| cb.buf is Binding(idx); otherwise | 23:16 | dst: GPR (RZ = 255) |
| cb.buf is Binding(idx); otherwise | 31:24 | offset: GPR (RZ = 255) |
| cb.buf is Binding(idx); otherwise | 79:78 | mode: Indexed = 0, IndexedLinear = 1, IndexedSegmented = 2, IndexedSegmentedLinear = 3 |
| cb.buf is Binding(idx); otherwise | 91 | false |
| cb.buf is Binding(idx) | 58:54 | idx |
| cb.buf is BindlessUGPR(handle); if is_uniform(); if e.sm >= 100 | 11:0 | **opcode 0xbac** |
| cb.buf is BindlessUGPR(handle); if is_uniform(); otherwise | 11:0 | **opcode 0xab9** |
| cb.buf is BindlessUGPR(handle); if is_uniform() | 21:16 | dst: UGPR (URZ = 63; 8 bits on SM100+) |
| cb.buf is BindlessUGPR(handle); if is_uniform(); if e.sm >= 120 | 69:64 | offset: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| cb.buf is BindlessUGPR(handle); if is_uniform(); else if e.sm >= 100 | 69:64 | offset: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| cb.buf is BindlessUGPR(handle); otherwise | 11:0 | **opcode 0x582** |
| cb.buf is BindlessUGPR(handle); otherwise | 23:16 | dst: GPR (RZ = 255) |
| cb.buf is BindlessUGPR(handle); otherwise | 71:64 | offset: GPR (RZ = 255) |
| cb.buf is BindlessUGPR(handle) | 29:24 | handle: UGPR |
| cb.buf is BindlessUGPR(handle) | 91 | true |
| cb.buf is BindlessSSA(_) | - | not encodable on this generation |
| if e.sm >= 100 && is_uniform() | 53:37 | cb.offset |
| otherwise | 53:38 | cb.offset |
| always | 75:73 | set_mem_type: mem_type |
| if e.sm >= 120 | 81:80 | 0 |
| else if e.sm >= 100 | 80 | false |

#### Ldcg

| Condition | Bits | Field |
|---|---|---|
| always | - | is_uniform()) |
| if e.sm >= 100 | 11:0 | **opcode 0x9ac** |
| otherwise | 11:0 | **opcode 0x8b8** |
| always | 21:16 | dst: UGPR (URZ = 63; 8 bits on SM100+) |
| always | 29:24 | addr: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| always | 69:38 | offset |
| always | 75:73 | set_mem_type: mem_type |
| always | 89:87 | pred: uniform predicate (UPT = 7) |
| always | 90 | pred: invert |
| always | 91 | true |

#### St

| Condition | Bits | Field |
|---|---|---|
| always | - | where has_ugpr = e.sm >= 73 |
| access.space is Global(_); if has_ugpr | 11:0 | **opcode 0x986** |
| access.space is Global(_); if has_ugpr | 31:24 | addr: address GPR |
| access.space is Global(_); if has_ugpr | 90 | addr is 64-bit (register pair) |
| access.space is Global(_); if has_ugpr | 69:64 | uniform_addr: address UGPR |
| access.space is Global(_); if has_ugpr | 72 | uniform_addr is 64-bit |
| access.space is Global(_); otherwise | 11:0 | **opcode 0x386** |
| access.space is Global(_); otherwise | 31:24 | addr: address GPR |
| access.space is Global(_); otherwise | 72 | addr is 64-bit (register pair) |
| access.space is Global(_) | 75:73, 80:77, 86:84 | set_mem_access: access (type, order, eviction priority) |
| access.space is Local; if has_ugpr | 11:0 | **opcode 0x987** |
| access.space is Local; if has_ugpr | 31:24 | addr: GPR (RZ = 255) |
| access.space is Local; if has_ugpr | 69:64 | uniform_addr: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| access.space is Local; otherwise | 11:0 | **opcode 0x387** |
| access.space is Local; otherwise | 31:24 | addr: GPR (RZ = 255) |
| access.space is Local | 86:84 | 1 |
| access.space is Local | 75:73 | set_mem_type: access.mem_type |
| access.space is Shared; if has_ugpr | 11:0 | **opcode 0x988** |
| access.space is Shared; if has_ugpr | 31:24 | addr: GPR (RZ = 255) |
| access.space is Shared; if has_ugpr | 69:64 | uniform_addr: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| access.space is Shared; otherwise | 11:0 | **opcode 0x388** |
| access.space is Shared; otherwise | 31:24 | addr: GPR (RZ = 255) |
| access.space is Shared | 75:73 | set_mem_type: access.mem_type |
| access.space is Shared | 79:78 | stride.encode_sm75() |
| always | 39:32 | data: GPR (RZ = 255) |
| always | 63:40 | offset |
| always | 91 | has_ugpr |

#### Atom

| Condition | Bits | Field |
|---|---|---|
| always | - | where has_ugpr = e.sm >= 73 |
| mem_space is Global(_); if dst.is_none(); if e.sm >= 90 && atom_type.is_float() | 11:0 | **opcode 0x9a6** |
| mem_space is Global(_); if dst.is_none(); if e.sm >= 90 && atom_type.is_float() | 89:87 | set_atom_op_sm90_float: atom_op |
| mem_space is Global(_); if dst.is_none(); otherwise | 11:0 | **opcode 0x98e** |
| mem_space is Global(_); if dst.is_none(); otherwise | 89:87 | set_atom_op: atom_op |
| mem_space is Global(_); if dst.is_none() | 39:32 | data: GPR (RZ = 255) |
| mem_space is Global(_); if dst.is_none() | 63:40 | addr_offset |
| mem_space is Global(_); if dst.is_none(); if has_ugpr | 31:24 | addr: address GPR |
| mem_space is Global(_); if dst.is_none(); if has_ugpr | 90 | addr is 64-bit (register pair) |
| mem_space is Global(_); if dst.is_none(); if has_ugpr | 69:64 | uniform_address: address UGPR |
| mem_space is Global(_); if dst.is_none(); if has_ugpr | 72 | uniform_address is 64-bit |
| mem_space is Global(_); if dst.is_none(); if has_ugpr | 91 | true |
| mem_space is Global(_); if dst.is_none(); otherwise | 31:24 | addr: address GPR |
| mem_space is Global(_); if dst.is_none(); otherwise | 72 | addr is 64-bit (register pair) |
| mem_space is Global(_); else if let CmpExch(cmp_src) = atom_op | 11:0 | **opcode 0x3a9** |
| mem_space is Global(_); else if let CmpExch(cmp_src) = atom_op | 31:24 | addr: address GPR |
| mem_space is Global(_); else if let CmpExch(cmp_src) = atom_op | 72 | addr is 64-bit (register pair) |
| mem_space is Global(_); else if let CmpExch(cmp_src) = atom_op | 39:32 | cmpr: GPR (RZ = 255) |
| mem_space is Global(_); else if let CmpExch(cmp_src) = atom_op | 63:40 | addr_offset |
| mem_space is Global(_); else if let CmpExch(cmp_src) = atom_op | 71:64 | data: GPR (RZ = 255) |
| mem_space is Global(_); else if let CmpExch(cmp_src) = atom_op | 83:81 | unused: predicate dst (PT = 7 when unused) |
| mem_space is Global(_); otherwise; if e.sm >= 90 && atom_type.is_float() | 11:0 | **opcode 0x9a3** |
| mem_space is Global(_); otherwise; if e.sm >= 90 && atom_type.is_float() | 90:87 | set_atom_op_sm90_float: atom_op |
| mem_space is Global(_); otherwise; otherwise; if has_ugpr | 11:0 | **opcode 0x9a8** |
| mem_space is Global(_); otherwise; otherwise; otherwise | 11:0 | **opcode 0x3a8** |
| mem_space is Global(_); otherwise; otherwise | 90:87 | set_atom_op: atom_op |
| mem_space is Global(_); otherwise; if e.sm >= 100 | 31:24 | addr: address GPR |
| mem_space is Global(_); otherwise; if e.sm >= 100 | 63 | addr is 64-bit (register pair) |
| mem_space is Global(_); otherwise; if e.sm >= 100 | 69:64 | uniform_address: address UGPR |
| mem_space is Global(_); otherwise; if e.sm >= 100 | 72 | uniform_address is 64-bit |
| mem_space is Global(_); otherwise; else if has_ugpr | 31:24 | addr: address GPR |
| mem_space is Global(_); otherwise; else if has_ugpr | 70 | addr is 64-bit (register pair) |
| mem_space is Global(_); otherwise; else if has_ugpr | 69:64 | uniform_address: address UGPR |
| mem_space is Global(_); otherwise; else if has_ugpr | 72 | uniform_address is 64-bit |
| mem_space is Global(_); otherwise; otherwise | 31:24 | addr: address GPR |
| mem_space is Global(_); otherwise; otherwise | 72 | addr is 64-bit (register pair) |
| mem_space is Global(_); otherwise; if e.sm >= 100 | 62:40 | addr_offset |
| mem_space is Global(_); otherwise; otherwise | 63:40 | addr_offset |
| mem_space is Global(_); otherwise | 39:32 | data: GPR (RZ = 255) |
| mem_space is Global(_); otherwise | 83:81 | unused: predicate dst (PT = 7 when unused) |
| mem_space is Global(_); otherwise | 91 | has_ugpr |
| mem_space is Global(_) | 80:77 | set_mem_order: mem_order |
| mem_space is Global(_) | 86:84 | set_eviction_priority: mem_eviction_priority |
| mem_space is Shared; if let CmpExch(cmp_src) = atom_op | 11:0 | **opcode 0x38d** |
| mem_space is Shared; if let CmpExch(cmp_src) = atom_op | 39:32 | cmpr: GPR (RZ = 255) |
| mem_space is Shared; if let CmpExch(cmp_src) = atom_op | 71:64 | data: GPR (RZ = 255) |
| mem_space is Shared; otherwise; if has_ugpr | 11:0 | **opcode 0x98c** |
| mem_space is Shared; otherwise; if has_ugpr | 69:64 | uniform_address: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| mem_space is Shared; otherwise; if has_ugpr | 91 | true |
| mem_space is Shared; otherwise; otherwise | 11:0 | **opcode 0x38c** |
| mem_space is Shared; otherwise | 39:32 | data: GPR (RZ = 255) |
| mem_space is Shared; otherwise | 90:87 | set_atom_op: atom_op |
| mem_space is Shared | 31:24 | addr: GPR (RZ = 255) |
| mem_space is Shared | 63:40 | addr_offset |
| mem_space is Shared | 79:78 | addr_stride.encode_sm75() |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 76:73 or 75:73 | set_atom_type: atom_type (4-bit float/int table on SM 9.0+, where float and integer atomics have separate opcodes; 3-bit table before) |

#### AL2P

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x920** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 31:24 | offset: GPR (RZ = 255) |
| always | 49:40 | addr |
| always | 75:74 | 0 |
| always | 79 | output |

#### ALd

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x321** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 39:32 | vtx: GPR (RZ = 255) |
| always | 31:24 | offset: GPR (RZ = 255) |
| always | 49:40 | addr |
| always | 75:74 | comps - 1 |
| always | 76 | patch |
| always | 77 | phys |
| always | 79 | output |

#### ASt

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x322** |
| always | 39:32 | data: GPR (RZ = 255) |
| always | 71:64 | vtx: GPR (RZ = 255) |
| always | 31:24 | offset: GPR (RZ = 255) |
| always | 49:40 | addr |
| always | 75:74 | comps - 1 |
| always | 76 | patch |
| always | 77 | phys |

#### Ipa

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x326** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 71:64 | addr >> 2 |
| always | 77:76 | loc: Default = 0, Centroid = 1, Offset = 2 |
| always | 79:78 | freq: Pass = 0, Constant = 1, State = 2, PassMulW = not encodable |
| always | 39:32 | offset: GPR (RZ = 255) |
| always | 83:81 | unused: predicate dst (PT = 7 when unused) |

#### LdTram

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x3ad** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 29:24 | e.zero_reg(UGPR): UGPR |
| always | 71:64 | addr >> 2 |
| always | 72 | use_c |
| always | 91 | true |

#### CCtl

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x98f** |
| always | 31:24 | addr: GPR (RZ = 255) |
| always | 63:32 | addr_offset |
| always | 90:87 | op: PF1 = 0, PF2 = 1, WB = 2, IV = 3, IVAll = 4, RS = 5, IVAllP = 6, WBAll = 7, WBAllP = 8, op = not encodable |

#### MemBar

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x992** |
| always | 72 | false |
| always | 78:76 | scope: CTA = 0, GPU = 2, System = 3 |
| always | 80 | false |

#### BClear

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x355** |
| always | 23:16 | unused: GPR (RZ = 255) |
| always | 27:24 | dst: convergence barrier register B0-B15 |
| always | 84 | true |

#### BMov

| Condition | Bits | Field |
|---|---|---|
| if dst_is_bar(dst) | 11:0 | **opcode 0x356** |
| if dst_is_bar(dst) | 27:24 | dst: convergence barrier register B0-B15 |
| if dst_is_bar(dst) | 39:32 | src: GPR (RZ = 255) |
| if dst_is_bar(dst) | 84 | clear |
| otherwise | 11:0 | **opcode 0x355** |
| otherwise | 23:16 | dst: GPR (RZ = 255) |
| otherwise | 27:24 | src: convergence barrier register B0-B15 |
| otherwise | 84 | clear |

#### Break

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x942** |
| always | 19:16 | bar_out: convergence barrier register B0-B15 |
| always | 89:87 | cond: predicate (PT = 7) |
| always | 90 | cond: invert |

#### BSSy

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x945** |
| always | 19:16 | bar_out: convergence barrier register B0-B15 |
| always | 63:34 | set_rel_offset: target |
| always | 89:87 | cond: predicate (PT = 7) |
| always | 90 | cond: invert |

#### BSync

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x941** |
| always | 19:16 | bar: convergence barrier register B0-B15 |
| always | 89:87 | cond: predicate (PT = 7) |
| always | 90 | cond: invert |

#### Bra

| Condition | Bits | Field |
|---|---|---|
| if cond.is_upred_reg() | 11:0 | **opcode 0x547** |
| if cond.is_upred_reg() | 26:24 | cond: uniform predicate (UPT = 7) |
| if cond.is_upred_reg() | 27 | cond: invert |
| if cond.is_upred_reg() | 32 | true |
| if cond.is_upred_reg() | 89:87 | 0x7 |
| if cond.is_upred_reg() | 91 | true |
| otherwise | 11:0 | **opcode 0x947** |
| otherwise | 32 | false |
| otherwise | 89:87 | cond: predicate (PT = 7) |
| otherwise | 90 | cond: invert |
| if e.sm >= 100 | 23:16, 81:34 | relative offset to target, 56 bits: bits 7:0 of the offset in 23:16, bits 55:8 in 81:34 |
| otherwise | 81:34 | relative offset to target (48 bits) |

#### Exit

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x94d** |
| always | 84 | false |
| always | 85 | false |
| always | 89:87 | 0x7 |
| always | 90 | false |

#### WarpSync

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x148** via ALU form (dst = unused; src0 = unused; src1 = from(mask; src2 = unused) |
| always | 89:87 | True: predicate (PT = 7) |
| always | 90 | True: invert |

#### Bar

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0xb1d** |

#### CS2R

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x805** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 79:72 | idx |
| always | 80 | dst.as_reg().unwrap().comps() == 2 |

#### Isberd

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x923** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 31:24 | offset: GPR (RZ = 255) |
| always | 55:40 | imm_offset |
| always | 75:74 | mem_type: U8 = 0, U16 = 1, B32 = 2, _ = not encodable |
| always | 77:76 | access_type: Map = 0, Patch = 1, Primitive = 2, Attribute = 3 |
| always | 78 | skew |
| always | 79 | output |

#### Isbewr

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x927** |
| always | 31:24 | offset: GPR (RZ = 255) |
| always | 39:32 | data: GPR (RZ = 255) |
| always | 55:40 | imm_offset |
| always | 75:74 | mem_type: U8 = 0, U16 = 1, B32 = 2, _ = not encodable |
| always | 77:76 | access_type: Map = 0, Attribute = 3, _ = not encodable |
| always | 78 | skew |
| always | 79 | output |

#### Kill

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x95b** |
| always | 89:87 | True: predicate (PT = 7) |
| always | 90 | True: invert |

#### Nop

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x918** |

#### PixLd

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x925** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 80:78 | val: MsCount = 0, CovMask = 1, CentroidOffset = 2, MyIndex = 3, InnerCoverage = 4, other = not encodable |
| always | 83:81 | unused: predicate dst (PT = 7 when unused) |

#### S2R

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x9c3** |
| if is_uniform() | 21:16 | dst: UGPR (URZ = 63; 8 bits on SM100+) |
| otherwise | 11:0 | **opcode 0x919** |
| otherwise | 23:16 | dst: GPR (RZ = 255) |
| always | 79:72 | idx |

#### Out

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x124** via ALU form (dst = dst; src0 = handle; src1 = stream; src2 = unused) |
| always | 79:78 | out_type: Emit = 1, Cut = 2, EmitThenCut = 3 |

#### OutFinal

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x124** via ALU form (dst = None; src0 = handle; src1 = ZERO; src2 = unused) |

#### Vote

| Condition | Bits | Field |
|---|---|---|
| if is_uniform() | 11:0 | **opcode 0x886** |
| if is_uniform() | 21:16 | ballot: UGPR (URZ = 63; 8 bits on SM100+) |
| otherwise | 11:0 | **opcode 0x806** |
| otherwise | 23:16 | ballot: GPR (RZ = 255) |
| always | 73:72 | op: All = 0, Any = 1, Eq = 2 |
| always | 83:81 | vote: predicate dst (PT = 7 when unused) |
| always | 89:87 | pred: predicate (PT = 7) |
| always | 90 | pred: invert |

#### Match

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x3a1** |
| always | 23:16 | mask: GPR (RZ = 255) |
| always | 31:24 | src: GPR (RZ = 255) |
| always | 73 | u64 |
| always | 79 | op: Any = { assert!(matches!(pred, None)); true } All => false |
| always | 83:81 | pred: predicate dst (PT = 7 when unused) |

#### TtuOpen

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x3d0** |
| always | 72 | dual |

#### TtuSt

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x3d1** |
| always | 39:32 | src1: GPR (RZ = 255) |
| always | 71:64 | src0: GPR (RZ = 255) |
| always | 55:40 | offset |

#### TtuLd

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x3d2** |
| always | 23:16 | dst0: GPR (RZ = 255) |
| if let register = dst1 | 71:64 | reg: GPR (RZ = 255) |
| otherwise | 71:64 | 255 |
| always | 83:81 | unused: predicate dst (PT = 7 when unused) |
| always | 55:40 | offset |
| always | 74 | close |

#### TtuGo

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x3d3** |

#### TtuMacroFuse

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x9d4** |
| always | 44:40 | imm |

#### Imma

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x237** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 31:24 | src0: GPR (RZ = 255) |
| always | 39:32 | src1: GPR (RZ = 255) |
| always | 71:64 | src2: GPR (RZ = 255) |
| always | 74 | true |
| if e.sm >= 90 | 89:87 | true: uniform predicate stored as 7 - index |
| if e.sm >= 90 | 90 | true: invert |
| always | 75 + 86:85 | value split over two fields: mat_size: M8N8K16 = 0, M8N8K32 = 2, M16N8K16 = 4, M16N8K32 = 5, M16N8K64 = 6 |
| always | 76 | src_types[0].is_signed() |
| always | 78 | src_types[1].is_signed() |
| always | 82 | saturate |
| always | 83 | src_types[0].bits() == 4 |
| always | 84 | src_types[1].bits() == 4 |

#### Hmma

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x23c** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 31:24 | src0: GPR (RZ = 255) |
| always | 39:32 | src1: GPR (RZ = 255) |
| always | 71:64 | src2: GPR (RZ = 255) |
| if e.sm >= 90 | 89:87 | true: uniform predicate stored as 7 - index |
| if e.sm >= 90 | 90 | true: invert |
| always | 75 + 78 | value split over two fields: mat_size: M16N8K8 = 0, M16N8K16 = 1, M16N8K4 = 2 |
| always | 76 | dst_type == F32 |
| always | 83:82 | src_type: F16 = 0, _ = not encodable |

#### Ldsm

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x83b** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 31:24 | addr: GPR (RZ = 255) |
| always | 37:32 | uniform_addr: UGPR (6 bits; 8 bits on SM100+; URZ = 63 / 255) |
| always | 63:40 | offset |
| always | 73:72 | mat_count: 1 = 0, 2 = 1, 4 = 2, _ = not encodable |
| always | 79:78 | mat_size: M8N8 = 0, MT8N8 = 1 |
| always | 91 | !uniform_addr.is_zero() |

#### Movm

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x23a** |
| always | 23:16 | dst: GPR (RZ = 255) |
| always | 31:24 | src: GPR (RZ = 255) |
| always | 79:78 | 0 |

#### Nanosleep

| Condition | Bits | Field |
|---|---|---|
| always | 11:0 | **opcode 0x15d** via ALU form (dst = unused; src0 = unused; src1 = time; src2 = unused) |
| always | 83 | false |
| always | 85 | false |
| always | 86 | false |
| always | 89:87 | true: predicate (PT = 7) |
| always | 90 | true: invert |
| always | 111:106 | 0x3f |

### Helper field encodings

Value tables of the multi-bit fields referred to above by helper name. The bit range is given by the caller.

#### set_bar_reg (SM70Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | range | reg.base_idx() |

#### encode_sm75 (OffsetStride)

Selector `self`:

| Value of selector | Encoding |
|---|---|
| X1 | 0 |
| X4 | 1 |
| X8 | 2 |
| X16 | 3 |

#### set_float_cmp_op (SM70Encoder)

Selector `op`:

| Value of selector | Encoding |
|---|---|
| OrdLt | 0x01 |
| OrdEq | 0x02 |
| OrdLe | 0x03 |
| OrdGt | 0x04 |
| OrdNe | 0x05 |
| OrdGe | 0x06 |
| UnordLt | 0x09 |
| UnordEq | 0x0a |
| UnordLe | 0x0b |
| UnordGt | 0x0c |
| UnordNe | 0x0d |
| UnordGe | 0x0e |
| IsNum | 0x07 |
| IsNan | 0x08 |

| Condition | Bits | Field |
|---|---|---|
| always | range | op: OrdLt = 0x01, OrdEq = 0x02, OrdLe = 0x03, OrdGt = 0x04, OrdNe = 0x05, OrdGe = 0x06, UnordLt = 0x09, UnordEq = 0x0a, UnordLe = 0x0b, UnordGt = 0x0c, UnordNe = 0x0d, UnordGe = 0x0e, IsNum = 0x07, IsNan = 0x08 |

#### set_pred_set_op (SM70Encoder)

Selector `op`:

| Value of selector | Encoding |
|---|---|
| And | 0 |
| Or | 1 |
| Xor | 2 |

| Condition | Bits | Field |
|---|---|---|
| always | range | op: And = 0, Or = 1, Xor = 2 |

#### set_int_cmp_op (SM70Encoder)

Selector `op`:

| Value of selector | Encoding |
|---|---|
| False | 0 |
| True | 7 |
| Eq | 2 |
| Ne | 5 |
| Lt | 1 |
| Le | 3 |
| Gt | 4 |
| Ge | 6 |

| Condition | Bits | Field |
|---|---|---|
| always | range | op: False = 0, True = 7, Eq = 2, Ne = 5, Lt = 1, Le = 3, Gt = 4, Ge = 6 |

#### set_tex_cb_ref (SM70Encoder)

Bits are relative to the start of the 19-bit field the instruction table names.

| Condition | Bits | Field |
|---|---|---|
| always | 13:0 | constant-buffer byte offset of the texture handle, divided by 4 (offset must be a multiple of 4) |
| always | 18:14 | constant-buffer index |

#### set_tex_dim (SM70Encoder)

Selector `dim`:

| Value of selector | Encoding |
|---|---|
| _1D | 0 |
| Array1D | 4 |
| _2D | 1 |
| Array2D | 5 |
| _3D | 2 |
| Cube | 3 |
| ArrayCube | 7 |

| Condition | Bits | Field |
|---|---|---|
| always | range | dim: _1D = 0, Array1D = 4, _2D = 1, Array2D = 5, _3D = 2, Cube = 3, ArrayCube = 7 |

#### set_tex_lod_mode (SM70Encoder)

Selector `lod_mode`:

| Value of selector | Encoding |
|---|---|
| Auto | 0 |
| Zero | 1 |
| Bias | 2 |
| Lod | 3 |
| Clamp | 4 |
| BiasClamp | 5 |

| Condition | Bits | Field |
|---|---|---|
| always | range | lod_mode: Auto = 0, Zero = 1, Bias = 2, Lod = 3, Clamp = 4, BiasClamp = 5 |

#### set_tex_lod_mode2 (SM70Encoder)

Selector `lod_mode`:

| Value of selector | Encoding |
|---|---|
| Auto | 0 |
| Zero | 1 |
| Bias | 2 |
| Lod | 3 |
| Clamp | 4 |
| BiasClamp | 5 |

| Condition | Bits | Field |
|---|---|---|
| always | range1 + range2 | value split over two fields: lod_mode: Auto = 0, Zero = 1, Bias = 2, Lod = 3, Clamp = 4, BiasClamp = 5 |

#### set_tex_ndv (SM70Encoder)

Selector `deriv_mode`:

| Value of selector | Encoding |
|---|---|
| Auto | false |
| NonDivergent | true |
| _ | not encodable |

| Condition | Bits | Field |
|---|---|---|
| always | bit | ndv |

#### set_tex_deriv_mode (SM70Encoder)

Selector `deriv_mode`:

| Value of selector | Encoding |
|---|---|
| Auto | 0 |
| NonDivergent | 1 |
| ForceDivergent | { assert!(sm >= 100 && sm < 110); 2 } DerivXY => { assert!(sm >= 120); 3 } |

| Condition | Bits | Field |
|---|---|---|
| always | range | deriv_mode: Auto = 0, NonDivergent = 1, ForceDivergent = { assert!(sm >= 100 && sm < 110); 2 } DerivXY => { assert!(sm >= 120); 3 } |

#### set_image_dim (SM70Encoder)

Selector `dim`:

| Value of selector | Encoding |
|---|---|
| _1D | 0 |
| _1DBuffer | 1 |
| _1DArray | 2 |
| _2D | 3 |
| _2DArray | 4 |
| _3D | 5 |

| Condition | Bits | Field |
|---|---|---|
| always | range | dim: _1D = 0, _1DBuffer = 1, _1DArray = 2, _2D = 3, _2DArray = 4, _3D = 5 |

#### set_tex_channel_mask (SM70Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | range | channel_mask.to_bits() |

#### set_image_channel_mask (SM70Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | range | channel_mask.to_bits() |

#### set_mem_order (SM70Encoder)

| Condition | Bits | Field |
|---|---|---|
| sm < 80 | 78:77 | scope: CTA = 0, (SM = 1, unused), GPU = 2, System = 3; a Constant access uses System, a Weak access CTA, a Strong access its own scope |
| sm < 80 | 80:79 | order: Constant = 0, Weak = 1, Strong = 2, (MMIO = 3, unused) |
| sm >= 80 | 80:77 | combined: Weak = 0x0, Constant = 0x4, Strong CTA = 0x5, Strong GPU = 0x7, Strong System = 0xa |

#### set_eviction_priority (SM70Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | 86:84 | First = 0, Normal = 1, Last = 2, LastUse = 3, Unchanged = 4, NoAllocate = 5 |

#### set_mem_type (SM70Encoder)

Selector `mem_type`:

| Value of selector | Encoding |
|---|---|
| U8 | 0 |
| I8 | 1 |
| U16 | 2 |
| I16 | 3 |
| B32 | 4 |
| B64 | 5 |
| B128 | 6 |

| Condition | Bits | Field |
|---|---|---|
| always | range | mem_type: U8 = 0, I8 = 1, U16 = 2, I16 = 3, B32 = 4, B64 = 5, B128 = 6 |

#### set_mem_access (SM70Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | 75:73 | set_mem_type: access.mem_type |
| always | 80:77 | set_mem_order: access.order |
| always | 86:84 | set_eviction_priority: access.eviction_priority |

#### set_atom_op (SM70Encoder)

Selector `atom_op`:

| Value of selector | Encoding |
|---|---|
| Add | 0 |
| Min | 1 |
| Max | 2 |
| Inc | 3 |
| Dec | 4 |
| And | 5 |
| Or | 6 |
| Xor | 7 |
| Exch | 8 |
| CmpExch(_) | not encodable |

| Condition | Bits | Field |
|---|---|---|
| always | range | atom_op: Add = 0, Min = 1, Max = 2, Inc = 3, Dec = 4, And = 5, Or = 6, Xor = 7, Exch = 8, CmpExch(_) = not encodable |

#### set_atom_op_sm90_float (SM70Encoder)

Selector `atom_op`:

| Value of selector | Encoding |
|---|---|
| Add | 0 |
| Min | 2 |
| Max | 4 |
| _ | not encodable |

| Condition | Bits | Field |
|---|---|---|
| always | range | atom_op: Add = 0, Min = 2, Max = 4, _ = not encodable |

#### set_atom_type (SM70Encoder)

Selector `atom_type`:

| Value of selector | Encoding |
|---|---|
| F16v2 | 0 |
| F32 | 9 |
| F64 | 15 |
| U32 | 0 |
| I32 | 1 |
| U64 | 2 |
| I64 | 3 |

Selector `atom_type`:

| Value of selector | Encoding |
|---|---|
| U32 | 0 |
| I32 | 1 |
| U64 | 2 |
| F32 | 3 |
| F16v2 | 4 |
| I64 | 5 |
| F64 | 6 |

| Condition | Bits | Field |
|---|---|---|
| if sm >= 90 && !su | 76:73 | atom_type: float opcode: F16v2 = 0, F32 (.FTZ) = 9, F64 = 15; integer opcode: U32 = 0, I32 = 1, U64 = 2, I64 = 3 |
| otherwise | 75:73 | atom_type: U32 = 0, I32 = 1, U64 = 2, F32 = 3, F16v2 = 4, I64 = 5, F64 = 6 |

#### get_rel_offset (SM70Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | - | relative offset = (target byte address - address of the next instruction) / 4, signed; the next instruction is 16 bytes after the branch |

#### set_rel_offset (SM70Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | range named by the instruction (81:34 for BRA, 63:34 for BSSY) | relative offset, two's complement |

#### set_rel_offset2 (SM70Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | range1, range2 | relative offset split: the low bits fill range1 (bits 23:16 for BRA on SM 10.0+, 8 bits), the remaining high bits range2 (81:34, 48 bits) |

## Codegen encodings (GV100 emitter)

#### FormA_I32 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 32 | emitIMMD(32, 32, src(src)) |
| if src(src).mod.abs() | - | word 1 &= 0x7fffffff |

#### FormA_RRC (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = op** |
| if src1 >= 0 | 75 | emitNEG(75, (src1 & FA_SRC_MASK), (src1 & FA_SRC_NEG)) |
| if src1 >= 0 | 74 | emitABS(74, (src1 & FA_SRC_MASK), (src1 & FA_SRC_ABS)) |
| if src1 >= 0 | 71:64 | GPR src(src1 & FA_SRC_MASK) |
| if src2 >= 0 | 63 | emitNEG(63, (src2 & FA_SRC_MASK), (src2 & FA_SRC_NEG)) |
| if src2 >= 0 | 62 | emitABS(62, (src2 & FA_SRC_MASK), (src2 & FA_SRC_ABS)) |
| if src2 >= 0 | 54 | emitCBUF(54, -1, 38, 0, 2, src(src2 & FA_SRC_MASK)) |

#### FormA_RRI (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = op** |
| if src1 >= 0 | 75 | emitNEG(75, (src1 & FA_SRC_MASK), (src1 & FA_SRC_NEG)) |
| if src1 >= 0 | 74 | emitABS(74, (src1 & FA_SRC_MASK), (src1 & FA_SRC_ABS)) |
| if src1 >= 0 | 71:64 | GPR src(src1 & FA_SRC_MASK) |
| if src2 >= 0 | 11:0 | **emitFormA_I32: opcode src2 & FA_SRC_MASK; ** |

#### FormA_RRR (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = op** |
| if src2 >= 0 | 75 | emitNEG(75, (src2 & FA_SRC_MASK), (src2 & FA_SRC_NEG)) |
| if src2 >= 0 | 74 | emitABS(74, (src2 & FA_SRC_MASK), (src2 & FA_SRC_ABS)) |
| if src2 >= 0 | 71:64 | GPR src(src2 & FA_SRC_MASK) |
| if src1 >= 0 | 63 | emitNEG(63, (src1 & FA_SRC_MASK), (src1 & FA_SRC_NEG)) |
| if src1 >= 0 | 62 | emitABS(62, (src1 & FA_SRC_MASK), (src1 & FA_SRC_ABS)) |
| if src1 >= 0 | 39:32 | GPR src(src1 & FA_SRC_MASK) |

#### FormA (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| (src1 < 0) ? FILE_GPR : src(src1 & FA_SRC_MASK).getFile() is FILE_GPR; (src2 < 0) ? FILE_GPR : src(src2 & FA_SRC_MASK).getFile() is FILE_GPR | 11:0 | **emitFormA_RRR: opcode (1 << 9) \| op; src1, src2** |
| (src1 < 0) ? FILE_GPR : src(src1 & FA_SRC_MASK).getFile() is FILE_GPR; (src2 < 0) ? FILE_GPR : src(src2 & FA_SRC_MASK).getFile() is FILE_IMMEDIATE | 11:0 | **emitFormA_RRI: opcode (2 << 9) \| op; src1, src2** |
| (src1 < 0) ? FILE_GPR : src(src1 & FA_SRC_MASK).getFile() is FILE_GPR; (src2 < 0) ? FILE_GPR : src(src2 & FA_SRC_MASK).getFile() is FILE_MEMORY_CONST | 11:0 | **emitFormA_RRC: opcode (3 << 9) \| op; src1, src2** |
| (src1 < 0) ? FILE_GPR : src(src1 & FA_SRC_MASK).getFile() is FILE_IMMEDIATE | 11:0 | **emitFormA_RRI: opcode (4 << 9) \| op; src2, src1** |
| (src1 < 0) ? FILE_GPR : src(src1 & FA_SRC_MASK).getFile() is FILE_MEMORY_CONST | 11:0 | **emitFormA_RRC: opcode (5 << 9) \| op; src2, src1** |
| if src0 >= 0 | 73 | emitABS(73, (src0 & FA_SRC_MASK), (src0 & FA_SRC_ABS)) |
| if src0 >= 0 | 72 | emitNEG(72, (src0 & FA_SRC_MASK), (src0 & FA_SRC_NEG)) |
| if src0 >= 0 | 31:24 | GPR src(src0 & FA_SRC_MASK) |
| if !(forms & FA_NODEF) | 23:16 | GPR def0 |

#### BRA

| Condition | Bits | Value |
|---|---|---|
| always | - | where target = ((int64_t)target.bb->binPos - (codeSize + 0x10)) / 4 |
| always | 63:32 | **opcode word 1 = 0x00000947** |
| always | 81:34 | target |
| always | 89:87 | predicate PT (7) |
| always | 87:86 | 0 |

#### EXIT

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x0000094d** |
| always | - | emitNOT(90) |
| always | 89:87 | predicate PT (7) |
| always | 85 | 0 |
| always | 85:84 | 0 |

#### KILL

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x0000095b** |
| always | 89:87 | predicate PT (7) |

#### NOP

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000918** |

#### WARPSYNC

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x148; FA_NODEF \| FA_RRR \| FA_RIR \| FA_RCR, EMPTY, __(0), EMPTY** |
| always | - | emitNOT(90) |
| always | 89:87 | predicate PT (7) |

#### CS2R

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000805** |
| always | 72 | emitSYS(72, src0) |
| always | 23:16 | GPR def0 |

#### F2F

| Condition | Bits | Value |
|---|---|---|
| if typeSizeof(sType) != 8 && typeSizeof(dType) != 8 | 11:0 | **emitFormA: opcode 0x104; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, NA(0), EMPTY** |
| otherwise | 11:0 | **emitFormA: opcode 0x110; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, NA(0), EMPTY** |
| always | 85:84 | util_logbase2(typeSizeof(sType)) |
| always | 80 | emitFMZ(80, 1) |
| always | 78 | emitRND(78) |
| always | 76:75 | util_logbase2(typeSizeof(dType)) |
| always | 61:60 | subOp |

#### F2I

| Condition | Bits | Value |
|---|---|---|
| if typeSizeof(sType) != 8 && typeSizeof(dType) != 8 | 11:0 | **emitFormA: opcode 0x105; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, NA(0), EMPTY** |
| otherwise | 11:0 | **emitFormA: opcode 0x111; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, NA(0), EMPTY** |
| always | 85:84 | util_logbase2(typeSizeof(sType)) |
| always | 80 | emitFMZ(80, 1) |
| always | 78 | emitRND(78) |
| always | 77 | 0 |
| always | 76:75 | util_logbase2(typeSizeof(dType)) |
| always | 72 | isSignedType(dType) |

#### FRND

| Condition | Bits | Value |
|---|---|---|
| always | - | where subop = 0 |
| op is OP_CVT; rnd is ROUND_NI | - | subop = 0 |
| op is OP_CVT; rnd is ROUND_MI | - | subop = 1 |
| op is OP_CVT; rnd is ROUND_PI | - | subop = 2 |
| op is OP_CVT; rnd is ROUND_ZI | - | subop = 3 |
| op is OP_FLOOR | - | subop = 1 |
| op is OP_CEIL | - | subop = 2 |
| op is OP_TRUNC | - | subop = 3 |
| if typeSizeof(sType) != 8 && typeSizeof(dType) != 8 | 11:0 | **emitFormA: opcode 0x107; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, NA(0), EMPTY** |
| otherwise | 11:0 | **emitFormA: opcode 0x113; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, NA(0), EMPTY** |
| always | 85:84 | util_logbase2(typeSizeof(sType)) |
| always | 80 | emitFMZ(80, 1) |
| always | 79:78 | subop |
| always | 76:75 | util_logbase2(typeSizeof(dType)) |

#### I2F

| Condition | Bits | Value |
|---|---|---|
| if typeSizeof(sType) != 8 && typeSizeof(dType) != 8 | 11:0 | **emitFormA: opcode 0x106; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, __(0), EMPTY** |
| otherwise | 11:0 | **emitFormA: opcode 0x112; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, __(0), EMPTY** |
| always | 85:84 | util_logbase2(typeSizeof(sType)) |
| always | 78 | emitRND(78) |
| always | 76:75 | util_logbase2(typeSizeof(dType)) |
| always | 74 | isSignedType(sType) |
| if typeSizeof(sType) == 2 | 61:60 | subOp >> 1 |
| otherwise | 61:60 | subOp |

#### MOV

| Condition | Bits | Value |
|---|---|---|
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_GPR or FILE_MEMORY_CONST or FILE_IMMEDIATE | 11:0 | **emitFormA: opcode 0x2; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, __(0), EMPTY** |
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_GPR or FILE_MEMORY_CONST or FILE_IMMEDIATE | 75:72 | lanes |
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_PREDICATE | 63:32 | **opcode word 1 = 0x00000807** |
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_PREDICATE | 23:16 | GPR def0 |
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_PREDICATE | 31:24 | GPR RZ (255) |
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_PREDICATE | 63:32 | 0xffffffff |
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_PREDICATE | 90 | 1 |
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_PREDICATE | 89:87 | predicate src0 |
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_BARRIER or FILE_THREAD_STATE | 63:32 | **opcode word 1 = 0x00000355** |
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_BARRIER or FILE_THREAD_STATE | - | emitBTS(24, src0) |
| def0.getFile() is FILE_GPR; src0.getFile() is FILE_BARRIER or FILE_THREAD_STATE | 23:16 | GPR def0 |
| def0.getFile() is FILE_PREDICATE | 63:32 | **opcode word 1 = 0x0000020c** |
| def0.getFile() is FILE_PREDICATE | 89:87 | predicate PT (7) |
| def0.getFile() is FILE_PREDICATE | 86:84 | predicate PT (7) |
| def0.getFile() is FILE_PREDICATE | - | emitNOT(71) |
| def0.getFile() is FILE_PREDICATE | 70:68 | predicate PT (7) |
| def0.getFile() is FILE_PREDICATE | 83:81 | predicate def0 |
| def0.getFile() is FILE_PREDICATE | 76 | emitCond3(76, CC_NE) |
| def0.getFile() is FILE_PREDICATE | 31:24 | GPR src0 |
| def0.getFile() is FILE_PREDICATE | 39:32 | GPR RZ (255) |
| def0.getFile() is FILE_BARRIER or FILE_THREAD_STATE; src0.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x00000356** |
| def0.getFile() is FILE_BARRIER or FILE_THREAD_STATE; src0.getFile() is FILE_GPR | 39:32 | GPR src0 |
| def0.getFile() is FILE_BARRIER or FILE_THREAD_STATE; src0.getFile() is FILE_GPR | - | emitBTS(24, def0) |
| def0.getFile() is FILE_BARRIER or FILE_THREAD_STATE; src0.getFile() is FILE_BARRIER | 63:32 | **opcode word 1 = 0x00000f56** |
| def0.getFile() is FILE_BARRIER or FILE_THREAD_STATE; src0.getFile() is FILE_BARRIER | - | emitBTS(24, def0) |
| def0.getFile() is FILE_BARRIER or FILE_THREAD_STATE; src0.getFile() is FILE_BARRIER | - | emitBTS(16, src0) |
| def0.getFile() is FILE_BARRIER or FILE_THREAD_STATE; src0.getFile() is FILE_THREAD_STATE | 63:32 | **opcode word 1 = 0x00000f55** |
| def0.getFile() is FILE_BARRIER or FILE_THREAD_STATE; src0.getFile() is FILE_THREAD_STATE | - | emitBTS(24, src0) |
| def0.getFile() is FILE_BARRIER or FILE_THREAD_STATE; src0.getFile() is FILE_THREAD_STATE | - | emitBTS(16, def0) |
| def0.getFile() is FILE_BARRIER or FILE_THREAD_STATE | 84 | def0->reg.data.ts == TS_PQUAD_MACTIVE ? 1 : 0 |

#### PRMT

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x16; FA_RRR \| FA_RRI \| FA_RRC \| FA_RIR \| FA_RCR, __(0), __(1), __(2)** |
| always | 74:72 | subOp |

#### S2R

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000919** |
| always | 72 | emitSYS(72, src0) |
| always | 23:16 | GPR def0 |

#### SEL

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x7; FA_RRR \| FA_RIR \| FA_RCR, __(0), __(1), EMPTY** |
| always | - | emitNOT(90, src2) |
| always | 89:87 | predicate src2 |
| if subOp >= 1 | - | addInterp(subOp - 1, 0, gv100_selpFlip) |

#### SHFL

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR; src2.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x00000389** |
| src1.getFile() is FILE_GPR; src2.getFile() is FILE_GPR | 71:64 | GPR src2 |
| src1.getFile() is FILE_GPR; src2.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x00000589** |
| src1.getFile() is FILE_GPR; src2.getFile() is FILE_IMMEDIATE | 40 | emitIMMD(40, 13, src2) |
| src1.getFile() is FILE_GPR | 39:32 | GPR src1 |
| src1.getFile() is FILE_IMMEDIATE; src2.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x00000989** |
| src1.getFile() is FILE_IMMEDIATE; src2.getFile() is FILE_GPR | 71:64 | GPR src2 |
| src1.getFile() is FILE_IMMEDIATE; src2.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x00000f89** |
| src1.getFile() is FILE_IMMEDIATE; src2.getFile() is FILE_IMMEDIATE | 40 | emitIMMD(40, 13, src2) |
| src1.getFile() is FILE_IMMEDIATE | 53 | emitIMMD(53, 5, src1) |
| if defExists(1) | 83:81 | predicate def1 |
| otherwise | 83:81 | predicate PT (7) |
| always | 59:58 | subOp |
| always | 31:24 | GPR src0 |
| always | 23:16 | GPR def0 |

#### FADD

| Condition | Bits | Value |
|---|---|---|
| if src1.getFile() == FILE_GPR | 11:0 | **emitFormA: opcode 0x21; FA_RRR, NA(0), NA(1), EMPTY** |
| otherwise | 11:0 | **emitFormA: opcode 0x21; FA_RRI \| FA_RRC, NA(0), EMPTY, NA(1)** |
| always | 80 | emitFMZ(80, 1) |
| always | 78 | emitRND(78) |
| always | 77 | emitSAT(77) |

#### FFMA

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x23; FA_RRR \| FA_RRI \| FA_RRC \| FA_RIR \| FA_RCR, NA(0), NA(1), NA(2)** |
| always | 80 | ftz |
| always | 78 | emitRND(78) |
| always | 77 | emitSAT(77) |
| always | 76 | dnz |

#### FMNMX

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x9; FA_RRR \| FA_RIR \| FA_RCR, NA(0), NA(1), EMPTY** |
| always | 90 | op == OP_MAX |
| always | 89:87 | predicate PT (7) |
| always | 80 | emitFMZ(80, 1) |

#### FMUL

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x20; FA_RRR \| FA_RIR \| FA_RCR, NA(0), NA(1), EMPTY** |
| always | 80 | ftz |
| always | 84 | emitPDIV(84) |
| always | 78 | emitRND(78) |
| always | 77 | emitSAT(77) |
| always | 76 | dnz |

#### FSET_BF

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0xa; FA_RRR \| FA_RIR \| FA_RCR, NA(0), NA(1), EMPTY** |
| always | 80 | emitFMZ(80, 1) |
| always | 76 | emitCond4(76, setCond) |
| if op != OP_SET; op is OP_SET_AND | 75:74 | 0 |
| if op != OP_SET; op is OP_SET_OR | 75:74 | 1 |
| if op != OP_SET; op is OP_SET_XOR | 75:74 | 2 |
| if op != OP_SET | - | emitNOT(90, src2) |
| if op != OP_SET | 89:87 | predicate src2 |
| otherwise | 89:87 | predicate PT (7) |

#### FSETP

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0xb; FA_NODEF \| FA_RRR \| FA_RIR \| FA_RCR, NA(0), NA(1), EMPTY** |
| always | 80 | emitFMZ(80, 1) |
| always | 76 | emitCond4(76, setCond) |
| if op != OP_SET; op is OP_SET_AND | 75:74 | 0 |
| if op != OP_SET; op is OP_SET_OR | 75:74 | 1 |
| if op != OP_SET; op is OP_SET_XOR | 75:74 | 2 |
| if op != OP_SET | - | emitNOT(90, src2) |
| if op != OP_SET | 89:87 | predicate src2 |
| otherwise | 89:87 | predicate PT (7) |
| if defExists(1) | 86:84 | predicate def1 |
| otherwise | 86:84 | predicate PT (7) |
| always | 83:81 | predicate def0 |

#### FSWZADD

| Condition | Bits | Value |
|---|---|---|
| always | - | where subOp = 0 |
| for int i = 0; i < 4; i++ | - | where p = ((subOp >> (i * 2)) & 3) |
| for int i = 0; i < 4; i++ | - | subOp \|= p << (i * 2) |
| always | 63:32 | **opcode word 1 = 0x00000822** |
| always | 80 | emitFMZ(80, 1) |
| always | 78 | emitRND(78) |
| always | 77 | lanes |
| always | 71:64 | GPR src1 |
| always | 39:32 | subOp |
| always | 31:24 | GPR src0 |
| always | 23:16 | GPR def0 |

#### MUFU

| Condition | Bits | Value |
|---|---|---|
| always | - | where mufu = 0 |
| op is OP_COS | - | mufu = 0 |
| op is OP_SIN | - | mufu = 1 |
| op is OP_EX2 | - | mufu = 2 |
| op is OP_LG2 | - | mufu = 3 |
| op is OP_RCP | - | mufu = 4 + 2 * subOp |
| op is OP_RSQ | - | mufu = 5 + 2 * subOp |
| op is OP_SQRT | - | mufu = 8 |
| always | 11:0 | **emitFormA: opcode 0x108; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, NA(0), EMPTY** |
| always | 77:74 | mufu |

#### DADD

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x29; FA_RRR \| FA_RRI \| FA_RRC, NA(0), EMPTY, NA(1)** |
| always | 78 | emitRND(78) |

#### DFMA

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x2b; FA_RRR \| FA_RRI \| FA_RRC \| FA_RIR \| FA_RCR, NA(0), NA(1), NA(2)** |
| always | 78 | emitRND(78) |

#### DMUL

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x28; FA_RRR \| FA_RIR \| FA_RCR, NA(0), NA(1), EMPTY** |
| always | 78 | emitRND(78) |

#### DSETP

| Condition | Bits | Value |
|---|---|---|
| if src1.getFile() == FILE_GPR | 11:0 | **emitFormA: opcode 0x2a; FA_NODEF \| FA_RRR, NA(0), NA(1), EMPTY** |
| otherwise | 11:0 | **emitFormA: opcode 0x2a; FA_NODEF \| FA_RRI \| FA_RRC, NA(0), EMPTY, NA(1)** |
| if op != OP_SET; op is OP_SET_AND | 75:74 | 0 |
| if op != OP_SET; op is OP_SET_OR | 75:74 | 1 |
| if op != OP_SET; op is OP_SET_XOR | 75:74 | 2 |
| if op != OP_SET | - | emitNOT(90, src2) |
| if op != OP_SET | 89:87 | predicate src2 |
| otherwise | 89:87 | predicate PT (7) |
| if defExists(1) | 86:84 | predicate def1 |
| otherwise | 86:84 | predicate PT (7) |
| always | 83:81 | predicate def0 |
| always | 76 | emitCond4(76, setCond) |

#### BMSK

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x1b; FA_RRR \| FA_RIR \| FA_RCR, __(0), __(1), EMPTY** |
| always | 75 | subOp |

#### BREV

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x101; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, __(0), EMPTY** |

#### FLO

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x100; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, __(0), EMPTY** |
| always | 83:81 | predicate PT (7) |
| always | 74 | subOp == BFIND_SAMT |
| always | 73 | isSignedType(dType) |
| always | - | emitNOT(63, src0) |

#### IABS

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x13; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, __(0), EMPTY** |

#### IADD3

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x10; FA_RRR \| FA_RIR \| FA_RCR, N_(0), N_(1), EMPTY** |
| always | 71:64 | GPR RZ (255) |
| always | 86:84 | predicate NULL |
| always | 83:81 | predicate flagsDef >= 0 ? getDef(flagsDef) : NULL |
| if flagsSrc >= 0 | 74 | 1 |
| if flagsSrc >= 0 | 89:87 | predicate getSrc(flagsSrc) |
| if flagsSrc >= 0 | 80:77 | 0xf |

#### IMAD

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x24; FA_RRR \| FA_RRI \| FA_RRC \| FA_RIR \| FA_RCR, __(0), __(1), N_(2)** |
| always | 73 | isSignedType(sType) |

#### IMAD_WIDE

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x25; FA_RRR \| FA_RRC \| FA_RIR \| FA_RCR, __(0), __(1), N_(2)** |
| always | 83:81 | predicate PT (7) |
| always | 73 | isSignedType(sType) |

#### ISETP

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0xc; FA_NODEF \| FA_RRR \| FA_RIR \| FA_RCR, __(0), __(1), EMPTY** |
| if op != OP_SET; op is OP_SET_AND | 75:74 | 0 |
| if op != OP_SET; op is OP_SET_OR | 75:74 | 1 |
| if op != OP_SET; op is OP_SET_XOR | 75:74 | 2 |
| if op != OP_SET | - | emitNOT(90, src2) |
| if op != OP_SET | 89:87 | predicate src2 |
| otherwise | 89:87 | predicate PT (7) |
| if flagsSrc >= 0 | 71:68 | 6 |
| otherwise | - | emitNOT(71) |
| otherwise; if !subOp | 70:68 | predicate PT (7) |
| if defExists(1) | 86:84 | predicate def1 |
| otherwise | 86:84 | predicate PT (7) |
| always | 83:81 | predicate def0 |
| always | 76 | emitCond3(76, setCond) |
| always | 73 | isSignedType(sType) |
| if subOp | 72 | 1 |
| if subOp | 70:68 | predicate srcExists(3) ? src3 : src2 |

#### LEA

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x11; FA_RRR \| FA_RIR \| FA_RCR, N_(0), N_(2), EMPTY** |
| always | 83:81 | predicate PT (7) |
| always | 75 | emitIMMD(75, 5, src1) |
| always | 71:64 | GPR RZ (255) |

#### LOP3_LUT

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x12; FA_RRR \| FA_RIR \| FA_RCR, __(0), __(1), __(2)** |
| always | 90 | 1 |
| always | 89:87 | predicate PT (7) |
| always | 83:81 | predicate PT (7) |
| always | 80 | 0 |
| always | 79:72 | subOp |

#### POPC

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x109; FA_RRR \| FA_RIR \| FA_RCR, EMPTY, __(0), EMPTY** |
| always | - | emitNOT(63, src0) |

#### SGXT

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x1a; FA_RRR \| FA_RIR \| FA_RCR, __(0), __(1), EMPTY** |
| always | 75 | 0 |
| always | 73 | 1 |

#### SHF

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x19; FA_RRR \| FA_RRI \| FA_RRC \| FA_RIR \| FA_RCR, __(0), __(1), __(2)** |
| always | 80 | !!(subOp & SHF_HI) |
| always | 76 | !!(subOp & SHF_R) |
| always | 75 | !!(subOp & SHF_W) |
| sType is TYPE_S64 | 74:73 | 0 |
| sType is TYPE_U64 | 74:73 | 1 |
| sType is TYPE_S32 | 74:73 | 2 |
| sType is TYPE_U32 or default | 74:73 | 3 |

#### ALD

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000321** |
| always | 75:74 | (def0->reg.size / 4) - 1 |
| always | 39:32 | GPR src0.getIndirect(1) |
| always | 79 | emitO(79) |
| always | 77 | subOp |
| always | 76 | emitP(76) |
| always | 24 | emitADDR(24, 40, 10, 0, src0) |
| always | 23:16 | GPR def0 |

#### AST

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000322** |
| always | 75:74 | (typeSizeof(dType) / 4) - 1 |
| always | 71:64 | GPR src0.getIndirect(1) |
| always | 77 | subOp |
| always | 76 | emitP(76) |
| always | 24 | emitADDR(24, 40, 10, 0, src0) |
| always | 39:32 | GPR src1 |

#### ATOM

| Condition | Bits | Value |
|---|---|---|
| if subOp != ATOM_CAS | 63:32 | **opcode word 1 = 0x0000038a** |
| if subOp != ATOM_CAS; if subOp == ATOM_EXCH | - | subOp = 8 |
| if subOp != ATOM_CAS; otherwise | - | subOp = subOp |
| if subOp != ATOM_CAS | 90:87 | subOp |
| if subOp != ATOM_CAS; dType is TYPE_U32 | - | dType = 0 |
| if subOp != ATOM_CAS; dType is TYPE_S32 | - | dType = 1 |
| if subOp != ATOM_CAS; dType is TYPE_U64 | - | dType = 2 |
| if subOp != ATOM_CAS; dType is TYPE_F32 | - | dType = 3 |
| if subOp != ATOM_CAS; dType is TYPE_B128 | - | dType = 4 |
| if subOp != ATOM_CAS; dType is TYPE_S64 | - | dType = 5 |
| if subOp != ATOM_CAS; dType is default | - | dType = 0 |
| if subOp != ATOM_CAS | 75:73 | dType |
| otherwise | 63:32 | **opcode word 1 = 0x0000038b** |
| otherwise; dType is TYPE_U32 | - | dType = 0 |
| otherwise; dType is TYPE_U64 | - | dType = 2 |
| otherwise; dType is default | - | dType = 0 |
| otherwise | 75:73 | dType |
| otherwise | 71:64 | GPR src2 |
| always | 83:81 | predicate PT (7) |
| if targ->getChipset() < 0x170 | 80:79 | 2 |
| if targ->getChipset() < 0x170 | 78:77 | 3 |
| otherwise | 80:77 | 0xa |
| always | 72 | src0.getIndirect(0)->getSize() == 8 |
| always | 39:32 | GPR src1 |
| always | 24 | emitADDR(24, 40, 24, 0, src0) |
| always | 23:16 | GPR def0 |

#### ATOMS

| Condition | Bits | Value |
|---|---|---|
| if subOp == ATOM_CAS; dType is TYPE_U32 | - | dType = 0 |
| if subOp == ATOM_CAS; dType is TYPE_S32 | - | dType = 1 |
| if subOp == ATOM_CAS; dType is TYPE_U64 | - | dType = 2 |
| if subOp == ATOM_CAS; dType is default | - | dType = 0 |
| if subOp == ATOM_CAS | 63:32 | **opcode word 1 = 0x0000038d** |
| if subOp == ATOM_CAS | 87 | 0 |
| if subOp == ATOM_CAS | 74:73 | dType |
| if subOp == ATOM_CAS | 71:64 | GPR src2 |
| otherwise | 63:32 | **opcode word 1 = 0x0000038c** |
| otherwise; if subOp == ATOM_EXCH | - | subOp = 8 |
| otherwise; otherwise | - | subOp = subOp |
| otherwise | 90:87 | subOp |
| otherwise; dType is TYPE_U32 | - | dType = 0 |
| otherwise; dType is TYPE_S32 | - | dType = 1 |
| otherwise; dType is TYPE_U64 | - | dType = 2 |
| otherwise; dType is default | - | dType = 0 |
| otherwise | 74:73 | dType |
| always | 39:32 | GPR src1 |
| always | 24 | emitADDR(24, 40, 24, 0, src0) |
| always | 23:16 | GPR def0 |

#### IPA

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000326** |
| always | 83:81 | predicate defExists(1) ? def1 : NULL |
| getInterpMode() is NV50_IR_INTERP_LINEAR or NV50_IR_INTERP_PERSPECTIVE | 79:78 | 0 |
| getInterpMode() is NV50_IR_INTERP_FLAT | 79:78 | 1 |
| getInterpMode() is NV50_IR_INTERP_SC | 79:78 | 2 |
| getSampleMode() is NV50_IR_INTERP_DEFAULT | 77:76 | 0 |
| getSampleMode() is NV50_IR_INTERP_CENTROID | 77:76 | 1 |
| getSampleMode() is NV50_IR_INTERP_OFFSET | 77:76 | 2 |
| if getSampleMode() != NV50_IR_INTERP_OFFSET | 39:32 | GPR RZ (255) |
| if getSampleMode() != NV50_IR_INTERP_OFFSET | - | addInterp(ipa, 0xff, gv100_interpApply) |
| otherwise | 39:32 | GPR src1 |
| otherwise | - | addInterp(ipa, src1.id, gv100_interpApply) |
| always | -1 | emitADDR(-1, 64, 8, 2, src0) |
| always | 23:16 | GPR def0 |

#### ISBERD

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000923** |
| always | 31:24 | GPR src0 |
| always | 23:16 | GPR def0 |

#### LDSTc (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where mode = 0 |
| always | - | where order = 1 |
| always | - | where sm80 = 0 |
| cache is CACHE_CA | - | mode = 0 |
| cache is CACHE_CA | - | order = 1 |
| cache is CACHE_CA | - | sm80 = 0x0 |
| cache is CACHE_CG | - | mode = 2 |
| cache is CACHE_CG | - | order = 2 |
| cache is CACHE_CG | - | sm80 = 0x7 |
| cache is CACHE_CV | - | mode = 3 |
| cache is CACHE_CV | - | order = 2 |
| cache is CACHE_CV | - | sm80 = 0xa |
| if targ->getChipset() < 0x170 | poso (+2) | order |
| if targ->getChipset() < 0x170 | posm (+2) | mode |
| otherwise | posm (+4) | sm80 |

#### LDSTs (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where data = 0 |
| typeSizeof(type) is 1 | - | data = isSignedType(type) ? 1 : 0 |
| typeSizeof(type) is 2 | - | data = isSignedType(type) ? 3 : 2 |
| typeSizeof(type) is 4 | - | data = 4 |
| typeSizeof(type) is 8 | - | data = 5 |
| typeSizeof(type) is 16 | - | data = 6 |
| always | pos (+3) | data |

#### LD

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000980** |
| if targ->getChipset() < 0x170 | 80:79 | 2 |
| if targ->getChipset() < 0x170 | 78:77 | 2 |
| otherwise | 80:77 | 0x7 |
| always | - | emitLDSTs(73, dType) |
| always | 72 | src0.getIndirect(0)->getSize() == 8 |
| always | 24 | emitADDR(24, 32, 32, 0, src0) |
| always | 23:16 | GPR def0 |

#### LDC

| Condition | Bits | Value |
|---|---|---|
| always | 11:0 | **emitFormA: opcode 0x182; FA_RCR, EMPTY, __(0), EMPTY** |
| always | 79:78 | subOp |
| always | - | emitLDSTs(73, dType) |
| always | 31:24 | GPR src0.getIndirect(0) |

#### LDL

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000983** |
| always | 86:84 | 1 |
| always | - | emitLDSTs(73, dType) |
| always | 24 | emitADDR(24, 40, 24, 0, src0) |
| always | 23:16 | GPR def0 |

#### LDS

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000984** |
| always | - | emitLDSTs(73, dType) |
| always | 24 | emitADDR(24, 40, 24, 0, src0) |
| always | 23:16 | GPR def0 |

#### OUT

| Condition | Bits | Value |
|---|---|---|
| always | - | where cut = op == OP_RESTART \|\| subOp |
| always | - | where emit = op == OP_EMIT |
| if op != OP_FINAL | 11:0 | **emitFormA: opcode 0x124; FA_RRR \| FA_RIR, __(0), __(1), EMPTY** |
| otherwise | 11:0 | **emitFormA: opcode 0x124; FA_RRR \| FA_RIR, __(0), EMPTY, EMPTY** |
| otherwise; if targ->getChipset() >= 0x170 | 39:32 | GPR RZ (255) |
| always | 79:78 | (cut << 1) \| emit |

#### RED

| Condition | Bits | Value |
|---|---|---|
| dType is TYPE_U32 | - | dType = 0 |
| dType is TYPE_S32 | - | dType = 1 |
| dType is TYPE_U64 | - | dType = 2 |
| dType is TYPE_F32 | - | dType = 3 |
| dType is TYPE_B128 | - | dType = 4 |
| dType is TYPE_S64 | - | dType = 5 |
| dType is default | - | dType = 0 |
| always | 63:32 | **opcode word 1 = 0x0000098e** |
| always | 89:87 | subOp |
| always | 86:84 | 1 |
| if targ->getChipset() < 0x170 | 80:79 | 2 |
| if targ->getChipset() < 0x170 | 78:77 | 3 |
| otherwise | 80:77 | 0xa |
| always | 75:73 | dType |
| always | 72 | src0.getIndirect(0)->getSize() == 8 |
| always | 39:32 | GPR src1 |
| always | 24 | emitADDR(24, 40, 24, 0, src0) |

#### ST

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000385** |
| if targ->getChipset() < 0x170 | 80:79 | 2 |
| if targ->getChipset() < 0x170 | 78:77 | 2 |
| otherwise | 80:77 | 0x7 |
| always | - | emitLDSTs(73, dType) |
| always | 72 | src0.getIndirect(0)->getSize() == 8 |
| always | 71:64 | GPR src1 |
| always | 24 | emitADDR(24, 32, 32, 0, src0) |

#### STL

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000387** |
| always | 86:84 | 1 |
| always | - | emitLDSTs(73, dType) |
| always | 24 | emitADDR(24, 40, 24, 0, src0) |
| always | 39:32 | GPR src1 |

#### STS

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000388** |
| always | - | emitLDSTs(73, dType) |
| always | 24 | emitADDR(24, 40, 24, 0, src0) |
| always | 39:32 | GPR src1 |

#### TEXs (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where src1 = predSrc == 1 ? 2 : 1 |
| if srcExists(src1) | pos | GPR src(src1) |
| otherwise | pos | GPR RZ (255) |

#### TEX

| Condition | Bits | Value |
|---|---|---|
| always | - | where lodm = 0 |
| if !tex.levelZero; op is OP_TEX | - | lodm = 0 |
| if !tex.levelZero; op is OP_TXB | - | lodm = 2 |
| if !tex.levelZero; op is OP_TXL | - | lodm = 3 |
| otherwise | - | lodm = 1 |
| if tex.rIndirectSrc < 0 | 63:32 | **opcode word 1 = 0x00000b60** |
| if tex.rIndirectSrc < 0 | 58:54 | prog->driver->io.auxCBSlot |
| if tex.rIndirectSrc < 0 | 53:40 | tex.r |
| otherwise | 63:32 | **opcode word 1 = 0x00000361** |
| otherwise | 59 | 1 |
| always | 90 | tex.liveOnly |
| always | 89:87 | lodm |
| always | 86:84 | 1 |
| always | 78 | tex.target.isShadow() |
| always | 77 | tex.derivAll |
| always | 76 | tex.useOffsets == 1 |
| always | 83:81 | predicate PT (7) |
| always | 71:64 | GPR def1 |
| always | 23:16 | GPR def0 |
| always | 31:24 | GPR src0 |
| always | - | emitTEXs(32) |
| always | 63 | tex.target.isArray() |
| always | 62:61 | tex.target.isCube() ? 3 : tex.target.getDim() - 1 |
| always | 75:72 | tex.mask |

#### TLD

| Condition | Bits | Value |
|---|---|---|
| if tex.rIndirectSrc < 0 | 63:32 | **opcode word 1 = 0x00000b66** |
| if tex.rIndirectSrc < 0 | 58:54 | prog->driver->io.auxCBSlot |
| if tex.rIndirectSrc < 0 | 53:40 | tex.r |
| otherwise | 63:32 | **opcode word 1 = 0x00000367** |
| otherwise | 59 | 1 |
| always | 90 | tex.liveOnly |
| always | 89:87 | tex.levelZero ? 1 : 3 |
| always | 83:81 | predicate PT (7) |
| always | 78 | tex.target.isMS() |
| always | 76 | tex.useOffsets == 1 |
| always | 75:72 | tex.mask |
| always | 71:64 | GPR def1 |
| always | 63 | tex.target.isArray() |
| always | 62:61 | tex.target.isCube() ? 3 : tex.target.getDim() - 1 |
| always | - | emitTEXs(32) |
| always | 31:24 | GPR src0 |
| always | 23:16 | GPR def0 |

#### TLD4

| Condition | Bits | Value |
|---|---|---|
| always | - | where offsets = 0 |
| tex.useOffsets is 4 | - | offsets = 2 |
| tex.useOffsets is 1 | - | offsets = 1 |
| tex.useOffsets is 0 | - | offsets = 0 |
| if tex.rIndirectSrc < 0 | 63:32 | **opcode word 1 = 0x00000b63** |
| if tex.rIndirectSrc < 0 | 58:54 | prog->driver->io.auxCBSlot |
| if tex.rIndirectSrc < 0 | 53:40 | tex.r |
| otherwise | 63:32 | **opcode word 1 = 0x00000364** |
| otherwise | 59 | 1 |
| always | 90 | tex.liveOnly |
| always | 88:87 | tex.gatherComp |
| always | 84 | 1 |
| always | 83:81 | predicate PT (7) |
| always | 78 | tex.target.isShadow() |
| always | 77:76 | offsets |
| always | 75:72 | tex.mask |
| always | 71:64 | GPR def1 |
| always | 63 | tex.target.isArray() |
| always | 62:61 | tex.target.isCube() ? 3 : tex.target.getDim() - 1 |
| always | - | emitTEXs(32) |
| always | 31:24 | GPR src0 |
| always | 23:16 | GPR def0 |

#### TMML

| Condition | Bits | Value |
|---|---|---|
| if tex.rIndirectSrc < 0 | 63:32 | **opcode word 1 = 0x00000b69** |
| if tex.rIndirectSrc < 0 | 58:54 | prog->driver->io.auxCBSlot |
| if tex.rIndirectSrc < 0 | 53:40 | tex.r |
| otherwise | 63:32 | **opcode word 1 = 0x0000036a** |
| otherwise | 59 | 1 |
| always | 90 | tex.liveOnly |
| always | 77 | tex.derivAll |
| always | 75:72 | tex.mask |
| always | 71:64 | GPR def1 |
| always | 63 | tex.target.isArray() |
| always | 62:61 | tex.target.isCube() ? 3 : tex.target.getDim() - 1 |
| always | - | emitTEXs(32) |
| always | 31:24 | GPR src0 |
| always | 23:16 | GPR def0 |

#### TXD

| Condition | Bits | Value |
|---|---|---|
| if tex.rIndirectSrc < 0 | 63:32 | **opcode word 1 = 0x00000b6c** |
| if tex.rIndirectSrc < 0 | 58:54 | prog->driver->io.auxCBSlot |
| if tex.rIndirectSrc < 0 | 53:40 | tex.r |
| otherwise | 63:32 | **opcode word 1 = 0x0000036d** |
| otherwise | 59 | 1 |
| always | 90 | tex.liveOnly |
| always | 83:81 | predicate PT (7) |
| always | 76 | tex.useOffsets == 1 |
| always | 75:72 | tex.mask |
| always | 71:64 | GPR def1 |
| always | 63 | tex.target.isArray() |
| always | 62:61 | tex.target.isCube() ? 3 : tex.target.getDim() - 1 |
| always | - | emitTEXs(32) |
| always | 31:24 | GPR src0 |
| always | 23:16 | GPR def0 |

#### TXQ

| Condition | Bits | Value |
|---|---|---|
| always | - | where type = 0 |
| tex.query is TXQ_DIMS | - | type = 0x00 |
| tex.query is TXQ_TYPE | - | type = 0x01 |
| tex.query is TXQ_SAMPLE_POSITION | - | type = 0x02 |
| if tex.rIndirectSrc < 0 | 63:32 | **opcode word 1 = 0x00000b6f** |
| if tex.rIndirectSrc < 0 | 58:54 | prog->driver->io.auxCBSlot |
| if tex.rIndirectSrc < 0 | 53:40 | tex.r |
| otherwise | 63:32 | **opcode word 1 = 0x00000370** |
| otherwise | 59 | 1 |
| always | 90 | tex.liveOnly |
| always | 75:72 | tex.mask |
| always | 71:64 | GPR def1 |
| always | 63:62 | type |
| always | 31:24 | GPR src0 |
| always | 23:16 | GPR def0 |

#### SUHandle (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if src(s).getFile() == FILE_GPR | 71:64 | GPR src(s) |
| otherwise | 51 | 1 |
| otherwise | 48:36 | imm->reg.data.u32 |

#### SUTarget (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where target = 0 |
| if tex.target == TEX_TARGET_BUFFER | - | target = 1 |
| else if tex.target == TEX_TARGET_1D_ARRAY | - | target = 2 |
| else if tex.target == TEX_TARGET_2D \|\| tex.target == TEX_TARGET_RECT | - | target = 3 |
| else if tex.target == TEX_TARGET_2D_ARRAY \|\| tex.target == TEX_TARGET_CUBE \|\| tex.target == TEX_TARGET_CUBE_ARRAY | - | target = 4 |
| else if tex.target == TEX_TARGET_3D | - | target = 5 |
| always | 63:61 | target |

#### SUATOM

| Condition | Bits | Value |
|---|---|---|
| always | - | where type = 0, subOp |
| if subOp == ATOM_CAS | 63:32 | **opcode word 1 = 0x00000396** |
| otherwise | 63:32 | **opcode word 1 = 0x00000394** |
| always | - | emitSUTarget() |
| dType is TYPE_S32 | - | type = 1 |
| dType is TYPE_U64 | - | type = 2 |
| dType is TYPE_F32 | - | type = 3 |
| dType is TYPE_S64 | - | type = 5 |
| if subOp == ATOM_CAS | - | subOp = 0 |
| else if subOp == ATOM_EXCH | - | subOp = 8 |
| otherwise | - | subOp = subOp |
| always | 90:87 | subOp |
| always | 83:81 | predicate PT (7) |
| if targ->getChipset() < 0x170 | 80:79 | 1 |
| always | 75:73 | type |
| always | 72 | 0 |
| always | 39:32 | GPR src1 |
| always | 31:24 | GPR src0 |
| always | 23:16 | GPR def0 |
| always | - | emitSUHandle(2) |

#### SULD

| Condition | Bits | Value |
|---|---|---|
| always | - | where type = 0 |
| if op == OP_SULDB | 63:32 | **opcode word 1 = 0x0000099a** |
| if op == OP_SULDB | - | emitSUTarget() |
| if op == OP_SULDB; dType is TYPE_U8 | - | type = 0 |
| if op == OP_SULDB; dType is TYPE_S8 | - | type = 1 |
| if op == OP_SULDB; dType is TYPE_U16 | - | type = 2 |
| if op == OP_SULDB; dType is TYPE_S16 | - | type = 3 |
| if op == OP_SULDB; dType is TYPE_U32 | - | type = 4 |
| if op == OP_SULDB; dType is TYPE_U64 | - | type = 5 |
| if op == OP_SULDB; dType is TYPE_B128 | - | type = 6 |
| if op == OP_SULDB | 75:73 | type |
| otherwise | 63:32 | **opcode word 1 = 0x00000998** |
| otherwise | - | emitSUTarget() |
| otherwise | 75:72 | 0xf |
| always | 83:81 | predicate PT (7) |
| always | - | emitLDSTc(77, 79) |
| always | 23:16 | GPR def0 |
| always | 31:24 | GPR src0 |
| always | - | emitSUHandle(1) |

#### SUST

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x0000099c** |
| if op == OP_SUSTB | 52 | 1 |
| always | - | emitSUTarget() |
| always | - | emitLDSTc(77, 79) |
| always | 75:72 | 0xf |
| always | 39:32 | GPR src1 |
| always | 31:24 | GPR src0 |
| always | - | emitSUHandle(2) |

#### AL2P

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000920** |
| always | 79 | emitO(79) |
| always | 75:74 | (def0->reg.size / 4) - 1 |
| always | 50:40 | src0.get()->reg.data.offset |
| always | 31:24 | GPR src0.getIndirect(0) |
| always | 23:16 | GPR def0 |

#### BAR

| Condition | Bits | Value |
|---|---|---|
| if targ->getChipset() >= 0x170 | - | emitNOP() |
| subOp is BAR_RED_POPC | - | subop = 0x02 |
| subOp is BAR_RED_POPC | - | redop = 0x00 |
| subOp is BAR_RED_AND | - | subop = 0x02 |
| subOp is BAR_RED_AND | - | redop = 0x01 |
| subOp is BAR_RED_OR | - | subop = 0x02 |
| subOp is BAR_RED_OR | - | redop = 0x02 |
| subOp is BAR_ARRIVE | - | subop = 0x01 |
| subOp is default | - | subop = 0x00 |
| if src0.getFile() == FILE_GPR | 63:32 | **opcode word 1 = (1 << 9) \| 0x11d** |
| if src0.getFile() == FILE_GPR | 39:32 | GPR src0 |
| otherwise; if src1.getFile() == FILE_GPR | 63:32 | **opcode word 1 = (4 << 9) \| 0x11d** |
| otherwise; if src1.getFile() == FILE_GPR | 39:32 | GPR src1 |
| otherwise; otherwise | 63:32 | **opcode word 1 = (5 << 9) \| 0x11d** |
| otherwise | 57:54 | imm->reg.data.u32 |
| always | 78:77 | subop |
| always | 75:74 | redop |
| if srcExists(2) && (predSrc != 2) | 90 | src2.mod == Modifier(NV50_IR_MOD_NOT) |
| if srcExists(2) && (predSrc != 2) | 89:87 | predicate src2 |
| otherwise | 89:87 | 7 |

#### CCTL

| Condition | Bits | Value |
|---|---|---|
| if src0.getFile() == FILE_MEMORY_GLOBAL | 63:32 | **opcode word 1 = 0x0000098f** |
| otherwise | 63:32 | **opcode word 1 = 0x00000990** |
| always | 90:87 | subOp |
| always | 72 | src0.getIndirect(0)->getSize() == 8 |
| always | 24 | emitADDR(24, 32, 32, 0, src0) |

#### MEMBAR

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000992** |
| MEMBAR_SCOPE(subOp) is MEMBAR_CTA | 78:76 | 0 |
| MEMBAR_SCOPE(subOp) is MEMBAR_GL | 78:76 | 2 |
| MEMBAR_SCOPE(subOp) is MEMBAR_SYS | 78:76 | 3 |

#### PIXLD

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x00000925** |
| subOp is PIXLD_COVMASK | 80:78 | 1 |
| subOp is PIXLD_SAMPLEID | 80:78 | 3 |
| always | 73:71 | predicate PT (7) |
| always | 23:16 | GPR def0 |

#### PLOP3_LUT

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x0000081c** |
| always | - | emitNOT(90, src0) |
| always | 89:87 | predicate src0 |
| always | 86:84 | predicate PT (7) |
| always | 83:81 | predicate def0 |
| always | - | emitNOT(80, src1) |
| always | 79:77 | predicate src1 |
| always | 76:72 | op[0] >> 3 |
| always | - | emitNOT(71) |
| always | 70:68 | predicate PT (7) |
| always | 66:64 | op[0] & 7 |
| always | 23:16 | op[1] |

#### VOTE

| Condition | Bits | Value |
|---|---|---|
| always | - | where r = -1, p = -1 |
| for int i = 0; defExists(i); i++; if def(i).getFile() == FILE_GPR | - | r = i |
| for int i = 0; defExists(i); i++; else if def(i).getFile() == FILE_PREDICATE | - | p = i |
| always | 63:32 | **opcode word 1 = 0x00000806** |
| always | 73:72 | subOp |
| if r >= 0 | 23:16 | GPR def(r) |
| otherwise | 23:16 | GPR RZ (255) |
| if p >= 0 | 83:81 | predicate def(p) |
| otherwise | 83:81 | predicate PT (7) |
| src0.getFile() is FILE_PREDICATE | 90 | src0.mod == Modifier(NV50_IR_MOD_NOT) |
| src0.getFile() is FILE_PREDICATE | 89:87 | predicate src0 |
| src0.getFile() is FILE_IMMEDIATE | - | imm = src0->asImm() |
| src0.getFile() is FILE_IMMEDIATE | - | u32 = imm->reg.data.u32 |
| src0.getFile() is FILE_IMMEDIATE | 90 | u32 == 0 |
| src0.getFile() is FILE_IMMEDIATE | 89:87 | predicate PT (7) |

