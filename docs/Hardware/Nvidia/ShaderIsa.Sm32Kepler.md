# NVIDIA shader ISA: SM32/SM35/SM37 (Kepler GK110, GK208, GK20A, GK210) instruction encodings

This file lists the instruction encodings of the second Kepler encoding, used by GK110, GK110B, GK208, GK208B, GK20A
(Tegra K1) and GK210 (SM 3.2, 3.5, 3.7). Scheduling words come before every seven instructions; see
[ShaderIsa.md](ShaderIsa.md#63-kepler-scheduling-words).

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

## NAK encodings (SM32 to SM37)

#### FAdd

| Condition | Bits | Field |
|---|---|---|
| if src1 is a 32-bit immediate that does not fit 20 bits | 63:52 | **opcode 0x400** |
| if src1 is a 32-bit immediate that does not fit 20 bits | 1:0 | functional-unit/form selector 0 |
| if src1 is a 32-bit immediate that does not fit 20 bits | 9:2 | dst: GPR (RZ = 255) |
| if src1 is a 32-bit immediate that does not fit 20 bits | 17:10 | src0: GPR |
| if src1 is a 32-bit immediate that does not fit 20 bits | 57 | src0: abs |
| if src1 is a 32-bit immediate that does not fit 20 bits | 59 | src0: neg |
| if src1 is a 32-bit immediate that does not fit 20 bits | 54:23 | imm32 |
| if src1 is a 32-bit immediate that does not fit 20 bits | 56 | src1.neg |
| if src1 is a 32-bit immediate that does not fit 20 bits | 58 | ftz |
| if src1 is a 32-bit immediate that does not fit 20 bits | 60 | src1.abs |
| otherwise | 63:52 | **opcode 0xc2c (immediate form) / 0x22c (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = true |
| otherwise | 43:42 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| otherwise | 47 | ftz |
| otherwise | 48 | src1.neg |
| otherwise | 49 | src0.abs |
| otherwise | 51 | src0.neg |
| otherwise | 52 | src1.abs |
| otherwise | 53 | saturate |

#### FFma

| Condition | Bits | Field |
|---|---|---|
| always | - | where fneg_fmul = src0.neg ^ src1.neg |
| always | 63:52 | **opcode 0x940 (immediate form) / 0x0c0 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = (src2); float immediate = true |
| always | 51 | fneg_fmul |
| always | 52 | src2.neg |
| always | 53 | saturate |
| always | 55:54 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 56 | ftz |
| always | 57 | dnz |

#### FMnMx

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xc30 (immediate form) / 0x230 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = true |
| always | 44:42 | min: predicate (PT = 7) |
| always | 45 | min: invert |
| always | 47 | ftz |
| always | 48 | src1.neg |
| always | 49 | src0.abs |
| always | 51 | src0.neg |
| always | 52 | src1.abs |

#### FMul

| Condition | Bits | Field |
|---|---|---|
| always | - | where fneg = src0.neg ^ src1.neg |
| if src1 is a 32-bit immediate that does not fit 20 bits | 63:52 | **opcode 0x200** |
| if src1 is a 32-bit immediate that does not fit 20 bits | 1:0 | functional-unit/form selector 2 |
| if src1 is a 32-bit immediate that does not fit 20 bits | 9:2 | dst: GPR (RZ = 255) |
| if src1 is a 32-bit immediate that does not fit 20 bits | 17:10 | src0: GPR (RZ = 255) |
| if src1 is a 32-bit immediate that does not fit 20 bits | 54:23 | limm |
| if src1 is a 32-bit immediate that does not fit 20 bits | 56 | ftz |
| if src1 is a 32-bit immediate that does not fit 20 bits | 57 | dnz |
| if src1 is a 32-bit immediate that does not fit 20 bits | 58 | saturate |
| otherwise | 63:52 | **opcode 0xc34 (immediate form) / 0x234 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = true |
| otherwise | 43:42 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| otherwise | 47 | ftz |
| otherwise | 48 | dnz |
| otherwise | 51 | fneg |
| otherwise | 53 | saturate |

#### Rro

| Condition | Bits | Field |
|---|---|---|
| src is GPR or RZ | 63:52 | **opcode 0xe48** |
| src is GPR or RZ | 1:0 | functional-unit/form selector 2 |
| src is GPR or RZ | 30:23 | src: GPR (RZ = 255) |
| src is c[] constant | 63:52 | **opcode 0x648** |
| src is c[] constant | 1:0 | functional-unit/form selector 2 |
| src is c[] constant | 41:23 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 42 | op: SinCos = 0, Exp2 = 1 |
| always | 48 | src.neg |
| always | 52 | src.abs |

#### MuFu

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x840** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 17:10 | src: GPR |
| always | 49 | src: abs |
| always | 51 | src: neg |
| always | 26:23 | op: Cos = 0, Sin = 1, Exp2 = 2, Log2 = 3, Rcp = 4, Rsq = 5, Rcp64H = 6, Rsq64H = 7, Sqrt = not encodable, Tanh = not encodable |

#### FSet

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x800 (immediate form) / 0x000 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = true |
| always | 44:42 | True: predicate (PT = 7) |
| always | 45 | True: invert |
| always | 46 | src0.neg |
| always | 47 | src1.abs |
| always | 54:51 | set_float_cmp_op: cmp_op |
| always | 55 | true |
| always | 56 | src1.neg |
| always | 57 | src0.abs |
| always | 58 | ftz |

#### FSetP

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xb58 (immediate form) / 0x1d8 (register or c[] form)**, ALU form: dst = unused; src0 = src0; src1 = src1; src2 = unused; float immediate = true |
| always | 4:2 | unused: predicate dst (PT = 7 when unused) |
| always | 7:5 | dst: predicate dst (PT = 7 when unused) |
| always | 44:42 | accum: predicate (PT = 7) |
| always | 45 | accum: invert |
| always | 8 | src1.neg |
| always | 9 | src0.abs |
| always | 46 | src0.neg |
| always | 47 | src1.abs |
| always | 49:48 | set_pred_set_op: set_op |
| always | 50 | ftz |
| always | 54:51 | set_float_cmp_op: cmp_op |

#### FSwz

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x7fc** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 17:10 | src1: GPR (RZ = 255) |
| always | 30:23 | src1: GPR (RZ = 255) |
| always | 43:42 | rnd_mode: NearestEven = 0, NegInf = 1, PosInf = 2, Zero = 3 |
| for each lane i = 0-3 | 32+2i:31+2i (lane 0 at 32:31, lane 3 at 38:37) | op: Add = 0, SubLeft = 1, SubRight = 2, MoveLeft = 3 |
| always | 46:44 | shuffle: Quad0 = 0, Quad1 = 1, Quad2 = 2, Quad3 = 3, SwapHorizontal = 4, SwapVertical = 5 |
| always | 41 | set_tex_ndv: deriv_mode |
| always | 47 | ftz |
| always | 50 | false |

#### DAdd

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xc38 (immediate form) / 0x238 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = true |
| always | 43:42 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 48 | src1.neg |
| always | 49 | src0.abs |
| always | 51 | src0.neg |
| always | 52 | src1.abs |

#### DFma

| Condition | Bits | Field |
|---|---|---|
| always | - | where fneg_fmul = src0.neg ^ src1.neg |
| always | 63:52 | **opcode 0xb38 (immediate form) / 0x1b8 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = (src2); float immediate = true |
| always | 51 | fneg_fmul |
| always | 52 | src2.neg |
| always | 54:53 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### DMnMx

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xc28 (immediate form) / 0x228 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = true |
| always | 44:42 | min: predicate (PT = 7) |
| always | 45 | min: invert |
| always | 48 | src1.neg |
| always | 49 | src0.abs |
| always | 51 | src0.neg |
| always | 52 | src1.abs |

#### DMul

| Condition | Bits | Field |
|---|---|---|
| always | - | where fneg = src0.neg ^ src1.neg |
| always | 63:52 | **opcode 0xc40 (immediate form) / 0x240 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = true |
| always | 43:42 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 51 | fneg |

#### DSetP

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xb40 (immediate form) / 0x1c0 (register or c[] form)**, ALU form: dst = unused; src0 = src0; src1 = src1; src2 = unused; float immediate = true |
| always | 4:2 | unused: predicate dst (PT = 7 when unused) |
| always | 7:5 | dst: predicate dst (PT = 7 when unused) |
| always | 44:42 | accum: predicate (PT = 7) |
| always | 45 | accum: invert |
| always | 8 | src1.neg |
| always | 9 | src0.abs |
| always | 46 | src0.neg |
| always | 47 | src1.abs |
| always | 49:48 | set_pred_set_op: set_op |
| always | 54:51 | set_float_cmp_op: cmp_op |

#### Bfe

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xc00 (immediate form) / 0x200 (register or c[] form)**, ALU form: dst = (dst); src0 = base; src1 = range; src2 = unused; float immediate = false |
| always | 43 | reverse |
| always | 51 | signed |

#### Flo

| Condition | Bits | Field |
|---|---|---|
| src is GPR or RZ | 63:52 | **opcode 0xe18** |
| src is GPR or RZ | 1:0 | functional-unit/form selector 2 |
| src is GPR or RZ | 30:23 | src: GPR (RZ = 255) |
| src is c[] constant | 63:52 | **opcode 0x618** |
| src is c[] constant | 1:0 | functional-unit/form selector 2 |
| src is c[] constant | 41:23 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 43 | src.not |
| always | 44 | return_shift_amount |
| always | 51 | signed |
| always | 9:2 | dst: GPR (RZ = 255) |

#### IAdd2

| Condition | Bits | Field |
|---|---|---|
| if let (limm) = src1.as_imm_not_i20() | 63:52 | **opcode 0x400** |
| if let (limm) = src1.as_imm_not_i20() | 1:0 | functional-unit/form selector 1 |
| if let (limm) = src1.as_imm_not_i20() | 9:2 | dst: GPR (RZ = 255) |
| if let (limm) = src1.as_imm_not_i20() | 17:10 | src0: GPR (RZ = 255) |
| if let (limm) = src1.as_imm_not_i20() | 54:23 | limm |
| if let (limm) = src1.as_imm_not_i20() | 59 | src0.neg |
| if let (limm) = src1.as_imm_not_i20() | 55 | carry_out |
| if let (limm) = src1.as_imm_not_i20() | 56 | false |
| otherwise | 63:52 | **opcode 0xc08 (immediate form) / 0x208 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = false |
| otherwise | 52 | src0.neg |
| otherwise | 51 | src1.neg |
| otherwise | 50 | carry_out |
| otherwise | 46 | false |

#### IAdd2X

| Condition | Bits | Field |
|---|---|---|
| if let (limm) = src1.as_imm_not_i20() | 63:52 | **opcode 0x400** |
| if let (limm) = src1.as_imm_not_i20() | 1:0 | functional-unit/form selector 1 |
| if let (limm) = src1.as_imm_not_i20() | 9:2 | dst: GPR (RZ = 255) |
| if let (limm) = src1.as_imm_not_i20() | 17:10 | src0: GPR (RZ = 255) |
| if let (limm) = src1.as_imm_not_i20() | 54:23 | limm |
| if let (limm) = src1.as_imm_not_i20() | 59 | src0.not |
| if let (limm) = src1.as_imm_not_i20() | 55 | carry_out |
| if let (limm) = src1.as_imm_not_i20() | 56 | true |
| otherwise | 63:52 | **opcode 0xc08 (immediate form) / 0x208 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = false |
| otherwise | 52 | src0.not |
| otherwise | 51 | src1.not |
| otherwise | 50 | carry_out |
| otherwise | 46 | true |

#### IMad

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xa00 (immediate form) / 0x110 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = (src2); float immediate = false |
| always | 56 | signed |
| always | 55 | src0.neg ^ src1.neg |
| always | 54 | src2.neg |
| always | 51 | signed |

#### IMul

| Condition | Bits | Field |
|---|---|---|
| if let (limm) = src1.as_imm_not_i20() | 63:52 | **opcode 0x280** |
| if let (limm) = src1.as_imm_not_i20() | 1:0 | functional-unit/form selector 2 |
| if let (limm) = src1.as_imm_not_i20() | 9:2 | dst: GPR (RZ = 255) |
| if let (limm) = src1.as_imm_not_i20() | 17:10 | src0: GPR (RZ = 255) |
| if let (limm) = src1.as_imm_not_i20() | 54:23 | limm |
| if let (limm) = src1.as_imm_not_i20() | 58 | signed[1] |
| if let (limm) = src1.as_imm_not_i20() | 57 | signed[0] |
| if let (limm) = src1.as_imm_not_i20() | 56 | high |
| otherwise | 63:52 | **opcode 0xc1c (immediate form) / 0x21c (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = false |
| otherwise | 44 | signed[1] |
| otherwise | 43 | signed[0] |
| otherwise | 42 | high |

#### IMnMx

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xc10 (immediate form) / 0x210 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = false |
| always | 44:42 | min: predicate (PT = 7) |
| always | 45 | min: invert |
| always | 51 | cmp_type: U32 = false, I32 = true |

#### ISetP

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xb30 (immediate form) / 0x1b0 (register or c[] form)**, ALU form: dst = unused; src0 = src0; src1 = src1; src2 = unused; float immediate = false |
| always | 4:2 | unused: predicate dst (PT = 7 when unused) |
| always | 7:5 | dst: predicate dst (PT = 7 when unused) |
| always | 44:42 | accum: predicate (PT = 7) |
| always | 45 | accum: invert |
| always | 46 | ex |
| always | 49:48 | set_pred_set_op: set_op |
| always | 51 | cmp_type: U32 = 0, I32 = 1 |
| always | 54:52 | set_int_cmp_op: cmp_op |

#### Lop2

| Condition | Bits | Field |
|---|---|---|
| if let (limm) = src1.as_imm_not_i20() | 63:52 | **opcode 0x200** |
| if let (limm) = src1.as_imm_not_i20() | 1:0 | functional-unit/form selector 0 |
| if let (limm) = src1.as_imm_not_i20() | 9:2 | dst: GPR (RZ = 255) |
| if let (limm) = src1.as_imm_not_i20() | 17:10 | src0: GPR (RZ = 255) |
| if let (limm) = src1.as_imm_not_i20() | 54:23 | limm |
| if let (limm) = src1.as_imm_not_i20() | 57:56 | op: And = 0, Or = 1, Xor = 2, PassB = not encodable |
| if let (limm) = src1.as_imm_not_i20() | 58 | src0.not |
| if let (limm) = src1.as_imm_not_i20() | 59 | src1.not |
| otherwise | 63:52 | **opcode 0xc20 (immediate form) / 0x220 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = false |
| otherwise | 42 | src0.not |
| otherwise | 43 | src1.not |
| otherwise | 45:44 | op: And = 0, Or = 1, Xor = 2, PassB = 3 |

#### PopC

| Condition | Bits | Field |
|---|---|---|
| always | - | where mask = from(0).bnot() |
| always | 63:52 | **opcode 0xc04 (immediate form) / 0x204 (register or c[] form)**, ALU form: dst = (dst); src0 = mask; src1 = src; src2 = unused; float immediate = false |
| always | 42 | mask.not |
| always | 43 | src.not |

#### Shf

| Condition | Bits | Field |
|---|---|---|
| if right | 63:52 | **opcode 0xc7c (immediate form) / 0x27c (register or c[] form)**, ALU form: dst = (dst); src0 = low; src1 = shift; src2 = (high); float immediate = false |
| otherwise | 63:52 | **opcode 0xb7c (immediate form) / 0x1fc (register or c[] form)**, ALU form: dst = (dst); src0 = low; src1 = shift; src2 = (high); float immediate = false |
| always | 53 | wrap |
| always | 52 | false |
| always | 51 | right && dst_high |
| always | 50 | false |
| always | 41:40 | data_type: I32 = 0, U32 = 0, U64 = 2, I64 = 3, _ = not encodable |

#### Shl

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xc24 (immediate form) / 0x224 (register or c[] form)**, ALU form: dst = (dst); src0 = src; src1 = shift; src2 = unused; float immediate = false |
| always | 42 | wrap |

#### Shr

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xc14 (immediate form) / 0x214 (register or c[] form)**, ALU form: dst = (dst); src0 = src; src1 = shift; src2 = unused; float immediate = false |
| always | 42 | wrap |
| always | 51 | signed |

#### F2F

| Condition | Bits | Field |
|---|---|---|
| always | 9:2 | dst: GPR (RZ = 255) |
| always | - | where src = src.clone().without_swizzle() |
| src is GPR or RZ | 63:52 | **opcode 0xe54** |
| src is GPR or RZ | 1:0 | functional-unit/form selector 2 |
| src is GPR or RZ | 30:23 | src: GPR (RZ = 255) |
| src is c[] constant | 63:52 | **opcode 0x654** |
| src is c[] constant | 1:0 | functional-unit/form selector 2 |
| src is c[] constant | 41:23 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 11:10 | (dst_type.bits() / 8).ilog2() |
| always | 13:12 | (src_type.bits() / 8).ilog2() |
| always | 43:42 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 44 | src.src_swizzle == Yy |
| always | 45 | integer_rnd |
| always | 47 | ftz |
| always | 48 | src.neg |
| always | 50 | false |
| always | 52 | src.abs |
| always | 53 | false |

#### F2I

| Condition | Bits | Field |
|---|---|---|
| always | 9:2 | dst: GPR (RZ = 255) |
| src is GPR or RZ | 63:52 | **opcode 0xe58** |
| src is GPR or RZ | 1:0 | functional-unit/form selector 2 |
| src is GPR or RZ | 30:23 | src: GPR (RZ = 255) |
| src is c[] constant | 63:52 | **opcode 0x658** |
| src is c[] constant | 1:0 | functional-unit/form selector 2 |
| src is c[] constant | 41:23 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 11:10 | (dst_type.bits() / 8).ilog2() |
| always | 13:12 | (src_type.bits() / 8).ilog2() |
| always | 14 | dst_type.is_signed() |
| always | 43:42 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 44 | src.src_swizzle == Yy |
| always | 47 | ftz |
| always | 48 | src.neg |
| always | 50 | false |
| always | 52 | src.abs |
| always | 53 | false |

#### I2F

| Condition | Bits | Field |
|---|---|---|
| always | 9:2 | dst: GPR (RZ = 255) |
| src is GPR or RZ | 63:52 | **opcode 0xe5c** |
| src is GPR or RZ | 1:0 | functional-unit/form selector 2 |
| src is GPR or RZ | 30:23 | src: GPR (RZ = 255) |
| src is c[] constant | 63:52 | **opcode 0x65c** |
| src is c[] constant | 1:0 | functional-unit/form selector 2 |
| src is c[] constant | 41:23 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 11:10 | (dst_type.bits() / 8).ilog2() |
| always | 13:12 | (src_type.bits() / 8).ilog2() |
| always | 15 | src_type.is_signed() |
| always | 43:42 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 45:44 | 0 |
| always | 48 | src.neg |
| always | 50 | false |
| always | 52 | false |

#### I2I

| Condition | Bits | Field |
|---|---|---|
| always | 9:2 | dst: GPR (RZ = 255) |
| src is GPR or RZ | 63:52 | **opcode 0xe60** |
| src is GPR or RZ | 1:0 | functional-unit/form selector 2 |
| src is GPR or RZ | 30:23 | src: GPR (RZ = 255) |
| src is c[] constant | 63:52 | **opcode 0x660** |
| src is c[] constant | 1:0 | functional-unit/form selector 2 |
| src is c[] constant | 41:23 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 11:10 | (dst_type.bits() / 8).ilog2() |
| always | 13:12 | (src_type.bits() / 8).ilog2() |
| always | 14 | dst_type.is_signed() |
| always | 15 | src_type.is_signed() |
| always | 45:44 | 0 |
| always | 48 | neg |
| always | 50 | false |
| always | 52 | abs |
| always | 53 | saturate |

#### Mov

| Condition | Bits | Field |
|---|---|---|
| src is GPR or RZ | 63:52 | **opcode 0xe4c** |
| src is GPR or RZ | 1:0 | functional-unit/form selector 2 |
| src is GPR or RZ | 30:23 | src: GPR (RZ = 255) |
| src is GPR or RZ | 45:42 | quad_lanes |
| src is immediate | 63:52 | **opcode 0x747** |
| src is immediate | 1:0 | functional-unit/form selector 2 |
| src is immediate | 54:23 | limm |
| src is immediate | 17:14 | quad_lanes |
| src is c[] constant | 63:52 | **opcode 0x64c** |
| src is c[] constant | 1:0 | functional-unit/form selector 2 |
| src is c[] constant | 41:23 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src is c[] constant | 45:42 | quad_lanes |
| always | 9:2 | dst: GPR (RZ = 255) |

#### Prmt

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xb60 (immediate form) / 0x1e0 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = sel; src2 = (src1); float immediate = false |
| always | 53:51 | mode: Index = 0, Forward4Extract = 1, Backward4Extract = 2, Replicate8 = 3, EdgeClampLeft = 4, EdgeClampRight = 5, Replicate16 = 6 |

#### Sel

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xc50 (immediate form) / 0x250 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = unused; float immediate = false |
| always | 44:42 | cond: predicate (PT = 7) |
| always | 45 | cond: invert |

#### Shfl

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x788** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 53:51 | in_bounds: predicate dst (PT = 7 when unused) |
| always | 17:10 | src: GPR (RZ = 255) |
| always | 34:33 | op: Idx = 0, Up = 1, Down = 2, Bfly = 3 |
| lane is GPR or RZ | 30:23 | lane: GPR (RZ = 255) |
| lane is GPR or RZ | 31 | false |
| lane is immediate | 27:23 | imm32 |
| lane is immediate | 31 | true |
| c is GPR or RZ | 32 | false |
| c is GPR or RZ | 49:42 | c: GPR (RZ = 255) |
| c is immediate | 32 | true |
| c is immediate | 49:37 | imm32 |

#### PSetP

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x848** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 7:5 | dst0: predicate dst (PT = 7 when unused) |
| always | 4:2 | dst1: predicate dst (PT = 7 when unused) |
| always | 16:14 | src0: predicate (PT = 7) |
| always | 17 | src0: invert |
| always | 34:32 | src1: predicate (PT = 7) |
| always | 35 | src1: invert |
| always | 44:42 | src2: predicate (PT = 7) |
| always | 45 | src2: invert |
| always | 28:27 | set_pred_set_op: ops[0] |
| always | 49:48 | set_pred_set_op: ops[1] |

#### Tex

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:52 | **opcode 0x600** |
| tex is Bound(idx) | 1:0 | functional-unit/form selector 1 |
| tex is Bound(idx) | 59:47 | idx |
| tex is Bindless | 63:52 | **opcode 0x7d8** |
| tex is Bindless | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst0: GPR (RZ = 255) |
| always | 17:10 | src0: GPR (RZ = 255) |
| always | 30:23 | src1: GPR (RZ = 255) |
| always | 31 | nodep |
| always | 33:32 | 0x2 |
| always | 37:34 | channel_mask.to_bits() |
| always | 40:38 | set_tex_dim: dim |
| always | 41 | set_tex_ndv: deriv_mode |
| always | 42 | z_cmpr |
| always | 43 | offset_mode == AddOffI |
| always | 46:44 | set_tex_lod_mode: lod_mode |

#### Tld

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:52 | **opcode 0x700** |
| tex is Bound(idx) | 1:0 | functional-unit/form selector 2 |
| tex is Bound(idx) | 59:47 | idx |
| tex is Bindless | 63:52 | **opcode 0x780** |
| tex is Bindless | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst0: GPR (RZ = 255) |
| always | 17:10 | src0: GPR (RZ = 255) |
| always | 30:23 | src1: GPR (RZ = 255) |
| always | 31 | nodep |
| always | 33:32 | 0x2 |
| always | 37:34 | channel_mask.to_bits() |
| always | 40:38 | set_tex_dim: dim |
| always | 41 | offset_mode == AddOffI |
| always | 42 | false |
| always | 43 | is_ms |
| always | 44 | lod_mode == Lod |

#### Tld4

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:52 | **opcode 0x700** |
| tex is Bound(idx) | 1:0 | functional-unit/form selector 1 |
| tex is Bound(idx) | 59:47 | idx |
| tex is Bindless | 63:52 | **opcode 0x7dc** |
| tex is Bindless | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst0: GPR (RZ = 255) |
| always | 17:10 | src0: GPR (RZ = 255) |
| always | 30:23 | src1: GPR (RZ = 255) |
| always | 31 | nodep |
| always | 33:32 | 0x2 |
| always | 37:34 | channel_mask.to_bits() |
| always | 40:38 | set_tex_dim: dim |
| always | 42 | z_cmpr |
| always | 44:43 | offset_mode: unused = 0, AddOffI = 1, PerPx = 2 |
| always | 46:45 | comp |

#### Tmml

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:52 | **opcode 0x768** |
| tex is Bound(idx) | 1:0 | functional-unit/form selector 1 |
| tex is Bound(idx) | 59:47 | idx |
| tex is Bindless | 63:52 | **opcode 0x7e8** |
| tex is Bindless | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst0: GPR (RZ = 255) |
| always | 17:10 | src0: GPR (RZ = 255) |
| always | 30:23 | src1: GPR (RZ = 255) |
| always | 31 | nodep |
| always | 33:32 | 0x2 |
| always | 37:34 | channel_mask.to_bits() |
| always | 40:38 | set_tex_dim: dim |
| always | 41 | set_tex_ndv: deriv_mode |

#### Txd

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:52 | **opcode 0x760** |
| tex is Bound(idx) | 1:0 | functional-unit/form selector 1 |
| tex is Bound(idx) | 59:47 | idx |
| tex is Bindless | 63:52 | **opcode 0x7e0** |
| tex is Bindless | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst0: GPR (RZ = 255) |
| always | 17:10 | src0: GPR (RZ = 255) |
| always | 30:23 | src1: GPR (RZ = 255) |
| always | 31 | nodep |
| always | 33:32 | 0x2 |
| always | 37:34 | channel_mask.to_bits() |
| always | 40:38 | set_tex_dim: dim |
| always | 54 | offset_mode == AddOffI |

#### Txq

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:52 | **opcode 0x754** |
| tex is Bound(idx) | 1:0 | functional-unit/form selector 2 |
| tex is Bound(idx) | 53:41 | idx |
| tex is Bindless | 63:52 | **opcode 0x7d4** |
| tex is Bindless | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst0: GPR (RZ = 255) |
| always | 17:10 | src: GPR (RZ = 255) |
| always | 30:25 | query: Dimension = 1, TextureType = 2, SamplerPos = 5 |
| always | 31 | nodep |
| always | 33:32 | 0x2 |
| always | 37:34 | channel_mask.to_bits() |

#### SuClamp

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xb00 (immediate form) / 0x180 (register or c[] form)**, ALU form: dst = (dst); src0 = coords; src1 = params; src2 = unused; float immediate = false |
| always | 47:42 | imm |
| always | 50:48 | out_of_bounds: predicate dst (PT = 7 when unused) |
| always | 51 | is_s32 |
| always | 55:52 | mode + round |
| always | 56 | is_2d |

#### SuBfm

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xb68 (immediate form) / 0x1e8 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = (src2); float immediate = false |
| always | 50 | is_3d |
| always | 53:51 | pdst: predicate dst (PT = 7 when unused) |

#### SuEau

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xb6c (immediate form) / 0x1ec (register or c[] form)**, ALU form: dst = (dst); src0 = off; src1 = bit_field; src2 = (addr); float immediate = false |

#### IMadSp

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xa40 (immediate form) / 0x140 (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1; src2 = (src2); float immediate = false |
| mode is Explicit([src0, src1, src2]) | 51 | src0.sign() |
| mode is Explicit([src0, src1, src2]) | 53:52 | src0.unsigned(): U32 = 0, U24 = 1, U16Lo = 2, U16Hi = 3, _ = not encodable |
| mode is Explicit([src0, src1, src2]) | 55:54 | src2.unsigned(): U32 = 0, U24 = 1, U16Lo = 2, U16Hi = not encodable |
| mode is Explicit([src0, src1, src2]) | 56 | src1.sign() |
| mode is Explicit([src0, src1, src2]) | 57 | src1.unsigned(): U24 = 1, U16Lo = 0, _ = not encodable |
| mode is FromSrc1 | 55:54 | 3 |

#### SuLdGa

| Condition | Bits | Field |
|---|---|---|
| format is c[] constant | 63:52 | **opcode 0x300** |
| format is c[] constant | 1:0 | functional-unit/form selector 2 |
| format is c[] constant | 58:56 | set_mem_type: mem_type |
| format is c[] constant | 55:54 | set_ld_cache_op: cache_op |
| format is c[] constant | 41:23 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| format is GPR or RZ | 63:52 | **opcode 0x798** |
| format is GPR or RZ | 1:0 | functional-unit/form selector 2 |
| format is GPR or RZ | 35:33 | set_mem_type: mem_type |
| format is GPR or RZ | 32:31 | set_ld_cache_op: cache_op |
| format is GPR or RZ | 30:23 | format: GPR (RZ = 255) |
| always | 44:42 | out_of_bounds: predicate (PT = 7) |
| always | 45 | out_of_bounds: invert |
| always | 47:46 | 0 |
| always | 53:52 | set_su_ga_offset_mode: offset_mode |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 17:10 | addr: GPR (RZ = 255) |

#### SuStGa

| Condition | Bits | Field |
|---|---|---|
| format is c[] constant | 63:52 | **opcode 0x380** |
| format is c[] constant | 1:0 | functional-unit/form selector 2 |
| format is c[] constant | 3:2 | 0 |
| format is c[] constant; image_access is Binary(mem_type) | 7:4 | 0 |
| format is c[] constant; image_access is Binary(mem_type) | 58:56 | set_mem_type: mem_type |
| format is c[] constant; image_access is Formatted(mask) | 7:4 | mask.to_bits() |
| format is c[] constant; image_access is Formatted(mask) | 58:56 | 0 |
| format is c[] constant | 9:8 | set_su_ga_offset_mode: offset_mode |
| format is c[] constant | 41:23 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| format is c[] constant | 55:54 | set_st_cache_op: cache_op |
| format is GPR or RZ | 63:52 | **opcode 0x79c** |
| format is GPR or RZ | 1:0 | functional-unit/form selector 2 |
| format is GPR or RZ | 9:2 | format: GPR (RZ = 255) |
| format is GPR or RZ | 24:23 | 0 |
| format is GPR or RZ; image_access is Binary(mem_type) | 28:25 | 0 |
| format is GPR or RZ; image_access is Binary(mem_type) | 35:33 | set_mem_type: mem_type |
| format is GPR or RZ; image_access is Formatted(mask) | 28:25 | mask.to_bits() |
| format is GPR or RZ; image_access is Formatted(mask) | 35:33 | 0 |
| format is GPR or RZ | 30:29 | set_su_ga_offset_mode: offset_mode |
| format is GPR or RZ | 32:31 | set_st_cache_op: cache_op |
| always | 52:50 | out_of_bounds: predicate (PT = 7) |
| always | 53 | out_of_bounds: invert |
| always | 17:10 | addr: GPR (RZ = 255) |
| always | 49:42 | data: GPR (RZ = 255) |

#### Ld

| Condition | Bits | Field |
|---|---|---|
| access.space is Global(_) | 63:52 | **opcode 0xc00** |
| access.space is Global(_) | 1:0 | functional-unit/form selector 0 |
| access.space is Global(_) | 54:23 | offset |
| access.space is Global(_) | 58:55 | set_mem_access: access |
| access.space is Global(_) | 60:59 | set_ld_cache_op: access.ld_cache_op(e.sm) |
| access.space is Local \| Shared | 63:52 | **opcode opc** |
| access.space is Local \| Shared | 1:0 | functional-unit/form selector 2 |
| access.space is Local \| Shared | 46:23 | offset |
| access.space is Local \| Shared | 48:47 | set_ld_cache_op: access.ld_cache_op(e.sm) |
| access.space is Local \| Shared | 53:50 | set_mem_access: access |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 17:10 | addr: GPR (RZ = 255) |

#### Ldc

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x7c8** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 17:10 | offset: GPR (RZ = 255) |
| always | 38:23 | cb.offset |
| always | 43:39 | cb_idx |
| always | 48:47 | mode: Indexed = 0, IndexedLinear = 1, IndexedSegmented = 2, IndexedSegmentedLinear = 3 |
| always | 53:51 | set_mem_type: mem_type |

#### LdSharedLock

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x774** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 17:10 | addr: GPR (RZ = 255) |
| always | 46:23 | offset |
| always | 50:48 | locked: predicate dst (PT = 7 when unused) |
| always | 53:51 | set_mem_type: mem_type |

#### St

| Condition | Bits | Field |
|---|---|---|
| access.space is Global(_) | 63:52 | **opcode 0xe00** |
| access.space is Global(_) | 1:0 | functional-unit/form selector 0 |
| access.space is Global(_) | 54:23 | offset |
| access.space is Global(_) | 58:55 | set_mem_access: access |
| access.space is Global(_) | 60:59 | set_st_cache_op: access.st_cache_op(e.sm) |
| access.space is Local \| Shared | 63:52 | **opcode opc** |
| access.space is Local \| Shared | 1:0 | functional-unit/form selector 2 |
| access.space is Local \| Shared | 46:23 | offset |
| access.space is Local \| Shared | 48:47 | set_st_cache_op: access.st_cache_op(e.sm) |
| access.space is Local \| Shared | 53:50 | set_mem_access: access |
| always | 9:2 | data: GPR (RZ = 255) |
| always | 17:10 | addr: GPR (RZ = 255) |

#### StSCheckUnlock

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x784** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | data: GPR (RZ = 255) |
| always | 17:10 | addr: GPR (RZ = 255) |
| always | 46:23 | offset |
| always | 48:47 | set_st_cache_op: WriteBack |
| always | 50:48 | locked: predicate dst (PT = 7 when unused) |
| always | 53:51 | set_mem_type: mem_type |

#### Atom

| Condition | Bits | Field |
|---|---|---|
| mem_space is Global(addr_type); if let CmpExch(cmp_src) = atom_op | 63:52 | **opcode 0x778** |
| mem_space is Global(addr_type); if let CmpExch(cmp_src) = atom_op | 1:0 | functional-unit/form selector 2 |
| mem_space is Global(addr_type); if let CmpExch(cmp_src) = atom_op | 9:2 | dst: GPR (RZ = 255) |
| mem_space is Global(addr_type) | 30:23 | data_src: GPR (RZ = 255) |
| mem_space is Global(addr_type) | 52 | data_type |
| mem_space is Global(addr_type) | 54:53 | data_layout |
| otherwise | 63:52 | **opcode 0x680** |
| otherwise | 1:0 | functional-unit/form selector 2 |
| otherwise | 9:2 | dst: GPR (RZ = 255) |
| otherwise | 30:23 | data: GPR (RZ = 255) |
| otherwise | 54:52 | data_type |
| otherwise | 58:55 | set_atom_op: atom_op |
| always | 17:10 | addr: GPR (RZ = 255) |
| always | 50:31 | addr_offset |
| always | 51 | addr_type: A32 = 0, A64 = 1 |

#### AL2P

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x7d0** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 17:10 | offset: GPR (RZ = 255) |
| always | 33:23 | addr |
| always | 35 | output |
| always | 51:50 | 0 |

#### ALd

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x7ec** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 17:10 | offset: GPR (RZ = 255) |
| always | 33:23 | addr |
| always | 34 | patch |
| always | 35 | output |
| always | 49:42 | vtx: GPR (RZ = 255) |
| always | 51:50 | comps - 1 |

#### ASt

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x7f0** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | data: GPR (RZ = 255) |
| always | 17:10 | offset: GPR (RZ = 255) |
| always | 33:23 | addr |
| always | 34 | patch |
| always | 49:42 | vtx: GPR (RZ = 255) |
| always | 51:50 | comps - 1 |

#### Ipa

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x748** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 49:42 | offset: GPR (RZ = 255) |
| always | 30:23 | inv_w: GPR (RZ = 255) |
| always | 41:31 | addr |
| always | 17:10 | Zero: GPR (RZ = 255) |
| always | 50 | false |
| always | 52:51 | loc: Default = 0, Centroid = 1, Offset = 2 |
| always | 54:53 | freq: Pass = 0, PassMulW = 1, Constant = 2, State = 3 |

#### CCtl

| Condition | Bits | Field |
|---|---|---|
| mem_space is Global(addr_type) | 63:52 | **opcode 0x7b0** |
| mem_space is Global(addr_type) | 1:0 | functional-unit/form selector 2 |
| mem_space is Global(addr_type) | 54:25 | addr_offset / 4 |
| mem_space is Global(addr_type) | 55 | addr_type: A32 = 0, A64 = 1 |
| mem_space is Shared | 63:52 | **opcode 0x7c0** |
| mem_space is Shared | 1:0 | functional-unit/form selector 2 |
| mem_space is Shared | 46:25 | addr_offset / 4 |
| always | 5:2 | op: Qry1 = 0, PF1 = 1, PF1_5 = 2, PF2 = 3, WB = 4, IV = 5, IVAll = 6, RS = 7, RSLB = 7, op = not encodable |
| always | 17:10 | addr: GPR (RZ = 255) |

#### MemBar

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x7cc** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 11:10 | scope: CTA = 0, GPU = 1, System = 2 |

#### Bra

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x120** |
| always | 1:0 | functional-unit/form selector 0 |
| always | 5:2 | 0xf |
| always | 46:23 | set_rel_offset: target |

#### SSy

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x148** |
| always | 1:0 | functional-unit/form selector 0 |
| always | 7:2 | 0xf |
| always | 46:23 | set_rel_offset: target |

#### Sync

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x858** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 13:10 | 0xf |
| always | 22 | true |

#### Brk

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x1a0** |
| always | 1:0 | functional-unit/form selector 0 |
| always | 7:2 | 0xf |

#### PBk

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x150** |
| always | 1:0 | functional-unit/form selector 0 |
| always | 7:2 | 0xf |
| always | 46:23 | set_rel_offset: target |

#### Cont

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x1a8** |
| always | 1:0 | functional-unit/form selector 0 |
| always | 7:2 | 0xf |

#### PCnt

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x158** |
| always | 1:0 | functional-unit/form selector 0 |
| always | 7:2 | 0xf |
| always | 46:23 | set_rel_offset: target |

#### Exit

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x180** |
| always | 1:0 | functional-unit/form selector 0 |
| always | 7:2 | 0xf |

#### Bar

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x854** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 17:10 | Zero: GPR (RZ = 255) |
| always | 30:23 | Zero: GPR (RZ = 255) |
| always | 37:35 | 0 |
| always | 39:38 | 0 |
| always | 44:42 | True: predicate (PT = 7) |
| always | 45 | True: invert |

#### TexDepBar

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x770** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 28:23 | textures_left |

#### ViLd

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x7f8** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 17:10 | idx: GPR (RZ = 255) |
| always | 30:23 | off |

#### Kill

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x198** |
| always | 1:0 | functional-unit/form selector 0 |
| always | 7:2 | 0xf |

#### Nop

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x858** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 13:10 | 0xf |

#### PixLd

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x7f4** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 17:10 | 0: GPR (RZ = 255) |
| always | 30:23 | 0 |
| always | 36:34 | val: MsCount = 0, CovMask = 1, Covered = 2, Offset = 3, CentroidOffset = 4, MyIndex = 5, other = not encodable |
| always | 50:48 | unused: predicate dst (PT = 7 when unused) |

#### S2R

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x864** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | dst: GPR (RZ = 255) |
| always | 30:23 | idx |

#### Vote

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0x86c** |
| always | 1:0 | functional-unit/form selector 2 |
| always | 9:2 | ballot: GPR (RZ = 255) |
| always | 50:48 | vote: predicate dst (PT = 7 when unused) |
| always | 44:42 | pred: predicate (PT = 7) |
| always | 45 | pred: invert |
| always | 52:51 | op: All = 0, Any = 1, Eq = 2 |

#### Out

| Condition | Bits | Field |
|---|---|---|
| always | 63:52 | **opcode 0xb70 (immediate form) / 0x1f0 (register or c[] form)**, ALU form: dst = (dst); src0 = handle; src1 = stream; src2 = unused; float immediate = false |
| always | 43:42 | out_type: Emit = 1, Cut = 2, EmitThenCut = 3 |

### Helper field encodings

Value tables of the multi-bit fields referred to above by helper name. The bit range is given by the caller.

#### set_float_cmp_op (SM32Encoder)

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

#### set_pred_set_op (SM32Encoder)

Selector `op`:

| Value of selector | Encoding |
|---|---|
| And | 0 |
| Or | 1 |
| Xor | 2 |

| Condition | Bits | Field |
|---|---|---|
| always | range | op: And = 0, Or = 1, Xor = 2 |

#### set_int_cmp_op (SM32Encoder)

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

#### set_tex_dim (SM32Encoder)

Selector `dim`:

| Value of selector | Encoding |
|---|---|
| _1D | 0 |
| Array1D | 1 |
| _2D | 2 |
| Array2D | 3 |
| _3D | 4 |
| Cube | 6 |
| ArrayCube | 7 |

| Condition | Bits | Field |
|---|---|---|
| always | range | dim: _1D = 0, Array1D = 1, _2D = 2, Array2D = 3, _3D = 4, Cube = 6, ArrayCube = 7 |

#### set_tex_lod_mode (SM32Encoder)

Selector `lod_mode`:

| Value of selector | Encoding |
|---|---|
| Auto | 0 |
| Zero | 1 |
| Bias | 2 |
| Lod | 3 |
| _ | not encodable |

| Condition | Bits | Field |
|---|---|---|
| always | range | lod_mode: Auto = 0, Zero = 1, Bias = 2, Lod = 3, _ = not encodable |

#### set_tex_ndv (SM32Encoder)

Selector `deriv_mode`:

| Value of selector | Encoding |
|---|---|
| Auto | false |
| NonDivergent | true |
| _ | not encodable |

| Condition | Bits | Field |
|---|---|---|
| always | bit | ndv |

#### set_ld_cache_op (SM32Encoder)

Selector `op`:

| Value of selector | Encoding |
|---|---|
| CacheAll | 0 |
| CacheGlobal | 1 |
| CacheStreaming | 2 |
| CacheInvalidate | 3 |
| _ | not encodable |

| Condition | Bits | Field |
|---|---|---|
| always | range | cache_op |

#### set_st_cache_op (SM32Encoder)

Selector `op`:

| Value of selector | Encoding |
|---|---|
| WriteBack | 0 |
| CacheGlobal | 1 |
| CacheStreaming | 2 |
| WriteThrough | 3 |

| Condition | Bits | Field |
|---|---|---|
| always | range | cache_op |

#### set_su_ga_offset_mode (SM32Encoder)

Selector `off_type`:

| Value of selector | Encoding |
|---|---|
| U32 | 0 |
| S32 | 1 |
| U8 | 2 |
| S8 | 3 |

| Condition | Bits | Field |
|---|---|---|
| always | range | off_type: U32 = 0, S32 = 1, U8 = 2, S8 = 3 |

#### set_mem_type (SM32Encoder)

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

#### set_mem_access (SM32Encoder)

Selector `access.space.addr_type()`:

| Value of selector | Encoding |
|---|---|
| A32 | 0 |
| A64 | 1 |

| Condition | Bits | Field |
|---|---|---|
| always | range.start..range.start + 1 | access.space.addr_type(): A32 = 0, A64 = 1 |
| always | - | set_mem_type(range.start + 1..range.end, access.mem_type) |

#### set_atom_op (SM32Encoder)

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

#### set_rel_offset (SM32Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | - | where ip = u32::try_from(ip).unwrap() |
| always | - | where ip = i32::try_from(ip).unwrap() |
| always | - | where target_ip = labels.get(label).unwrap() |
| always | - | where target_ip = u32::try_from(target_ip).unwrap() |
| always | - | where target_ip = i32::try_from(target_ip).unwrap() |
| always | - | where rel_offset = target_ip - ip - 8 |
| always | range | rel_offset |

## Codegen encodings (GK110 emitter)

#### srcId (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where r = srcExists(s) ? SDATA(src(s)).id : GK110_GPR_ZERO |

#### RoundMode (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where rint = false |
| rnd is ROUND_MI | - | rint = true |
| rnd is ROUND_MI or ROUND_M | - | n = 1 |
| rnd is ROUND_PI | - | rint = true |
| rnd is ROUND_PI or ROUND_P | - | n = 2 |
| rnd is ROUND_ZI | - | rint = true |
| rnd is ROUND_ZI or ROUND_Z | - | n = 3 |
| rnd is default | - | rint = rnd == ROUND_NI |
| rnd is default | - | n = 0 |

#### RoundModeF (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| rnd is ROUND_M | - | n = 1 |
| rnd is ROUND_P | - | n = 2 |
| rnd is ROUND_Z | - | n = 3 |
| rnd is default | - | n = 0 |

#### RoundModeI (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| rnd is ROUND_MI | - | n = 1 |
| rnd is ROUND_PI | - | n = 2 |
| rnd is ROUND_ZI | - | n = 3 |
| rnd is default | - | n = 0 |

#### CondCode (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| cc is CC_FL | - | n = 0x00 |
| cc is CC_LT | - | n = 0x01 |
| cc is CC_EQ | - | n = 0x02 |
| cc is CC_LE | - | n = 0x03 |
| cc is CC_GT | - | n = 0x04 |
| cc is CC_NE | - | n = 0x05 |
| cc is CC_GE | - | n = 0x06 |
| cc is CC_LTU | - | n = 0x09 |
| cc is CC_EQU | - | n = 0x0a |
| cc is CC_LEU | - | n = 0x0b |
| cc is CC_GTU | - | n = 0x0c |
| cc is CC_NEU | - | n = 0x0d |
| cc is CC_GEU | - | n = 0x0e |
| cc is CC_TR | - | n = 0x0f |
| cc is CC_NO | - | n = 0x10 |
| cc is CC_NC | - | n = 0x11 |
| cc is CC_NS | - | n = 0x12 |
| cc is CC_NA | - | n = 0x13 |
| cc is CC_A | - | n = 0x14 |
| cc is CC_S | - | n = 0x15 |
| cc is CC_C | - | n = 0x16 |
| cc is CC_O | - | n = 0x17 |
| cc is default | - | n = 0 |

#### Predicate (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if predSrc >= 0 | 18+ | register index of src(predSrc) |
| if predSrc >= 0; if cc == CC_NOT_P | 21 | 8 << 18 (word 0) |
| otherwise | 20:18 | 7 << 18 (word 0) |

#### setCAddress14 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where addr = res.data.offset / 4 |
| always | 23+ | addr & 0x01ff |
| always | - | word 1 \|= (addr & 0x3e00) >> 9 |
| always | 37+ | res.fileIndex |

#### setShortImmediate (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where u32 = getSrc(s)->asImm()->reg.data.u32 |
| always | - | where u64 = getSrc(s)->asImm()->reg.data.u64 |
| if sType == TYPE_F32 | 23+ | (u32 & 0x001ff000) >> 12 |
| if sType == TYPE_F32 | - | word 1 \|= ((u32 & 0x7fe00000) >> 21) |
| if sType == TYPE_F32 | - | word 1 \|= ((u32 & 0x80000000) >> 4) |
| else if sType == TYPE_F64 | 23+ | (u64 & 0x001ff00000000000ULL) >> 44 |
| else if sType == TYPE_F64 | - | word 1 \|= ((u64 & 0x7fe0000000000000ULL) >> 53) |
| else if sType == TYPE_F64 | - | word 1 \|= ((u64 & 0x8000000000000000ULL) >> 36) |
| otherwise | 23+ | u32 & 0x001ff |
| otherwise | - | word 1 \|= (u32 & 0x7fe00) >> 9 |
| otherwise | 40+ | u32 & 0x80000 |

#### setImmediate32 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where u32 = getSrc(s)->asImm()->reg.data.u32 |
| if mod | - | applyTo(imm) |
| if mod | - | u32 = imm.reg.data.u32 |
| always | 23+ | u32 |
| always | - | word 1 \|= u32 >> 9 |

#### Form_L (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = ctg |
| always | 63:32 | word 1 = opc << 20 |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| for int s = 0; s < sCount && srcExists(s); ++s; src(s).getFile() is FILE_GPR | s ? 42 : 10 | register index of src(s) |
| for int s = 0; s < sCount && srcExists(s); ++s; src(s).getFile() is FILE_IMMEDIATE | - | setImmediate32(i, s, mod) |

#### Form_C (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = ctg |
| always | 63:32 | word 1 = opc << 20 |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| src0.getFile() is FILE_MEMORY_CONST | 62 | 4 << 28 (word 1) |
| src0.getFile() is FILE_MEMORY_CONST | - | setCAddress14(src0) |
| src0.getFile() is FILE_GPR | 63:62 | 12 << 28 (word 1) |
| src0.getFile() is FILE_GPR | 23+ | register index of src0 |

#### Form_21 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where imm = srcExists(1) && src1.getFile() == FILE_IMMEDIATE |
| always | - | where s1 = 23 |
| if srcExists(2) && src2.getFile() == FILE_MEMORY_CONST | - | s1 = 42 |
| if imm | 31:0 | word 0 = 0x00000001 |
| if imm | 63:32 | word 1 = opc1 << 20 |
| otherwise | 31:0 | word 0 = 0x00000002 |
| otherwise | 63:32 | word 1 = (0xc << 28) \| (opc2 << 20) |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| for int s = 0; s < 3 && srcExists(s); ++s; src(s).getFile() is FILE_MEMORY_CONST | - | word 1 &= (s == 2) ? ~(0x4 << 28) : ~(0x8 << 28) |
| for int s = 0; s < 3 && srcExists(s); ++s; src(s).getFile() is FILE_MEMORY_CONST | - | setCAddress14(src(s)) |
| for int s = 0; s < 3 && srcExists(s); ++s; src(s).getFile() is FILE_IMMEDIATE | - | setShortImmediate(i, s) |
| for int s = 0; s < 3 && srcExists(s); ++s; src(s).getFile() is FILE_GPR | s ? ((s == 2) ? 42 : s1) : 10 | register index of src(s) |
| for int s = 0; s < 3 && srcExists(s); ++s; src(s).getFile() is default; if op == OP_SELP | 42+ | register index of src(s) |

#### modNegAbsF32_3b (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if src(s).mod.abs() | - | word 1 &= ~(1 << 27) |

#### NOP

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00003c02 |
| always | 63:32 | word 1 = 0x85800000 |
| if i | - | emitPredicate(i) |
| otherwise | 31:0 | word 0 = 0x001c3c02 |

#### FMAD

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg1 = (src0.mod ^ src1.mod).neg() |
| if isLIMM(src1, TYPE_F32) | 63:52, 1:0 | **emitForm_L: opcode 0x600 (word 1 = opc << 20), category bits 1:0 = 0x0; 0, 2** |
| if isLIMM(src1, TYPE_F32); if flagsDef >= 0 | 55 | 1 << 23 (word 1) |
| if isLIMM(src1, TYPE_F32) | 58 | saturate |
| if isLIMM(src1, TYPE_F32) | 60 | src2 neg modifier |
| if isLIMM(src1, TYPE_F32); if neg1 | 59 | 1 << 27 (word 1) |
| otherwise | 63:52 | **opcode: register/c[] form 0xc0 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0x940 (word 1 = opc << 20, word 0 low bits = 1)** |
| otherwise | 52 | src2 neg modifier |
| otherwise | 53 | saturate |
| otherwise | 55:54 | rounding mode (float form, see emitRoundModeF) |
| otherwise; else if neg1 | 51 | 1 << 19 (word 1) |
| always | 56 | ftz |
| always | 57 | dnz |

#### DMAD

| Condition | Bits | Value |
|---|---|---|
| always | 63:52 | **opcode: register/c[] form 0x1b8 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xb38 (word 1 = opc << 20, word 0 low bits = 1)** |
| always | 52 | src2 neg modifier |
| always | 55:54 | rounding mode (float form, see emitRoundModeF) |
| always | - | where neg1 = (src0.mod ^ src1.mod).neg() |
| else if neg1 | 51 | 1 << 19 (word 1) |

#### MADSP

| Condition | Bits | Value |
|---|---|---|
| always | 63:52 | **opcode: register/c[] form 0x140 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xa40 (word 1 = opc << 20, word 0 low bits = 1)** |
| if subOp == MADSP_SD | 55:54 | set (word 1 \|= 0x00c00000) |
| otherwise | 51+ | subOp & 0x00f |
| otherwise | 52+ | subOp & 0x0f0 |
| otherwise | 43+ | subOp & 0x100 |
| otherwise | 47+ | subOp & 0x200 |
| otherwise | 44+ | subOp & 0xc00 |
| if flagsDef >= 0 | 50 | 1 << 18 (word 1) |

#### FMUL

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg = (src0.mod ^ src1.mod).neg() |
| if isLIMM(src1, TYPE_F32) | 63:52, 1:0 | **emitForm_L: opcode 0x200 (word 1 = opc << 20), category bits 1:0 = 0x2; Modifier(0)** |
| if isLIMM(src1, TYPE_F32) | 56 | ftz |
| if isLIMM(src1, TYPE_F32) | 57 | dnz |
| if isLIMM(src1, TYPE_F32) | 58 | saturate |
| otherwise | 63:52 | **opcode: register/c[] form 0x234 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc34 (word 1 = opc << 20, word 0 low bits = 1)** |
| otherwise | 44+ | (postFactor > 0) ? (7 - postFactor) : (0 - postFactor) |
| otherwise | 43:42 | rounding mode (float form, see emitRoundModeF) |
| otherwise | 47 | ftz |
| otherwise | 48 | dnz |
| otherwise | 53 | saturate |
| otherwise; else if neg | 51 | 1 << 19 (word 1) |

#### DMUL

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg = (src0.mod ^ src1.mod).neg() |
| always | 63:52 | **opcode: register/c[] form 0x240 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc40 (word 1 = opc << 20, word 0 low bits = 1)** |
| always | 43:42 | rounding mode (float form, see emitRoundModeF) |
| else if neg | 51 | 1 << 19 (word 1) |

#### IMUL

| Condition | Bits | Value |
|---|---|---|
| if isLIMM(src1, TYPE_S32) | 63:52, 1:0 | **emitForm_L: opcode 0x280 (word 1 = opc << 20), category bits 1:0 = 0x2; Modifier(0)** |
| if isLIMM(src1, TYPE_S32); if subOp == MUL_HIGH | 56 | 1 << 24 (word 1) |
| if isLIMM(src1, TYPE_S32); if sType == TYPE_S32 | 58:57 | 3 << 25 (word 1) |
| otherwise | 63:52 | **opcode: register/c[] form 0x21c (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc1c (word 1 = opc << 20, word 0 low bits = 1)** |
| otherwise; if subOp == MUL_HIGH | 42 | 1 << 10 (word 1) |
| otherwise; if sType == TYPE_S32 | 44:43 | 3 << 11 (word 1) |

#### FADD

| Condition | Bits | Value |
|---|---|---|
| if isLIMM(src1, TYPE_F32) | - | where mod = src1.mod ^ Modifier(op == OP_SUB ? NV50_IR_MOD_NEG : 0) |
| if isLIMM(src1, TYPE_F32) | 63:52, 1:0 | **emitForm_L: opcode 0x400 (word 1 = opc << 20), category bits 1:0 = 0x0; mod** |
| if isLIMM(src1, TYPE_F32) | 58 | ftz |
| if isLIMM(src1, TYPE_F32) | 59 | src0 neg modifier |
| if isLIMM(src1, TYPE_F32) | 57 | src0 abs modifier |
| otherwise | 63:52 | **opcode: register/c[] form 0x22c (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc2c (word 1 = opc << 20, word 0 low bits = 1)** |
| otherwise | 47 | ftz |
| otherwise | 43:42 | rounding mode (float form, see emitRoundModeF) |
| otherwise | 49 | src0 abs modifier |
| otherwise | 51 | src0 neg modifier |
| otherwise | 53 | saturate |
| otherwise; if code[0] & 0x1 | - | modNegAbsF32_3b(i, 1) |
| otherwise; otherwise | 52 | src1 abs modifier |
| otherwise; otherwise | 48 | src1 neg modifier |

#### DADD

| Condition | Bits | Value |
|---|---|---|
| always | 63:52 | **opcode: register/c[] form 0x238 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc38 (word 1 = opc << 20, word 0 low bits = 1)** |
| always | 43:42 | rounding mode (float form, see emitRoundModeF) |
| always | 49 | src0 abs modifier |
| always | 51 | src0 neg modifier |
| if code[0] & 0x1 | - | modNegAbsF32_3b(i, 1) |
| otherwise | 48 | src1 neg modifier |
| otherwise | 52 | src1 abs modifier |

#### UADD

| Condition | Bits | Value |
|---|---|---|
| always | - | where addOp = (src0.mod.neg() << 1) \| src1.mod.neg() |
| if isLIMM(src1, TYPE_S32) | 63:52, 1:0 | **emitForm_L: opcode 0x400 (word 1 = opc << 20), category bits 1:0 = 0x1; Modifier((addOp & 1) ? NV50_IR_MOD_NEG : 0)** |
| if isLIMM(src1, TYPE_S32); if addOp & 2 | 59 | 1 << 27 (word 1) |
| if isLIMM(src1, TYPE_S32) | 57 | saturate |
| otherwise | 63:52 | **opcode: register/c[] form 0x208 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc08 (word 1 = opc << 20, word 0 low bits = 1)** |
| otherwise | 51+ | addOp |
| otherwise; if flagsDef >= 0 | 50 | 1 << 18 (word 1) |
| otherwise; if flagsSrc >= 0 | 46 | 1 << 14 (word 1) |
| otherwise | 53 | saturate |

#### IMAD

| Condition | Bits | Value |
|---|---|---|
| always | - | where addOp = src2.mod.neg() \| ((src0.mod.neg() ^ src1.mod.neg()) << 1) |
| always | 63:52 | **opcode: register/c[] form 0x100 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xa00 (word 1 = opc << 20, word 0 low bits = 1)** |
| always | 58+ | addOp |
| if sType == TYPE_S32 | - | word 1 \|= (1 << 19) \| (1 << 24) |
| if subOp == MUL_HIGH | 57 | 1 << 25 (word 1) |
| if flagsDef >= 0 | 50 | 1 << 18 (word 1) |
| if flagsSrc >= 0 | 52 | 1 << 20 (word 1) |
| always | 53 | saturate |

#### ISAD

| Condition | Bits | Value |
|---|---|---|
| always | 63:52 | **opcode: register/c[] form 0x1f4 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xb74 (word 1 = opc << 20, word 0 low bits = 1)** |
| if dType == TYPE_S32 | 51 | 1 << 19 (word 1) |

#### SHLADD

| Condition | Bits | Value |
|---|---|---|
| always | - | where addOp = (src0.mod.neg() << 1) \| src2.mod.neg() |
| if src2.getFile() == FILE_IMMEDIATE | 31:0 | word 0 = 0x00000001 |
| if src2.getFile() == FILE_IMMEDIATE | 63:32 | word 1 = 0xc0c << 20 |
| otherwise | 31:0 | word 0 = 0x00000002 |
| otherwise | 63:32 | word 1 = 0x20c << 20 |
| always | 51+ | addOp |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0 |
| if flagsDef >= 0 | 50 | 1 << 18 (word 1) |
| always | 42+ | imm->reg.data.u32 |
| src2.getFile() is FILE_GPR | 63:62 | 12 << 28 (word 1) |
| src2.getFile() is FILE_GPR | 23+ | register index of src2 |
| src2.getFile() is FILE_MEMORY_CONST | 62 | 4 << 28 (word 1) |
| src2.getFile() is FILE_MEMORY_CONST | - | setCAddress14(src2) |
| src2.getFile() is FILE_IMMEDIATE | - | setShortImmediate(i, 2) |

#### NOT

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x0003fc02 |
| always | 63:32 | word 1 = 0x22003800 |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| src0.getFile() is FILE_GPR | 63:62 | 12 << 28 (word 1) |
| src0.getFile() is FILE_GPR | 23+ | register index of src0 |
| src0.getFile() is FILE_MEMORY_CONST | 62 | 4 << 28 (word 1) |
| src0.getFile() is FILE_MEMORY_CONST | - | setCAddress14(src0) |

#### LogicOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if def0.getFile() == FILE_PREDICATE | 31:0 | word 0 = 0x00000002 \| (subOp << 27) |
| if def0.getFile() == FILE_PREDICATE | 63:32 | word 1 = 0x84800000 |
| if def0.getFile() == FILE_PREDICATE | - | emitPredicate(i) |
| if def0.getFile() == FILE_PREDICATE | 5+ | register index of def0 |
| if def0.getFile() == FILE_PREDICATE | 14+ | register index of src0 |
| if def0.getFile() == FILE_PREDICATE; if src0.mod == Modifier(NV50_IR_MOD_NOT) | 17 | 1 << 17 (word 0) |
| if def0.getFile() == FILE_PREDICATE | 32+ | register index of src1 |
| if def0.getFile() == FILE_PREDICATE; if src1.mod == Modifier(NV50_IR_MOD_NOT) | 35 | 1 << 3 (word 1) |
| if def0.getFile() == FILE_PREDICATE; if defExists(1) | 2+ | register index of def1 |
| if def0.getFile() == FILE_PREDICATE; otherwise | 4:2 | 7 << 2 (word 0) |
| if def0.getFile() == FILE_PREDICATE; if predSrc != 2 && srcExists(2) | 48+ | subOp |
| if def0.getFile() == FILE_PREDICATE; if predSrc != 2 && srcExists(2) | 42+ | register index of src2 |
| if def0.getFile() == FILE_PREDICATE; if predSrc != 2 && srcExists(2); if src2.mod == Modifier(NV50_IR_MOD_NOT) | 45 | 1 << 13 (word 1) |
| if def0.getFile() == FILE_PREDICATE; otherwise | 44:42 | 7 << 10 (word 1) |
| else if isLIMM(src1, TYPE_S32) | 63:52, 1:0 | **emitForm_L: opcode 0x200 (word 1 = opc << 20), category bits 1:0 = 0x0; src1.mod** |
| else if isLIMM(src1, TYPE_S32) | 56+ | subOp |
| else if isLIMM(src1, TYPE_S32) | 58 | src0 not modifier |
| otherwise | 63:52 | **opcode: register/c[] form 0x220 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc20 (word 1 = opc << 20, word 0 low bits = 1)** |
| otherwise | 44+ | subOp |
| otherwise | 42 | src0 not modifier |
| otherwise | 43 | src1 not modifier |

#### POPC

| Condition | Bits | Value |
|---|---|---|
| always | 63:52 | **opcode: register/c[] form 0x204 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc04 (word 1 = opc << 20, word 0 low bits = 1)** |
| always | 42 | src0 not modifier |
| if !(code[0] & 0x1) | 43 | src1 not modifier |

#### INSBF

| Condition | Bits | Value |
|---|---|---|
| always | 63:52 | **opcode: register/c[] form 0x1f8 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xb78 (word 1 = opc << 20, word 0 low bits = 1)** |

#### EXTBF

| Condition | Bits | Value |
|---|---|---|
| always | 63:52 | **opcode: register/c[] form 0x600 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc00 (word 1 = opc << 20, word 0 low bits = 1)** |
| if dType == TYPE_S32 | 51 | set (word 1 \|= 0x00080000) |
| if subOp == EXTBF_REV | 43 | set (word 1 \|= 0x00000800) |

#### BFIND

| Condition | Bits | Value |
|---|---|---|
| always | 63:52, 1:0 | **emitForm_C: opcode 0x218 (word 1 = opc << 20), category bits 1:0 = 0x2** |
| if dType == TYPE_S32 | 51 | set (word 1 \|= 0x00080000) |
| if src0.mod == Modifier(NV50_IR_MOD_NOT) | 43 | set (word 1 \|= 0x00000800) |
| if subOp == BFIND_SAMT | 44 | set (word 1 \|= 0x00001000) |

#### PERMT

| Condition | Bits | Value |
|---|---|---|
| always | 63:52 | **opcode: register/c[] form 0x1e0 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xb60 (word 1 = opc << 20, word 0 low bits = 1)** |
| always | 51+ | subOp |

#### Shift (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if op == OP_SHR | 63:52 | **opcode: register/c[] form 0x214 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc14 (word 1 = opc << 20, word 0 low bits = 1)** |
| if op == OP_SHR; if isSignedType(dType) | 51 | 1 << 19 (word 1) |
| otherwise | 63:52 | **opcode: register/c[] form 0x224 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc24 (word 1 = opc << 20, word 0 low bits = 1)** |
| if subOp == SHIFT_WRAP | 42 | 1 << 10 (word 1) |

#### Shift64 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if op == OP_SHR | 63:52 | **opcode: register/c[] form 0x27c (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xc7c (word 1 = opc << 20, word 0 low bits = 1)** |
| if op == OP_SHR; if isSignedType(sType) | 40 | set (word 1 \|= 0x00000100) |
| if op == OP_SHR; if subOp & SHIFT_HIGH | 51 | 1 << 19 (word 1) |
| otherwise | 63:52 | **opcode: register/c[] form 0xdfc (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xf7c (word 1 = opc << 20, word 0 low bits = 1)** |
| always | 41 | set (word 1 \|= 0x00000200) |
| if subOp & SHIFT_WRAP | 53 | 1 << 21 (word 1) |

#### PreOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 63:52, 1:0 | **emitForm_C: opcode 0x248 (word 1 = opc << 20), category bits 1:0 = 0x2** |
| if op == OP_PREEX2 | 42 | 1 << 10 (word 1) |
| always | 48 | src0 neg modifier |
| always | 52 | src0 abs modifier |

#### SFnOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 \| (subOp << 23) |
| always | 63:32 | word 1 = 0x84000000 |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0 |
| always | 51 | src0 neg modifier |
| always | 49 | src0 abs modifier |
| always | 53 | saturate |

#### MINMAX

| Condition | Bits | Value |
|---|---|---|
| dType is TYPE_U32 or TYPE_S32 | - | op2 = 0x210 |
| dType is TYPE_U32 or TYPE_S32 | - | op1 = 0xc10 |
| dType is TYPE_F32 | - | op2 = 0x230 |
| dType is TYPE_F32 | - | op1 = 0xc30 |
| dType is TYPE_F64 | - | op2 = 0x228 |
| dType is TYPE_F64 | - | op1 = 0xc28 |
| dType is default | - | op2 = 0 |
| dType is default | - | op1 = 0 |
| always | 63:52 | **opcode: register/c[] form op2 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form op1 (word 1 = opc << 20, word 0 low bits = 1)** |
| if dType == TYPE_S32 | 51 | 1 << 19 (word 1) |
| always | - | word 1 \|= (op == OP_MIN) ? 0x1c00 : 0x3c00 |
| always | 46+ | subOp |
| if flagsDef >= 0 | 50+ | subOp |
| always | 47 | ftz |
| always | 49 | src0 abs modifier |
| always | 51 | src0 neg modifier |
| if code[0] & 0x1 | - | modNegAbsF32_3b(i, 1) |
| otherwise | 52 | src1 abs modifier |
| otherwise | 48 | src1 neg modifier |

#### CVT

| Condition | Bits | Value |
|---|---|---|
| always | - | where f2f = isFloatType(dType) && isFloatType(sType) |
| always | - | where f2i = !isFloatType(dType) && isFloatType(sType) |
| always | - | where i2f = isFloatType(dType) && !isFloatType(sType) |
| always | - | where sat = saturate |
| always | - | where abs = src0.mod.abs() |
| always | - | where neg = src0.mod.neg() |
| always | - | where rnd = rnd |
| op is OP_CEIL | - | rnd = f2f ? ROUND_PI : ROUND_P |
| op is OP_FLOOR | - | rnd = f2f ? ROUND_MI : ROUND_M |
| op is OP_TRUNC | - | rnd = f2f ? ROUND_ZI : ROUND_Z |
| op is OP_SAT | - | sat = true |
| op is OP_NEG | - | neg = !neg |
| op is OP_ABS | - | abs = true |
| op is OP_ABS | - | neg = false |
| if op == OP_NEG && dType == TYPE_U32 | - | dType = TYPE_S32 |
| otherwise | - | dType = dType |
| if f2f | - | op = 0x254 |
| else if f2i | - | op = 0x258 |
| else if i2f | - | op = 0x25c |
| otherwise | - | op = 0x260 |
| always | 63:52, 1:0 | **emitForm_C: opcode op (word 1 = opc << 20), category bits 1:0 = 0x2** |
| always | 47 | ftz |
| if neg | 48 | 1 << 16 (word 1) |
| if abs | 52 | 1 << 20 (word 1) |
| if sat | 53 | 1 << 21 (word 1) |
| always | - | emitRoundMode(rnd, 32 + 10, f2f ? (32 + 13) : -1) |
| always | 10+ | typeSizeofLog2(dType) |
| always | 12+ | typeSizeofLog2(sType) |
| always | 44+ | subOp |
| if isSignedIntType(dType) | 14 | set (word 0 \|= 0x00004000) |
| if isSignedIntType(sType) | 15 | set (word 0 \|= 0x00008000) |

#### SET

| Condition | Bits | Value |
|---|---|---|
| if def0.getFile() == FILE_PREDICATE; sType is TYPE_F32 | - | op2 = 0x1d8 |
| if def0.getFile() == FILE_PREDICATE; sType is TYPE_F32 | - | op1 = 0xb58 |
| if def0.getFile() == FILE_PREDICATE; sType is TYPE_F64 | - | op2 = 0x1c0 |
| if def0.getFile() == FILE_PREDICATE; sType is TYPE_F64 | - | op1 = 0xb40 |
| if def0.getFile() == FILE_PREDICATE; sType is default | - | op2 = 0x1b0 |
| if def0.getFile() == FILE_PREDICATE; sType is default | - | op1 = 0xb30 |
| if def0.getFile() == FILE_PREDICATE | 63:52 | **opcode: register/c[] form op2 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form op1 (word 1 = opc << 20, word 0 low bits = 1)** |
| if def0.getFile() == FILE_PREDICATE | 46 | src0 neg modifier |
| if def0.getFile() == FILE_PREDICATE | 9 | src0 abs modifier |
| if def0.getFile() == FILE_PREDICATE; if !(code[0] & 0x1) | 8 | src1 neg modifier |
| if def0.getFile() == FILE_PREDICATE; if !(code[0] & 0x1) | 47 | src1 abs modifier |
| if def0.getFile() == FILE_PREDICATE; otherwise | - | modNegAbsF32_3b(i, 1) |
| if def0.getFile() == FILE_PREDICATE | 50 | ftz |
| if def0.getFile() == FILE_PREDICATE | 31:0 | word 0 = (code[0] & ~0xfc) \| ((code[0] << 3) & 0xe0) |
| if def0.getFile() == FILE_PREDICATE; if defExists(1) | 2+ | register index of def1 |
| if def0.getFile() == FILE_PREDICATE; otherwise | 4:2 | set (word 0 \|= 0x0000001c) |
| otherwise; sType is TYPE_F32 | - | op2 = 0x000 |
| otherwise; sType is TYPE_F32 | - | op1 = 0x800 |
| otherwise; sType is TYPE_F64 | - | op2 = 0x080 |
| otherwise; sType is TYPE_F64 | - | op1 = 0x900 |
| otherwise; sType is default | - | op2 = 0x1a8 |
| otherwise; sType is default | - | op1 = 0xb28 |
| otherwise | 63:52 | **opcode: register/c[] form op2 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form op1 (word 1 = opc << 20, word 0 low bits = 1)** |
| otherwise | 46 | src0 neg modifier |
| otherwise | 57 | src0 abs modifier |
| otherwise; if !(code[0] & 0x1) | 56 | src1 neg modifier |
| otherwise; if !(code[0] & 0x1) | 47 | src1 abs modifier |
| otherwise; otherwise | - | modNegAbsF32_3b(i, 1) |
| otherwise | 58 | ftz |
| otherwise; if dType == TYPE_F32; if isFloatType(sType) | 55 | 1 << 23 (word 1) |
| otherwise; if dType == TYPE_F32; otherwise | 47 | 1 << 15 (word 1) |
| if sType == TYPE_S32 | 51 | 1 << 19 (word 1) |
| if op != OP_SET; op is OP_SET_AND |  | 0 << 16 (word 1) |
| if op != OP_SET; op is OP_SET_OR | 48 | 1 << 16 (word 1) |
| if op != OP_SET; op is OP_SET_XOR | 49 | 2 << 16 (word 1) |
| if op != OP_SET | 42+ | register index of src2 |
| otherwise | 44:42 | 7 << 10 (word 1) |
| if flagsSrc >= 0 | 46 | 1 << 14 (word 1) |
| always | - | emitCondCode(setCond, isFloatType(sType) ? 0x33 : 0x34, isFloatType(sType) ? 0xf : 0x7) |

#### SLCT

| Condition | Bits | Value |
|---|---|---|
| always | - | where cc = setCond |
| if src2.mod.neg() | - | cc = reverseCondCode(cc) |
| if dType == TYPE_F32 | 63:52 | **opcode: register/c[] form 0x1d0 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xb50 (word 1 = opc << 20, word 0 low bits = 1)** |
| if dType == TYPE_F32 | 50 | ftz |
| if dType == TYPE_F32 | - | emitCondCode(cc, 0x33, 0xf) |
| otherwise | 63:52 | **opcode: register/c[] form 0x1a0 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xb20 (word 1 = opc << 20, word 0 low bits = 1)** |
| otherwise | - | emitCondCode(cc, 0x34, 0x7) |
| otherwise; if dType == TYPE_S32 | 51 | 1 << 19 (word 1) |

#### SELP

| Condition | Bits | Value |
|---|---|---|
| always | 63:52 | **opcode: register/c[] form 0x250 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0x50 (word 1 = opc << 20, word 0 low bits = 1)** |
| if src2.mod & Modifier(NV50_IR_MOD_NOT) | 45 | 1 << 13 (word 1) |
| if subOp >= 1 | - | addInterp(subOp - 1, 0, gk110_selpFlip) |

#### TEXBAR

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x0000003e \| (subOp << 23) |
| always | 63:32 | word 1 = 0x77000000 |
| always | - | emitPredicate(i) |

#### TEXCSAA

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 |
| always | 63:32 | word 1 = 0x76c00000 |
| always | 41+ | tex.r |
| if tex.liveOnly | 31 | set (word 0 \|= 0x80000000) |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0 |

#### TEX

| Condition | Bits | Value |
|---|---|---|
| always | - | where ind = tex.rIndirectSrc >= 0 |
| if ind | 31:0 | word 0 = 0x00000002 |
| if ind; op is OP_TXD | 63:32 | word 1 = 0x7e000000 |
| if ind; op is OP_TXLQ | 63:32 | word 1 = 0x7e800000 |
| if ind; op is OP_TXF | 63:32 | word 1 = 0x78000000 |
| if ind; op is OP_TXG | 63:32 | word 1 = 0x7dc00000 |
| if ind; op is default | 63:32 | word 1 = 0x7d800000 |
| otherwise; op is OP_TXD | 31:0 | word 0 = 0x00000002 |
| otherwise; op is OP_TXD | 63:32 | word 1 = 0x76000000 |
| otherwise; op is OP_TXD | 41+ | tex.r |
| otherwise; op is OP_TXLQ | 31:0 | word 0 = 0x00000002 |
| otherwise; op is OP_TXLQ | 63:32 | word 1 = 0x76800000 |
| otherwise; op is OP_TXLQ | 41+ | tex.r |
| otherwise; op is OP_TXF | 31:0 | word 0 = 0x00000002 |
| otherwise; op is OP_TXF | 63:32 | word 1 = 0x70000000 |
| otherwise; op is OP_TXF | 45+ | tex.r |
| otherwise; op is OP_TXG | 31:0 | word 0 = 0x00000001 |
| otherwise; op is OP_TXG | 63:32 | word 1 = 0x70000000 |
| otherwise; op is OP_TXG | 47+ | tex.r |
| otherwise; op is default | 31:0 | word 0 = 0x00000001 |
| otherwise; op is default | 63:32 | word 1 = 0x60000000 |
| otherwise; op is default | 47+ | tex.r |
| always | - | word 1 \|= isNextIndependentTex(i) ? 0x1 : 0x2 |
| if tex.liveOnly | 31 | set (word 0 \|= 0x80000000) |
| op is OP_TXB | 45 | set (word 1 \|= 0x00002000) |
| op is OP_TXL | 45:44 | set (word 1 \|= 0x00003000) |
| if op == OP_TXF; if !tex.levelZero | 44 | set (word 1 \|= 0x00001000) |
| else if tex.levelZero | 44 | set (word 1 \|= 0x00001000) |
| if op != OP_TXD && tex.derivAll | 41 | set (word 1 \|= 0x00000200) |
| always | - | emitPredicate(i) |
| always | 34+ | tex.mask |
| always | - | where src1 = (predSrc == 1) ? 2 : 1 |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0 |
| always | 23+ | register index of i |
| if op == OP_TXG | 45+ | tex.gatherComp |
| always | 39+ | tex.target.isCube() ? 3 : (tex.target.getDim() - 1) |
| if tex.target.isArray() | 38 | set (word 1 \|= 0x00000040) |
| if tex.target.isShadow() | 42 | set (word 1 \|= 0x00000400) |
| if tex.target == TEX_TARGET_2D_MS \|\| tex.target == TEX_TARGET_2D_MS_ARRAY | 43 | set (word 1 \|= 0x00000800) |
| if tex.useOffsets == 1; op is OP_TXF | 41 | set (word 1 \|= 0x00000200) |
| if tex.useOffsets == 1; op is OP_TXD | 54 | set (word 1 \|= 0x00400000) |
| if tex.useOffsets == 1; op is default | 43 | set (word 1 \|= 0x00000800) |
| if tex.useOffsets == 4 | 44 | set (word 1 \|= 0x00001000) |

#### TXQ

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 |
| always | 63:32 | word 1 = 0x75400001 |
| tex.query is TXQ_DIMS | 25 | 1 << 25 (word 0) |
| tex.query is TXQ_TYPE | 26 | 2 << 25 (word 0) |
| tex.query is TXQ_SAMPLE_POSITION | 25, 27 | 5 << 25 (word 0) |
| tex.query is TXQ_FILTER | 29 | 16 << 25 (word 0) |
| tex.query is TXQ_LOD | 26, 29 | 18 << 25 (word 0) |
| tex.query is TXQ_BORDER_COLOUR | 27:26, 29 | 22 << 25 (word 0) |
| always | 34+ | tex.mask |
| always | 41+ | tex.r |
| if tex.rIndirectSrc >= 0 | 59 | set (word 1 \|= 0x08000000) |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0 |
| always | - | emitPredicate(i) |

#### QUADOP

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 \| ((qOp & 1) << 31) |
| always | 63:32 | word 1 = 0x7fc00200 \| (qOp >> 1) \| (laneMask << 12) |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0 |
| always | 23+ | register index of (srcExists(1) && predSrc != 1) ? src1 : src0 |
| always | - | emitPredicate(i) |

#### PIXLD

| Condition | Bits | Value |
|---|---|---|
| always | 63:52, 1:0 | **emitForm_L: opcode 0x7f4 (word 1 = opc << 20), category bits 1:0 = 0x2; Modifier(0)** |
| always | 34+ | subOp |
| always | 50:48 | set (word 1 \|= 0x00070000) |

#### BAR

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 |
| always | 63:32 | word 1 = 0x85400000 |
| subOp is BAR_ARRIVE | 35 | set (word 1 \|= 0x00000008) |
| subOp is BAR_RED_AND | 36, 38 | set (word 1 \|= 0x00000050) |
| subOp is BAR_RED_OR | 36, 39 | set (word 1 \|= 0x00000090) |
| subOp is BAR_RED_POPC | 36 | set (word 1 \|= 0x00000010) |
| always | - | emitPredicate(i) |
| if src0.getFile() == FILE_GPR | 10+ | register index of src0 |
| otherwise | 10+ | imm->reg.data.u32 |
| otherwise | 47 | set (word 1 \|= 0x00008000) |
| if src1.getFile() == FILE_GPR | 23+ | register index of src1 |
| otherwise | 23+ | imm->reg.data.u32 |
| otherwise | - | word 1 \|= imm->reg.data.u32 >> 9 |
| otherwise | 46 | set (word 1 \|= 0x00004000) |
| if srcExists(2) && (predSrc != 2) | 32 + 10 | register index of src2 |
| if srcExists(2) && (predSrc != 2); if src2.mod == Modifier(NV50_IR_MOD_NOT) | 45 | 1 << 13 (word 1) |
| otherwise | 44:42 | 7 << 10 (word 1) |

#### MEMBAR

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 \| MEMBAR_SCOPE(subOp) << 8 |
| always | 63:32 | word 1 = 0x7cc00000 |
| always | - | emitPredicate(i) |

#### Flow (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000000 |
| op is OP_BRA | 63:32 | word 1 = f->absolute ? 0x10800000 : 0x12000000 |
| op is OP_BRA; if srcExists(0) && src0.getFile() == FILE_MEMORY_CONST | 7 | set (word 0 \|= 0x00000080) |
| op is OP_BRA | - | mask = 3 |
| op is OP_CALL | 63:32 | word 1 = f->absolute ? 0x11000000 : 0x13000000 |
| op is OP_CALL; if srcExists(0) && src0.getFile() == FILE_MEMORY_CONST | 7 | set (word 0 \|= 0x00000080) |
| op is OP_CALL | - | mask = 2 |
| op is OP_EXIT | 63:32 | word 1 = 0x18000000 |
| op is OP_EXIT | - | mask = 1 |
| op is OP_RET | 63:32 | word 1 = 0x19000000 |
| op is OP_RET | - | mask = 1 |
| op is OP_DISCARD | 63:32 | word 1 = 0x19800000 |
| op is OP_DISCARD | - | mask = 1 |
| op is OP_BREAK | 63:32 | word 1 = 0x1a000000 |
| op is OP_BREAK | - | mask = 1 |
| op is OP_CONT | 63:32 | word 1 = 0x1a800000 |
| op is OP_CONT | - | mask = 1 |
| op is OP_JOINAT | 63:32 | word 1 = 0x14800000 |
| op is OP_JOINAT | - | mask = 2 |
| op is OP_PREBREAK | 63:32 | word 1 = 0x15000000 |
| op is OP_PREBREAK | - | mask = 2 |
| op is OP_PRECONT | 63:32 | word 1 = 0x15800000 |
| op is OP_PRECONT | - | mask = 2 |
| op is OP_PRERET | 63:32 | word 1 = 0x13800000 |
| op is OP_PRERET | - | mask = 2 |
| op is OP_QUADON | 63:32 | word 1 = 0x1b800000 |
| op is OP_QUADON | - | mask = 0 |
| op is OP_QUADPOP | 63:32 | word 1 = 0x1c000000 |
| op is OP_QUADPOP | - | mask = 0 |
| op is OP_BRKPT | 63:32 | word 1 = 0x00000000 |
| op is OP_BRKPT | - | mask = 0 |
| if mask & 1 | - | emitPredicate(i) |
| if mask & 1; if flagsSrc < 0 | 5:2 | set (word 0 \|= 0x0000003c) |
| if f->allWarp | 9 | 1 << 9 (word 0) |
| if f->limit | 8 | 1 << 8 (word 0) |
| if f->op == OP_CALL; if f->builtin | - | where pcAbs = targNVC0->getBuiltinOffset(f->target.builtin) |
| if f->op == OP_CALL; if f->builtin | - | addReloc(RelocEntry::TYPE_BUILTIN, 0, pcAbs, 0xff800000, 23) |
| if f->op == OP_CALL; if f->builtin | - | addReloc(RelocEntry::TYPE_BUILTIN, 1, pcAbs, 0x007fffff, -9) |
| if f->op == OP_CALL; otherwise | - | where pcRel = f->target.fn->binPos - (codeSize + 8) |
| if f->op == OP_CALL; otherwise | 23+ | pcRel & 0x1ff |
| if f->op == OP_CALL; otherwise | - | word 1 \|= (pcRel >> 9) & 0x7fff |
| else if mask & 2 | - | where pcRel = f->target.bb->binPos - (codeSize + 8) |
| else if mask & 2; if writeIssueDelays && !(f->target.bb->binPos & 0x3f) | - | pcRel += 8 |
| else if mask & 2 | 23+ | pcRel & 0x1ff |
| else if mask & 2 | - | word 1 \|= (pcRel >> 9) & 0x7fff |

#### SHFL

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 |
| always | 63:32 | word 1 = 0x78800000 \| (subOp << 1) |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0 |
| src1.getFile() is FILE_GPR | 23+ | register index of src1 |
| src1.getFile() is FILE_IMMEDIATE | - | imm = src1->asImm() |
| src1.getFile() is FILE_IMMEDIATE | 23+ | imm->reg.data.u32 |
| src1.getFile() is FILE_IMMEDIATE | 31 | 1 << 31 (word 0) |
| src2.getFile() is FILE_GPR | 42+ | register index of src2 |
| src2.getFile() is FILE_IMMEDIATE | - | imm = src2->asImm() |
| src2.getFile() is FILE_IMMEDIATE | 37+ | imm->reg.data.u32 |
| src2.getFile() is FILE_IMMEDIATE | 32 | set (word 1 \|= 0x00000001) |
| if !defExists(1) | 53:51 | 7 << 19 (word 1) |
| otherwise | 51+ | register index of def1 |

#### VOTE

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 |
| always | 63:32 | word 1 = 0x86c00000 \| (subOp << 19) |
| always | - | emitPredicate(i) |
| always | - | where rp = 0 |
| for int d = 0; defExists(d); d++; if def(d).getFile() == FILE_PREDICATE | - | rp \|= 2 |
| for int d = 0; defExists(d); d++; if def(d).getFile() == FILE_PREDICATE | 48+ | register index of def(d) |
| for int d = 0; defExists(d); d++; else if def(d).getFile() == FILE_GPR | - | rp \|= 1 |
| for int d = 0; defExists(d); d++; else if def(d).getFile() == FILE_GPR | 2+ | register index of def(d) |
| if !(rp & 1) | 9:2 | 255 << 2 (word 0) |
| if !(rp & 2) | 50:48 | 7 << 16 (word 1) |
| src0.getFile() is FILE_PREDICATE; if src0.mod == Modifier(NV50_IR_MOD_NOT) | 13 | 1 << 13 (word 0) |
| src0.getFile() is FILE_PREDICATE | 42+ | register index of src0 |
| src0.getFile() is FILE_IMMEDIATE | - | imm = src0->asImm() |
| src0.getFile() is FILE_IMMEDIATE | - | u32 = imm->reg.data.u32 |
| src0.getFile() is FILE_IMMEDIATE | 42+ | u32 == 1 ? 0x7 : 0xf |

#### SUGType (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where n = 0 |
| ty is TYPE_S32 | - | n = 1 |
| ty is TYPE_U8 | - | n = 2 |
| ty is TYPE_S8 | - | n = 3 |

#### SUCachingMode (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where n = 0 |
| c is CACHE_CA | - | n = 0 |
| c is CACHE_CG | - | n = 1 |
| c is CACHE_CS | - | n = 2 |
| c is CACHE_CV | - | n = 3 |
| always | 31+ | n & 1 |
| always | - | word 1 \|= (n & 2) >> 1 |

#### setSUConst16 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where offset = getSrc(s)->reg.data.offset |
| always | 21+ | offset |
| always | - | word 1 \|= offset >> 11 |
| always | 37+ | getSrc(s)->reg.fileIndex |

#### SULDGB

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 |
| always | 63:32 | word 1 = 0x30000000 \| (subOp << 14) |
| if src1.getFile() == FILE_MEMORY_CONST | - | emitLoadStoreType(dType, 0x38) |
| if src1.getFile() == FILE_MEMORY_CONST | - | emitCachingMode(cache, 0x36) |
| if src1.getFile() == FILE_MEMORY_CONST | - | setSUConst16(i, 1) |
| otherwise | 56:55, 59, 62 | set (word 1 \|= 0x49800000) |
| otherwise | - | emitLoadStoreType(dType, 0x21) |
| otherwise | - | emitSUCachingMode(cache) |
| otherwise | 23+ | register index of src1 |
| always | - | emitSUGType(sType, 0x34) |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0 |
| if !srcExists(2) \|\| (predSrc == 2) | 44:42 | 7 << 10 (word 1) |
| otherwise; if src2.mod == Modifier(NV50_IR_MOD_NOT) | 45 | 1 << 13 (word 1) |
| otherwise | 32 + 10 | register index of src2 |

#### SUSTGx (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 |
| always | 63:32 | word 1 = 0x38000000 |
| if src1.getFile() == FILE_MEMORY_CONST | 2+ | subOp |
| if src1.getFile() == FILE_MEMORY_CONST; if op == OP_SUSTP | 4+ | tex.mask |
| if src1.getFile() == FILE_MEMORY_CONST | - | emitSUGType(sType, 0x8) |
| if src1.getFile() == FILE_MEMORY_CONST | - | emitCachingMode(cache, 0x36) |
| if src1.getFile() == FILE_MEMORY_CONST | - | setSUConst16(i, 1) |
| otherwise | 23+ | subOp |
| otherwise | 56:54, 62 | set (word 1 \|= 0x41c00000) |
| otherwise; if op == OP_SUSTP | 25+ | tex.mask |
| otherwise | - | emitSUGType(sType, 0x1d) |
| otherwise | - | emitSUCachingMode(cache) |
| otherwise | 2+ | register index of src1 |
| always | - | emitPredicate(i) |
| always | 10+ | register index of src0 |
| always | 42+ | register index of src3 |
| if !srcExists(2) \|\| (predSrc == 2) | 52:50 | 7 << 18 (word 1) |
| otherwise; if src2.mod == Modifier(NV50_IR_MOD_NOT) | 53 | 1 << 21 (word 1) |
| otherwise | 32 + 18 | register index of src2 |

#### SUCLAMPMode (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| subOp & ~SUCLAMP_2D is SUCLAMP_SD(0, 1) | - | m = 0 |
| subOp & ~SUCLAMP_2D is SUCLAMP_SD(1, 1) | - | m = 1 |
| subOp & ~SUCLAMP_2D is SUCLAMP_SD(2, 1) | - | m = 2 |
| subOp & ~SUCLAMP_2D is SUCLAMP_SD(3, 1) | - | m = 3 |
| subOp & ~SUCLAMP_2D is SUCLAMP_SD(4, 1) | - | m = 4 |
| subOp & ~SUCLAMP_2D is SUCLAMP_PL(0, 1) | - | m = 5 |
| subOp & ~SUCLAMP_2D is SUCLAMP_PL(1, 1) | - | m = 6 |
| subOp & ~SUCLAMP_2D is SUCLAMP_PL(2, 1) | - | m = 7 |
| subOp & ~SUCLAMP_2D is SUCLAMP_PL(3, 1) | - | m = 8 |
| subOp & ~SUCLAMP_2D is SUCLAMP_PL(4, 1) | - | m = 9 |
| subOp & ~SUCLAMP_2D is SUCLAMP_BL(0, 1) | - | m = 10 |
| subOp & ~SUCLAMP_2D is SUCLAMP_BL(1, 1) | - | m = 11 |
| subOp & ~SUCLAMP_2D is SUCLAMP_BL(2, 1) | - | m = 12 |
| subOp & ~SUCLAMP_2D is SUCLAMP_BL(3, 1) | - | m = 13 |
| subOp & ~SUCLAMP_2D is SUCLAMP_BL(4, 1) | - | m = 14 |
| always | 52+ | m |
| if subOp & SUCLAMP_2D | 56 | 1 << 24 (word 1) |

#### SUCalc (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if srcExists(2) | - | imm = src2->asImm() |
| if srcExists(2); if imm | - | setSrc(2, NULL) |
| op is OP_SUCLAMP | - | opc1 = 0xb00 |
| op is OP_SUCLAMP | - | opc2 = 0x580 |
| op is OP_SUBFM | - | opc1 = 0xb68 |
| op is OP_SUBFM | - | opc2 = 0x1e8 |
| op is OP_SUEAU | - | opc1 = 0xb6c |
| op is OP_SUEAU | - | opc2 = 0x1ec |
| always | 63:52 | **opcode: register/c[] form opc2 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form opc1 (word 1 = opc << 20, word 0 low bits = 1)** |
| if op == OP_SUCLAMP; if dType == TYPE_S32 | 51 | 1 << 19 (word 1) |
| if op == OP_SUCLAMP | - | emitSUCLAMPMode(subOp) |
| if op == OP_SUBFM && subOp == SUBFM_3D | 50 | 1 << 18 (word 1) |
| if op != OP_SUEAU | - | where pos = op == OP_SUBFM ? 19 : 16 |
| if op != OP_SUEAU; if def0.getFile() == FILE_PREDICATE | 9:2 | 255 << 2 (word 0) |
| if op != OP_SUEAU; if def0.getFile() == FILE_PREDICATE | - | word 1 \|= def1.id << pos |
| if op != OP_SUEAU; else if defExists(1) | - | word 1 \|= def1.id << pos |
| if op != OP_SUEAU; otherwise | - | word 1 \|= 7 << pos |
| if imm | - | setSrc(2, imm) |
| if imm | 42+ | imm->reg.data.u32 & 0x3f |

#### VectorSubOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| Vn(subOp) is 0 | 39+ | subOp & 0x000f |
| Vn(subOp) is 0 | - | word 1 \|= (subOp & 0x00e0) >> 6 |
| Vn(subOp) is 0 | 45+ | subOp & 0x0100 |
| Vn(subOp) is 0 | 44+ | subOp & 0x3c00 |

#### VSHL

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000002 |
| always | 63:32 | word 1 = 0xb8000000 |
| if isSignedType(dType) | 57 | 1 << 25 (word 1) |
| if isSignedType(sType) | 51 | 1 << 19 (word 1) |
| always | - | emitVectorSubOp(i) |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0 |
| if src1->reg.file == FILE_IMMEDIATE | 23+ | imm->reg.data.u32 & 0x01ff |
| if src1->reg.file == FILE_IMMEDIATE | - | word 1 \|= (imm->reg.data.u32 & 0xfe00) >> 9 |
| otherwise | 53 | 1 << 21 (word 1) |
| otherwise | 23+ | register index of src1 |
| always | 42+ | register index of src2 |
| if saturate | 22 | 1 << 22 (word 0) |
| if flagsDef >= 0 | 50 | 1 << 18 (word 1) |

#### AFETCH

| Condition | Bits | Value |
|---|---|---|
| always | - | where offset = src0.get()->reg.data.offset & 0x7ff |
| always | 31:0 | word 0 = 0x00000002 \| (offset << 23) |
| always | 63:32 | word 1 = 0x7d000000 \| (offset >> 9) |
| if src0->reg.file == FILE_SHADER_OUTPUT | 35 | set (word 1 \|= 0x00000008) |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0.getIndirect(0) |

#### PFETCH

| Condition | Bits | Value |
|---|---|---|
| always | - | where prim = src0.get()->reg.data.u32 |
| always | 31:0 | word 0 = 0x00000002 \| ((prim & 0xff) << 23) |
| always | 63:32 | word 1 = 0x7f800000 |
| always | - | emitPredicate(i) |
| always | - | where src1 = (predSrc == 1) ? 2 : 1 |
| always | 2+ | register index of def0 |
| always | 10+ | register index of i |

#### VFETCH

| Condition | Bits | Value |
|---|---|---|
| always | - | where size = typeSizeof(dType) |
| always | - | where offset = src0.get()->reg.data.offset |
| always | 31:0 | word 0 = 0x00000002 \| (offset << 23) |
| always | 63:32 | word 1 = 0x7ec00000 \| (offset >> 9) |
| always | 50+ | size / 4 - 1 |
| if perPatch | 34 | set (word 1 \|= 0x00000004) |
| if src0->reg.file == FILE_SHADER_OUTPUT | 35 | set (word 1 \|= 0x00000008) |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| always | 10+ | register index of src0.getIndirect(0) |
| always | 32 + 10 | register index of src0.getIndirect(1) |

#### EXPORT

| Condition | Bits | Value |
|---|---|---|
| always | - | where size = typeSizeof(dType) |
| always | - | where offset = src0.get()->reg.data.offset |
| always | 31:0 | word 0 = 0x00000002 \| (offset << 23) |
| always | 63:32 | word 1 = 0x7f000000 \| (offset >> 9) |
| always | 50+ | size / 4 - 1 |
| if perPatch | 34 | set (word 1 \|= 0x00000004) |
| always | - | emitPredicate(i) |
| always | 10+ | register index of src0.getIndirect(0) |
| always | 32 + 10 | register index of src0.getIndirect(1) |
| always | 2+ | register index of src1 |

#### OUT

| Condition | Bits | Value |
|---|---|---|
| always | 63:52 | **opcode: register/c[] form 0x1f0 (word 1 = 0xc << 28 \| opc << 20 with form bits), immediate form 0xb70 (word 1 = opc << 20, word 0 low bits = 1)** |
| if op == OP_EMIT | 42 | 1 << 10 (word 1) |
| if op == OP_RESTART \|\| subOp == EMIT_RESTART | 43 | 1 << 11 (word 1) |

#### InterpMode (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 53+ | ipa & 0x3 |
| always | - | word 1 \|= (ipa & 0xc) << (19 - 2) |

#### INTERP

| Condition | Bits | Value |
|---|---|---|
| always | - | where base = src0->reg.data.offset |
| always | 31:0 | word 0 = 0x00000002 \| (base << 31) |
| always | 63:32 | word 1 = 0x74800000 \| (base >> 1) |
| if saturate | 50 | 1 << 18 (word 1) |
| if op == OP_PINTERP | 23+ | register index of src1 |
| if op == OP_PINTERP | - | addInterp(ipa, SDATA(src1).id, gk110_interpApply) |
| otherwise | 30:23 | 255 << 23 (word 0) |
| otherwise | - | addInterp(ipa, 0xff, gk110_interpApply) |
| always | 10+ | register index of src0.getIndirect(0) |
| always | - | emitInterpMode(i) |
| always | - | emitPredicate(i) |
| always | 2+ | register index of def0 |
| if getSampleMode() == NV50_IR_INTERP_OFFSET | 32 + 10 | register index of src(op == OP_PINTERP ? 2 : 1) |
| otherwise | 49:42 | 255 << 10 (word 1) |

#### LoadStoreType (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| ty is TYPE_U8 | - | n = 0 |
| ty is TYPE_S8 | - | n = 1 |
| ty is TYPE_U16 | - | n = 2 |
| ty is TYPE_S16 | - | n = 3 |
| ty is TYPE_F32 or TYPE_U32 or TYPE_S32 | - | n = 4 |
| ty is TYPE_F64 or TYPE_U64 or TYPE_S64 | - | n = 5 |
| ty is TYPE_B128 | - | n = 6 |
| ty is default | - | n = 0 |

#### CachingMode (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| c is CACHE_CA | - | n = 0 |
| c is CACHE_CG | - | n = 1 |
| c is CACHE_CS | - | n = 2 |
| c is CACHE_CV | - | n = 3 |
| c is default | - | n = 0 |

#### STORE

| Condition | Bits | Value |
|---|---|---|
| always | - | where offset = SDATA(src0).offset |
| src0.getFile() is FILE_MEMORY_GLOBAL | 63:32 | word 1 = 0xe0000000 |
| src0.getFile() is FILE_MEMORY_GLOBAL | 31:0 | word 0 = 0x00000000 |
| src0.getFile() is FILE_MEMORY_LOCAL | 63:32 | word 1 = 0x7a800000 |
| src0.getFile() is FILE_MEMORY_LOCAL | 31:0 | word 0 = 0x00000002 |
| src0.getFile() is FILE_MEMORY_SHARED | 31:0 | word 0 = 0x00000002 |
| src0.getFile() is FILE_MEMORY_SHARED; if subOp == STORE_UNLOCKED | 63:32 | word 1 = 0x78400000 |
| src0.getFile() is FILE_MEMORY_SHARED; otherwise | 63:32 | word 1 = 0x7ac00000 |
| if code[0] & 0x2 | - | offset &= 0xffffff |
| if code[0] & 0x2 | - | emitLoadStoreType(dType, 0x33) |
| if code[0] & 0x2; if src0.getFile() == FILE_MEMORY_LOCAL | - | emitCachingMode(cache, 0x2f) |
| otherwise | - | emitLoadStoreType(dType, 0x38) |
| otherwise | - | emitCachingMode(cache, 0x3b) |
| always | 23+ | offset |
| always | - | word 1 \|= offset >> 9 |
| if src0.getFile() == FILE_MEMORY_SHARED && subOp == STORE_UNLOCKED | 32 + 16 | register index of def0 |
| always | - | emitPredicate(i) |
| always | 2+ | register index of src1 |
| always | 10+ | register index of src0.getIndirect(0) |
| if src0.getFile() == FILE_MEMORY_GLOBAL && src0.isIndirect(0) && getIndirect(0, 0)->reg.size == 8 | 55 | 1 << 23 (word 1) |

#### LOAD

| Condition | Bits | Value |
|---|---|---|
| always | - | where offset = SDATA(src0).offset |
| src0.getFile() is FILE_MEMORY_GLOBAL | 63:32 | word 1 = 0xc0000000 |
| src0.getFile() is FILE_MEMORY_GLOBAL | 31:0 | word 0 = 0x00000000 |
| src0.getFile() is FILE_MEMORY_LOCAL | 63:32 | word 1 = 0x7a000000 |
| src0.getFile() is FILE_MEMORY_LOCAL | 31:0 | word 0 = 0x00000002 |
| src0.getFile() is FILE_MEMORY_SHARED | 31:0 | word 0 = 0x00000002 |
| src0.getFile() is FILE_MEMORY_SHARED; if subOp == LOAD_LOCKED | 63:32 | word 1 = 0x77400000 |
| src0.getFile() is FILE_MEMORY_SHARED; otherwise | 63:32 | word 1 = 0x7a400000 |
| src0.getFile() is FILE_MEMORY_CONST; if !src0.isIndirect(0) && typeSizeof(dType) == 4 | - | emitMOV(i) |
| src0.getFile() is FILE_MEMORY_CONST | - | offset &= 0xffff |
| src0.getFile() is FILE_MEMORY_CONST | 31:0 | word 0 = 0x00000002 |
| src0.getFile() is FILE_MEMORY_CONST | 63:32 | word 1 = 0x7c800000 \| (src0.get()->reg.fileIndex << 7) |
| src0.getFile() is FILE_MEMORY_CONST | 47+ | subOp |
| if code[0] & 0x2 | - | offset &= 0xffffff |
| if code[0] & 0x2 | - | emitLoadStoreType(dType, 0x33) |
| if code[0] & 0x2; if src0.getFile() == FILE_MEMORY_LOCAL | - | emitCachingMode(cache, 0x2f) |
| otherwise | - | emitLoadStoreType(dType, 0x38) |
| otherwise | - | emitCachingMode(cache, 0x3b) |
| always | 23+ | offset |
| always | - | word 1 \|= offset >> 9 |
| always | - | where r = 0, p = -1 |
| if src0.getFile() == FILE_MEMORY_SHARED && subOp == LOAD_LOCKED; if def0.getFile() == FILE_PREDICATE | - | r = -1 |
| if src0.getFile() == FILE_MEMORY_SHARED && subOp == LOAD_LOCKED; if def0.getFile() == FILE_PREDICATE | - | p = 0 |
| if src0.getFile() == FILE_MEMORY_SHARED && subOp == LOAD_LOCKED; else if defExists(1) | - | p = 1 |
| always | - | emitPredicate(i) |
| if r >= 0 | 2+ | register index of def(r) |
| otherwise | 9:2 | 255 << 2 (word 0) |
| if p >= 0 | 32 + 16 | register index of def(p) |
| if getIndirect(0, 0) | 10+ | register index of src0.getIndirect(0) |
| if getIndirect(0, 0); if getIndirect(0, 0)->reg.size == 8 | 55 | 1 << 23 (word 1) |
| otherwise | 17:10 | 255 << 10 (word 0) |

#### MOV

| Condition | Bits | Value |
|---|---|---|
| if def0.getFile() == FILE_PREDICATE; if src0.getFile() == FILE_GPR | 31:0 | word 0 = 0x00000002 |
| if def0.getFile() == FILE_PREDICATE; if src0.getFile() == FILE_GPR | 63:32 | word 1 = 0xdb500000 |
| if def0.getFile() == FILE_PREDICATE; if src0.getFile() == FILE_GPR | 4:2 | 7 << 2 (word 0) |
| if def0.getFile() == FILE_PREDICATE; if src0.getFile() == FILE_GPR | 30:23 | 255 << 23 (word 0) |
| if def0.getFile() == FILE_PREDICATE; if src0.getFile() == FILE_GPR | 44:42 | 7 << 10 (word 1) |
| if def0.getFile() == FILE_PREDICATE; if src0.getFile() == FILE_GPR | 10+ | register index of src0 |
| if def0.getFile() == FILE_PREDICATE; else if src0.getFile() == FILE_PREDICATE | 31:0 | word 0 = 0x00000002 |
| if def0.getFile() == FILE_PREDICATE; else if src0.getFile() == FILE_PREDICATE | 63:32 | word 1 = 0x84800000 |
| if def0.getFile() == FILE_PREDICATE; else if src0.getFile() == FILE_PREDICATE | 4:2 | 7 << 2 (word 0) |
| if def0.getFile() == FILE_PREDICATE; else if src0.getFile() == FILE_PREDICATE | 34:32 | 7 << 0 (word 1) |
| if def0.getFile() == FILE_PREDICATE; else if src0.getFile() == FILE_PREDICATE | 44:42 | 7 << 10 (word 1) |
| if def0.getFile() == FILE_PREDICATE; else if src0.getFile() == FILE_PREDICATE | 14+ | register index of src0 |
| if def0.getFile() == FILE_PREDICATE; otherwise | - | emitNOP(i) |
| if def0.getFile() == FILE_PREDICATE | - | emitPredicate(i) |
| if def0.getFile() == FILE_PREDICATE | 5+ | register index of def0 |
| else if src0.getFile() == FILE_SYSTEM_VALUE | 31:0 | word 0 = 0x00000002 \| (getSRegEncoding(src0) << 23) |
| else if src0.getFile() == FILE_SYSTEM_VALUE | 63:32 | word 1 = 0x86400000 |
| else if src0.getFile() == FILE_SYSTEM_VALUE | - | emitPredicate(i) |
| else if src0.getFile() == FILE_SYSTEM_VALUE | 2+ | register index of def0 |
| else if src0.getFile() == FILE_IMMEDIATE | 31:0 | word 0 = 0x00000002 \| (lanes << 14) |
| else if src0.getFile() == FILE_IMMEDIATE | 63:32 | word 1 = 0x74000000 |
| else if src0.getFile() == FILE_IMMEDIATE | - | emitPredicate(i) |
| else if src0.getFile() == FILE_IMMEDIATE | 2+ | register index of def0 |
| else if src0.getFile() == FILE_IMMEDIATE | - | setImmediate32(i, 0, Modifier(0)) |
| else if src0.getFile() == FILE_PREDICATE | 31:0 | word 0 = 0x00000002 |
| else if src0.getFile() == FILE_PREDICATE | 63:32 | word 1 = 0x84401c07 |
| else if src0.getFile() == FILE_PREDICATE | - | emitPredicate(i) |
| else if src0.getFile() == FILE_PREDICATE | 2+ | register index of def0 |
| else if src0.getFile() == FILE_PREDICATE | 14+ | register index of src0 |
| otherwise | 63:52, 1:0 | **emitForm_C: opcode 0x24c (word 1 = opc << 20), category bits 1:0 = 0x2** |
| otherwise | 42+ | lanes |

#### ATOM

| Condition | Bits | Value |
|---|---|---|
| always | - | where hasDst = defExists(0) |
| always | - | where exch = subOp == ATOM_EXCH |
| always | 31:0 | word 0 = 0x00000002 |
| if subOp == ATOM_CAS | 63:32 | word 1 = 0x77800000 |
| otherwise | 63:32 | word 1 = 0x68000000 |
| subOp is ATOM_EXCH | 58 | set (word 1 \|= 0x04000000) |
| subOp is default | 55+ | subOp |
| dType is TYPE_S32 | 52 | set (word 1 \|= 0x00100000) |
| dType is TYPE_U64 | 53 | set (word 1 \|= 0x00200000) |
| dType is TYPE_F32 | 53:52 | set (word 1 \|= 0x00300000) |
| dType is TYPE_B128 | 54 | set (word 1 \|= 0x00400000) |
| dType is TYPE_S64 | 52, 54 | set (word 1 \|= 0x00500000) |
| always | - | emitPredicate(i) |
| always | 23+ | register index of src1 |
| if hasDst | 2+ | register index of def0 |
| else if !exch | 9:2 | 255 << 2 (word 0) |
| if hasDst \|\| !exch | - | where offset = SDATA(src0).offset |
| if hasDst \|\| !exch | 31+ | offset & 1 |
| if hasDst \|\| !exch | - | word 1 \|= (offset & 0xffffe) >> 1 |
| otherwise | - | srcAddr32(src0, 31) |
| if getIndirect(0, 0) | 10+ | register index of getIndirect(0, 0) |
| if getIndirect(0, 0); if getIndirect(0, 0)->reg.size == 8 | 51 | 1 << 19 (word 1) |
| otherwise | 17:10 | 255 << 10 (word 0) |

#### CCTL

| Condition | Bits | Value |
|---|---|---|
| always | - | where offset = SDATA(src0).offset |
| always | 31:0 | word 0 = 0x00000002 \| (subOp << 2) |
| if src0.getFile() == FILE_MEMORY_GLOBAL | 63:32 | word 1 = 0x7b000000 |
| otherwise | 63:32 | word 1 = 0x7c000000 |
| otherwise | - | offset &= 0xffffff |
| always | 23+ | offset |
| always | - | word 1 \|= offset >> 9 |
| if uses64bitAddress(i) | 55 | 1 << 23 (word 1) |
| always | 10+ | register index of src0.getIndirect(0) |
| always | - | emitPredicate(i) |

