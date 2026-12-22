# NVIDIA shader ISA: SM50 to SM62 (Maxwell and Pascal) instruction encodings

This file lists the instruction encodings of Maxwell (GM10x, GM20x, SM 5.0 to 5.3) and Pascal (GP10x, SM 6.0 to 6.2). A
control word comes before every three instructions; see [ShaderIsa.md](ShaderIsa.md#64-maxwell-and-pascal-control-words).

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

## NAK encodings (SM50 to SM62)

#### FAdd

| Condition | Bits | Field |
|---|---|---|
| if src1 is a 32-bit immediate that does not fit 20 bits | 63:48 | **opcode 0x0800** |
| if src1 is a 32-bit immediate that does not fit 20 bits | 7:0 | dst: GPR (RZ = 255) |
| if src1 is a 32-bit immediate that does not fit 20 bits | 15:8 | src0: GPR |
| if src1 is a 32-bit immediate that does not fit 20 bits | 54 | src0: abs |
| if src1 is a 32-bit immediate that does not fit 20 bits | 56 | src0: neg |
| if src1 is a 32-bit immediate that does not fit 20 bits | 51:20 | 32-bit immediate imm32 |
| if src1 is a 32-bit immediate that does not fit 20 bits | 55 | ftz |
| otherwise; src1 is GPR or RZ | 63:48 | **opcode 0x5c58** |
| otherwise; src1 is GPR or RZ | 27:20 | src1: GPR |
| otherwise; src1 is GPR or RZ | 49 | src1: abs |
| otherwise; src1 is GPR or RZ | 45 | src1: neg |
| otherwise; src1 is immediate | 63:48 | **opcode 0x3858** |
| otherwise; src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| otherwise; src1 is immediate | 56 | immediate sign (float bit 31) |
| otherwise; src1 is c[] constant | 63:48 | **opcode 0x4c58** |
| otherwise; src1 is c[] constant | 38:20 | src1: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| otherwise; src1 is c[] constant | 49 | src1: abs |
| otherwise; src1 is c[] constant | 45 | src1: neg |
| otherwise | 7:0 | dst: GPR (RZ = 255) |
| otherwise | 15:8 | src0: GPR |
| otherwise | 46 | src0: abs |
| otherwise | 48 | src0: neg |
| otherwise | 40:39 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| otherwise | 44 | ftz |
| otherwise | 50 | saturate |

#### FFma

| Condition | Bits | Field |
|---|---|---|
| always | - | where fneg_fmul = src0.neg ^ src1.neg |
| always | - | where fneg_src2 = src2.neg |
| src2 is GPR or RZ; src1 is GPR or RZ | 63:48 | **opcode 0x5980** |
| src2 is GPR or RZ; src1 is GPR or RZ | 27:20 | src1: GPR (RZ = 255) |
| src2 is GPR or RZ; src1 is immediate | 63:48 | **opcode 0x3280** |
| src2 is GPR or RZ; src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src2 is GPR or RZ; src1 is immediate | 56 | immediate sign (float bit 31) |
| src2 is GPR or RZ; src1 is c[] constant | 63:48 | **opcode 0x4980** |
| src2 is GPR or RZ; src1 is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src2 is GPR or RZ | 46:39 | src2: GPR (RZ = 255) |
| src2 is c[] constant | 63:48 | **opcode 0x5180** |
| src2 is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src2 is c[] constant | 46:39 | src1: GPR (RZ = 255) |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 48 | fneg_fmul |
| always | 49 | fneg_src2 |
| always | 50 | saturate |
| always | 52:51 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 53 | ftz |
| always | 54 | dnz |

#### FMnMx

| Condition | Bits | Field |
|---|---|---|
| src1 is GPR or RZ | 63:48 | **opcode 0x5c60** |
| src1 is GPR or RZ | 27:20 | src1: GPR |
| src1 is GPR or RZ | 49 | src1: abs |
| src1 is GPR or RZ | 45 | src1: neg |
| src1 is immediate | 63:48 | **opcode 0x3860** |
| src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src1 is immediate | 56 | immediate sign (float bit 31) |
| src1 is c[] constant | 63:48 | **opcode 0x4c60** |
| src1 is c[] constant | 38:20 | src1: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src1 is c[] constant | 49 | src1: abs |
| src1 is c[] constant | 45 | src1: neg |
| always | 15:8 | src0: GPR |
| always | 46 | src0: abs |
| always | 48 | src0: neg |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 41:39 | min: predicate (PT = 7) |
| always | 42 | min: invert |
| always | 44 | ftz |

#### FMul

| Condition | Bits | Field |
|---|---|---|
| always | - | where fneg = src0.neg ^ src1.neg |
| if src1 is a 32-bit immediate that does not fit 20 bits | 63:48 | **opcode 0x1e00** |
| if src1 is a 32-bit immediate that does not fit 20 bits | 53 | ftz |
| if src1 is a 32-bit immediate that does not fit 20 bits | 54 | dnz |
| if src1 is a 32-bit immediate that does not fit 20 bits | 55 | saturate |
| if src1 is a 32-bit immediate that does not fit 20 bits | 51:20 | 32-bit immediate imm32 |
| otherwise; src1 is GPR or RZ | 63:48 | **opcode 0x5c68** |
| otherwise; src1 is GPR or RZ | 27:20 | src1: GPR (RZ = 255) |
| otherwise; src1 is immediate | 63:48 | **opcode 0x3868** |
| otherwise; src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| otherwise; src1 is immediate | 56 | immediate sign (float bit 31) |
| otherwise; src1 is c[] constant | 63:48 | **opcode 0x4c68** |
| otherwise; src1 is c[] constant | 38:20 | cbuf: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| otherwise | 40:39 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| otherwise | 43:41 | 0x0 |
| otherwise | 44 | ftz |
| otherwise | 45 | dnz |
| otherwise | 48 | fneg |
| otherwise | 50 | saturate |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 7:0 | dst: GPR (RZ = 255) |

#### Rro

| Condition | Bits | Field |
|---|---|---|
| src is GPR or RZ | 63:48 | **opcode 0x5c90** |
| src is GPR or RZ | 27:20 | src: GPR |
| src is GPR or RZ | 49 | src: abs |
| src is GPR or RZ | 45 | src: neg |
| src is immediate | 63:48 | **opcode 0x3890** |
| src is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src is immediate | 56 | immediate sign (float bit 31) |
| src is c[] constant | 63:48 | **opcode 0x4c90** |
| src is c[] constant | 38:20 | src: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src is c[] constant | 49 | src: abs |
| src is c[] constant | 45 | src: neg |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 39 | op: SinCos = 0, Exp2 = 1 |

#### MuFu

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0x5080** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src: GPR |
| always | 46 | src: abs |
| always | 48 | src: neg |
| always | 23:20 | op: Cos = 0, Sin = 1, Exp2 = 2, Log2 = 3, Rcp = 4, Rsq = 5, Rcp64H = 6, Rsq64H = 7, Sqrt if e.sm.sm >= 52 = 8, Sqrt = not encodable, Tanh = not encodable |

#### FSet

| Condition | Bits | Field |
|---|---|---|
| src1 is GPR or RZ | 63:48 | **opcode 0x5800** |
| src1 is GPR or RZ | 27:20 | src1: GPR |
| src1 is GPR or RZ | 44 | src1: abs |
| src1 is GPR or RZ | 53 | src1: neg |
| src1 is immediate | 63:48 | **opcode 0x3000** |
| src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src1 is immediate | 56 | immediate sign (float bit 31) |
| src1 is c[] constant | 63:48 | **opcode 0x4800** |
| src1 is c[] constant | 38:20 | src1: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src1 is c[] constant | 44 | src1: abs |
| src1 is c[] constant | 6 | src1: neg |
| always | 15:8 | src0: GPR |
| always | 54 | src0: abs |
| always | 43 | src0: neg |
| always | 41:39 | True: predicate (PT = 7) |
| always | 42 | True: invert |
| always | 51:48 | set_float_cmp_op: cmp_op |
| always | 52 | true |
| always | 55 | ftz |
| always | 7:0 | dst: GPR (RZ = 255) |

#### FSetP

| Condition | Bits | Field |
|---|---|---|
| src1 is GPR or RZ | 63:48 | **opcode 0x5bb0** |
| src1 is GPR or RZ | 27:20 | src1: GPR |
| src1 is GPR or RZ | 44 | src1: abs |
| src1 is GPR or RZ | 6 | src1: neg |
| src1 is immediate | 63:48 | **opcode 0x36b0** |
| src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src1 is immediate | 56 | immediate sign (float bit 31) |
| src1 is c[] constant | 63:48 | **opcode 0x4bb0** |
| src1 is c[] constant | 38:20 | src1: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src1 is c[] constant | 44 | src1: abs |
| src1 is c[] constant | 6 | src1: neg |
| always | 5:3 | dst: predicate dst (PT = 7 when unused) |
| always | 2:0 | unused: predicate dst (PT = 7 when unused) |
| always | 15:8 | src0: GPR |
| always | 7 | src0: abs |
| always | 43 | src0: neg |
| always | 41:39 | accum: predicate (PT = 7) |
| always | 42 | accum: invert |
| always | 46:45 | set_pred_set_op: set_op |
| always | 47 | ftz |
| always | 51:48 | set_float_cmp_op: cmp_op |

#### FSwzAdd

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0x50f8** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 27:20 | src1: GPR (RZ = 255) |
| always | 40:39 | rnd_mode: NearestEven = 0, NegInf = 1, PosInf = 2, Zero = 3 |
| for each lane i = 0-3 | 29+2i:28+2i (lane 0 at 29:28, lane 3 at 35:34) | op: Add = 0, SubLeft = 1, SubRight = 2, MoveLeft = 3 |
| always | 38 | set_tex_ndv: deriv_mode |
| always | 44 | ftz |
| always | 47 | false |

#### DAdd

| Condition | Bits | Field |
|---|---|---|
| src1 is GPR or RZ | 63:48 | **opcode 0x5c70** |
| src1 is GPR or RZ | 27:20 | src1: GPR |
| src1 is GPR or RZ | 49 | src1: abs |
| src1 is GPR or RZ | 45 | src1: neg |
| src1 is immediate | 63:48 | **opcode 0x3870** |
| src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src1 is immediate | 56 | immediate sign (float bit 31) |
| src1 is c[] constant | 63:48 | **opcode 0x4c70** |
| src1 is c[] constant | 38:20 | src1: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src1 is c[] constant | 49 | src1: abs |
| src1 is c[] constant | 45 | src1: neg |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src0: GPR |
| always | 46 | src0: abs |
| always | 48 | src0: neg |
| always | 40:39 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### DFma

| Condition | Bits | Field |
|---|---|---|
| always | - | where fneg_fmul = src0.neg ^ src1.neg |
| always | - | where fneg_src2 = src2.neg |
| src2 is GPR or RZ; src1 is GPR or RZ | 63:48 | **opcode 0x5b70** |
| src2 is GPR or RZ; src1 is GPR or RZ | 27:20 | src1: GPR (RZ = 255) |
| src2 is GPR or RZ; src1 is immediate | 63:48 | **opcode 0x3670** |
| src2 is GPR or RZ; src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src2 is GPR or RZ; src1 is immediate | 56 | immediate sign (float bit 31) |
| src2 is GPR or RZ; src1 is c[] constant | 63:48 | **opcode 0x4b70** |
| src2 is GPR or RZ; src1 is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src2 is GPR or RZ | 46:39 | src2: GPR (RZ = 255) |
| src2 is c[] constant | 63:48 | **opcode 0x5370** |
| src2 is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src2 is c[] constant | 46:39 | src1: GPR (RZ = 255) |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 48 | fneg_fmul |
| always | 49 | fneg_src2 |
| always | 51:50 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### DMnMx

| Condition | Bits | Field |
|---|---|---|
| src1 is GPR or RZ | 63:48 | **opcode 0x5c50** |
| src1 is GPR or RZ | 27:20 | src1: GPR |
| src1 is GPR or RZ | 49 | src1: abs |
| src1 is GPR or RZ | 45 | src1: neg |
| src1 is immediate | 63:48 | **opcode 0x3850** |
| src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src1 is immediate | 56 | immediate sign (float bit 31) |
| src1 is c[] constant | 63:48 | **opcode 0x4c50** |
| src1 is c[] constant | 38:20 | src1: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src1 is c[] constant | 49 | src1: abs |
| src1 is c[] constant | 45 | src1: neg |
| always | 15:8 | src0: GPR |
| always | 46 | src0: abs |
| always | 48 | src0: neg |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 41:39 | min: predicate (PT = 7) |
| always | 42 | min: invert |

#### DMul

| Condition | Bits | Field |
|---|---|---|
| always | - | where fneg = src0.neg ^ src1.neg |
| src1 is GPR or RZ | 63:48 | **opcode 0x5c80** |
| src1 is GPR or RZ | 27:20 | src1: GPR (RZ = 255) |
| src1 is immediate | 63:48 | **opcode 0x3880** |
| src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src1 is immediate | 56 | immediate sign (float bit 31) |
| src1 is c[] constant | 63:48 | **opcode 0x4c80** |
| src1 is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 40:39 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 48 | fneg |

#### DSetP

| Condition | Bits | Field |
|---|---|---|
| src1 is GPR or RZ | 63:48 | **opcode 0x5b80** |
| src1 is GPR or RZ | 27:20 | src1: GPR |
| src1 is GPR or RZ | 44 | src1: abs |
| src1 is GPR or RZ | 6 | src1: neg |
| src1 is immediate | 63:48 | **opcode 0x3680** |
| src1 is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src1 is immediate | 56 | immediate sign (float bit 31) |
| src1 is c[] constant | 63:48 | **opcode 0x4b80** |
| src1 is c[] constant | 38:20 | src1: GPR |
| src1 is c[] constant | 44 | src1: abs |
| src1 is c[] constant | 6 | src1: neg |
| always | 5:3 | dst: predicate dst (PT = 7 when unused) |
| always | 2:0 | unused: predicate dst (PT = 7 when unused) |
| always | 41:39 | accum: predicate (PT = 7) |
| always | 42 | accum: invert |
| always | 46:45 | set_pred_set_op: set_op |
| always | 51:48 | set_float_cmp_op: cmp_op |
| always | 15:8 | src0: GPR |
| always | 7 | src0: abs |
| always | 43 | src0: neg |

#### Bfe

| Condition | Bits | Field |
|---|---|---|
| range is GPR or RZ | 63:48 | **opcode 0x5c00** |
| range is GPR or RZ | 27:20 | range: GPR (RZ = 255) |
| range is immediate | 63:48 | **opcode 0x3800** |
| range is immediate | 38:20 | imm32 & 0xffff: signed 20-bit immediate, low 19 bits |
| range is immediate | 56 | immediate sign (bit 19) |
| range is c[] constant | 63:48 | **opcode 0x4c00** |
| range is c[] constant | 38:20 | cbuf: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| if signed | 48 | true |
| if reverse | 40 | true |
| always | 15:8 | base: GPR (RZ = 255) |
| always | 7:0 | dst: GPR (RZ = 255) |

#### Flo

| Condition | Bits | Field |
|---|---|---|
| src is GPR or RZ | 63:48 | **opcode 0x5c30** |
| src is GPR or RZ | 27:20 | src: GPR (RZ = 255) |
| src is immediate | 63:48 | **opcode 0x3830** |
| src is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| src is immediate | 56 | immediate sign (bit 19) |
| src is c[] constant | 63:48 | **opcode 0x4c30** |
| src is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 40 | src.not |
| always | 48 | signed |
| always | 41 | return_shift_amount |
| always | 47 | false |

#### IAdd2

| Condition | Bits | Field |
|---|---|---|
| if let (imm32) = src1.as_imm_not_i20() | 63:48 | **opcode 0x1c00** |
| if let (imm32) = src1.as_imm_not_i20() | 7:0 | dst: GPR (RZ = 255) |
| if let (imm32) = src1.as_imm_not_i20() | 15:8 | src0: GPR |
| if let (imm32) = src1.as_imm_not_i20() | 56 | src0: integer negate |
| if let (imm32) = src1.as_imm_not_i20() | 51:20 | 32-bit immediate imm32 |
| if let (imm32) = src1.as_imm_not_i20() | 52 | carry_out |
| if let (imm32) = src1.as_imm_not_i20() | 53 | false |
| otherwise; src1 is GPR or RZ | 63:48 | **opcode 0x5c10** |
| otherwise; src1 is GPR or RZ | 27:20 | src1: GPR |
| otherwise; src1 is GPR or RZ | 48 | src1: integer negate |
| otherwise; src1 is immediate | 63:48 | **opcode 0x3810** |
| otherwise; src1 is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| otherwise; src1 is immediate | 56 | immediate sign (bit 19) |
| otherwise; src1 is c[] constant | 63:48 | **opcode 0x4c10** |
| otherwise; src1 is c[] constant | 38:20 | src1: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| otherwise; src1 is c[] constant | 48 | src1: integer negate |
| otherwise | 7:0 | dst: GPR (RZ = 255) |
| otherwise | 15:8 | src0: GPR |
| otherwise | 49 | src0: integer negate |
| otherwise | 43 | false |
| otherwise | 47 | carry_out |

#### IAdd2X

| Condition | Bits | Field |
|---|---|---|
| if let (imm32) = src1.as_imm_not_i20() | 63:48 | **opcode 0x1c00** |
| if let (imm32) = src1.as_imm_not_i20() | 7:0 | dst: GPR (RZ = 255) |
| if let (imm32) = src1.as_imm_not_i20() | 15:8 | src0: GPR |
| if let (imm32) = src1.as_imm_not_i20() | 56 | src0: bitwise not |
| if let (imm32) = src1.as_imm_not_i20() | 51:20 | 32-bit immediate imm32 |
| if let (imm32) = src1.as_imm_not_i20() | 52 | carry_out |
| if let (imm32) = src1.as_imm_not_i20() | 53 | true |
| otherwise; src1 is GPR or RZ | 63:48 | **opcode 0x5c10** |
| otherwise; src1 is GPR or RZ | 27:20 | src1: GPR |
| otherwise; src1 is GPR or RZ | 48 | src1: bitwise not |
| otherwise; src1 is immediate | 63:48 | **opcode 0x3810** |
| otherwise; src1 is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| otherwise; src1 is immediate | 56 | immediate sign (bit 19) |
| otherwise; src1 is c[] constant | 63:48 | **opcode 0x4c10** |
| otherwise; src1 is c[] constant | 38:20 | src1: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| otherwise; src1 is c[] constant | 48 | src1: bitwise not |
| otherwise | 7:0 | dst: GPR (RZ = 255) |
| otherwise | 15:8 | src0: GPR |
| otherwise | 49 | src0: bitwise not |
| otherwise | 43 | true |
| otherwise | 47 | carry_out |

#### IMad

| Condition | Bits | Field |
|---|---|---|
| always | - | where ineg_imul = src0.neg ^ src1.neg |
| always | - | where ineg_src2 = src2.neg |
| src2 is GPR or RZ; src1 is GPR or RZ | 63:48 | **opcode 0x5a00** |
| src2 is GPR or RZ; src1 is GPR or RZ | 27:20 | src1: GPR (RZ = 255) |
| src2 is GPR or RZ; src1 is immediate | 63:48 | **opcode 0x3400** |
| src2 is GPR or RZ; src1 is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| src2 is GPR or RZ; src1 is immediate | 56 | immediate sign (bit 19) |
| src2 is GPR or RZ; src1 is c[] constant | 63:48 | **opcode 0x4a00** |
| src2 is GPR or RZ; src1 is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src2 is GPR or RZ | 46:39 | src2: GPR (RZ = 255) |
| src2 is c[] constant | 63:48 | **opcode 0x5200** |
| src2 is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src2 is c[] constant | 46:39 | src1: GPR (RZ = 255) |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 48 | signed |
| always | 51 | ineg_imul |
| always | 52 | ineg_src2 |
| always | 53 | signed |

#### IMul

| Condition | Bits | Field |
|---|---|---|
| if let (i) = src1.as_imm_not_i20() | 63:48 | **opcode 0x1fc0** |
| if let (i) = src1.as_imm_not_i20() | 51:20 | 32-bit immediate i |
| if let (i) = src1.as_imm_not_i20() | 53 | high |
| if let (i) = src1.as_imm_not_i20() | 54 | signed[0] |
| if let (i) = src1.as_imm_not_i20() | 55 | signed[1] |
| otherwise; src1 is GPR or RZ | 63:48 | **opcode 0x5c38** |
| otherwise; src1 is GPR or RZ | 27:20 | src1: GPR (RZ = 255) |
| otherwise; src1 is immediate | 63:48 | **opcode 0x3838** |
| otherwise; src1 is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| otherwise; src1 is immediate | 56 | immediate sign (bit 19) |
| otherwise; src1 is c[] constant | 63:48 | **opcode 0x4c38** |
| otherwise; src1 is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| otherwise | 39 | high |
| otherwise | 40 | signed[0] |
| otherwise | 41 | signed[1] |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |

#### IMnMx

| Condition | Bits | Field |
|---|---|---|
| src1 is GPR or RZ | 63:48 | **opcode 0x5c20** |
| src1 is GPR or RZ | 27:20 | src1: GPR (RZ = 255) |
| src1 is immediate | 63:48 | **opcode 0x3820** |
| src1 is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| src1 is immediate | 56 | immediate sign (bit 19) |
| src1 is c[] constant | 63:48 | **opcode 0x4c20** |
| src1 is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 41:39 | min: predicate (PT = 7) |
| always | 42 | min: invert |
| always | 47 | false |
| always | 48 | cmp_type: U32 = false, I32 = true |

#### ISetP

| Condition | Bits | Field |
|---|---|---|
| src1 is GPR or RZ | 63:48 | **opcode 0x5b60** |
| src1 is GPR or RZ | 27:20 | src1: GPR (RZ = 255) |
| src1 is immediate | 63:48 | **opcode 0x3660** |
| src1 is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| src1 is immediate | 56 | immediate sign (bit 19) |
| src1 is c[] constant | 63:48 | **opcode 0x4b60** |
| src1 is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 2:0 | unused: predicate dst (PT = 7 when unused) |
| always | 5:3 | dst: predicate dst (PT = 7 when unused) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 41:39 | accum: predicate (PT = 7) |
| always | 42 | accum: invert |
| always | 43 | ex |
| always | 46:45 | set_pred_set_op: set_op |
| always | 48 | cmp_type: U32 = 0, I32 = 1 |
| always | 51:49 | set_int_cmp_op: cmp_op |

#### Lop2

| Condition | Bits | Field |
|---|---|---|
| if let (imm32) = src1.as_imm_not_i20() | 63:48 | **opcode 0x0400** |
| if let (imm32) = src1.as_imm_not_i20() | 7:0 | dst: GPR (RZ = 255) |
| if let (imm32) = src1.as_imm_not_i20() | 15:8 | src0: GPR |
| if let (imm32) = src1.as_imm_not_i20() | 55 | src0: bitwise not |
| if let (imm32) = src1.as_imm_not_i20() | 51:20 | 32-bit immediate imm32 |
| if let (imm32) = src1.as_imm_not_i20() | 54:53 | op: And = 0, Or = 1, Xor = 2, PassB = not encodable |
| if let (imm32) = src1.as_imm_not_i20() | 56 | src1.not |
| otherwise; src1 is GPR or RZ | 63:48 | **opcode 0x5c40** |
| otherwise; src1 is GPR or RZ | 27:20 | src1: GPR |
| otherwise; src1 is GPR or RZ | 40 | src1: bitwise not |
| otherwise; src1 is immediate | 63:48 | **opcode 0x3840** |
| otherwise; src1 is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| otherwise; src1 is immediate | 56 | immediate sign (bit 19) |
| otherwise; src1 is c[] constant | 63:48 | **opcode 0x4c40** |
| otherwise; src1 is c[] constant | 38:20 | src1: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| otherwise; src1 is c[] constant | 40 | src1: bitwise not |
| otherwise | 7:0 | dst: GPR (RZ = 255) |
| otherwise | 15:8 | src0: GPR |
| otherwise | 39 | src0: bitwise not |
| otherwise | 42:41 | op: And = 0, Or = 1, Xor = 2, PassB = 3 |
| otherwise | 50:48 | unused: predicate dst (PT = 7 when unused) |

#### PopC

| Condition | Bits | Field |
|---|---|---|
| src is GPR or RZ | 63:48 | **opcode 0x5c08** |
| src is GPR or RZ | 27:20 | src: GPR |
| src is GPR or RZ | 40 | src: bitwise not |
| src is immediate | 63:48 | **opcode 0x3808** |
| src is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| src is immediate | 56 | immediate sign (bit 19) |
| src is immediate | 40 | src.not |
| src is c[] constant | 63:48 | **opcode 0x4c08** |
| src is c[] constant | 38:20 | src: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src is c[] constant | 40 | src: bitwise not |
| always | 7:0 | dst: GPR (RZ = 255) |

#### Shf

| Condition | Bits | Field |
|---|---|---|
| shift is GPR or RZ | 63:48 | **opcode if self.right { 0x5cf8 } else { 0x5bf8 }** |
| shift is GPR or RZ | 27:20 | shift: GPR (RZ = 255) |
| shift is immediate | 63:48 | **opcode if self.right { 0x38f8 } else { 0x36f8 }** |
| shift is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| shift is immediate | 56 | immediate sign (bit 19) |
| always | 38:37 | data_type: I32 = 0, U32 = 0, U64 = 2, I64 = 3, _ = not encodable |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | low: GPR (RZ = 255) |
| always | 46:39 | high: GPR (RZ = 255) |
| always | 47 | false |
| always | 48 | dst_high && right |
| always | 49 | false |
| always | 50 | wrap |

#### Shl

| Condition | Bits | Field |
|---|---|---|
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src: GPR (RZ = 255) |
| shift is GPR or RZ | 63:48 | **opcode 0x5c48** |
| shift is GPR or RZ | 27:20 | shift: GPR (RZ = 255) |
| shift is immediate | 63:48 | **opcode 0x3848** |
| shift is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| shift is immediate | 56 | immediate sign (bit 19) |
| shift is c[] constant | 63:48 | **opcode 0x4c48** |
| shift is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 39 | wrap |

#### Shr

| Condition | Bits | Field |
|---|---|---|
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src: GPR (RZ = 255) |
| shift is GPR or RZ | 63:48 | **opcode 0x5c28** |
| shift is GPR or RZ | 27:20 | shift: GPR (RZ = 255) |
| shift is immediate | 63:48 | **opcode 0x3828** |
| shift is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| shift is immediate | 56 | immediate sign (bit 19) |
| shift is c[] constant | 63:48 | **opcode 0x4c28** |
| shift is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 39 | wrap |
| always | 48 | signed |

#### F2F

| Condition | Bits | Field |
|---|---|---|
| always | - | where src = src.clone().without_swizzle() |
| src is GPR or RZ | 63:48 | **opcode 0x5ca8** |
| src is GPR or RZ | 27:20 | src: GPR |
| src is GPR or RZ | 49 | src: abs |
| src is GPR or RZ | 45 | src: neg |
| src is immediate | 63:48 | **opcode 0x38a8** |
| src is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| src is immediate | 56 | immediate sign (bit 19) |
| src is c[] constant | 63:48 | **opcode 0x4ca8** |
| src is c[] constant | 38:20 | src: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src is c[] constant | 49 | src: abs |
| src is c[] constant | 45 | src: neg |
| always | 9:8 | (dst_type.bits() / 8).ilog2() |
| always | 11:10 | (src_type.bits() / 8).ilog2() |
| always | 40:39 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 41 | src.src_swizzle == Yy |
| always | 42 | integer_rnd |
| always | 44 | ftz |
| always | 50 | false |
| always | 7:0 | dst: GPR (RZ = 255) |

#### F2I

| Condition | Bits | Field |
|---|---|---|
| src is GPR or RZ | 63:48 | **opcode 0x5cb0** |
| src is GPR or RZ | 27:20 | src: GPR |
| src is GPR or RZ | 49 | src: abs |
| src is GPR or RZ | 45 | src: neg |
| src is immediate | 63:48 | **opcode 0x38b0** |
| src is immediate | 38:20 | imm32: float immediate bits 30:12 |
| src is immediate | 56 | immediate sign (float bit 31) |
| src is c[] constant | 63:48 | **opcode 0x4cb0** |
| src is c[] constant | 38:20 | src: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src is c[] constant | 49 | src: abs |
| src is c[] constant | 45 | src: neg |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 9:8 | (dst_type.bits() / 8).ilog2() |
| always | 11:10 | (src_type.bits() / 8).ilog2() |
| always | 12 | dst_type.is_signed() |
| always | 40:39 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 41 | src.src_swizzle == Yy |
| always | 44 | ftz |
| always | 47 | false |

#### I2F

| Condition | Bits | Field |
|---|---|---|
| src is GPR or RZ | 63:48 | **opcode 0x5cb8** |
| src is GPR or RZ | 27:20 | src: GPR |
| src is GPR or RZ | 45 | src: integer negate |
| src is immediate | 63:48 | **opcode 0x38b8** |
| src is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| src is immediate | 56 | immediate sign (bit 19) |
| src is c[] constant | 63:48 | **opcode 0x4cb8** |
| src is c[] constant | 38:20 | src: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src is c[] constant | 45 | src: integer negate |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 9:8 | (dst_type.bits() / 8).ilog2() |
| always | 11:10 | (src_type.bits() / 8).ilog2() |
| always | 13 | src_type.is_signed() |
| always | 40:39 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 42:41 | 0 |
| always | 49 | false |

#### I2I

| Condition | Bits | Field |
|---|---|---|
| src is GPR or RZ | 63:48 | **opcode 0x5ce0** |
| src is GPR or RZ | 27:20 | src: GPR (RZ = 255) |
| src is immediate | 63:48 | **opcode 0x38e0** |
| src is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| src is immediate | 56 | immediate sign (bit 19) |
| src is c[] constant | 63:48 | **opcode 0x4ce0** |
| src is c[] constant | 38:20 | cbuf: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 9:8 | (dst_type.bits() / 8).ilog2() |
| always | 11:10 | (src_type.bits() / 8).ilog2() |
| always | 12 | dst_type.is_signed() |
| always | 13 | src_type.is_signed() |
| always | 42:41 | 0 |
| always | 45 | neg |
| always | 47 | false |
| always | 49 | abs |
| always | 50 | saturate |

#### Mov

| Condition | Bits | Field |
|---|---|---|
| src is GPR or RZ | 63:48 | **opcode 0x5c98** |
| src is GPR or RZ | 27:20 | src: GPR (RZ = 255) |
| src is GPR or RZ | 42:39 | quad_lanes |
| src is immediate | 63:48 | **opcode 0x0100** |
| src is immediate | 51:20 | 32-bit immediate imm32 |
| src is immediate | 15:12 | quad_lanes |
| src is c[] constant | 63:48 | **opcode 0x4c98** |
| src is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| src is c[] constant | 42:39 | quad_lanes |
| always | 7:0 | dst: GPR (RZ = 255) |

#### Prmt

| Condition | Bits | Field |
|---|---|---|
| sel is GPR or RZ | 63:48 | **opcode 0x5bc0** |
| sel is GPR or RZ | 27:20 | sel: GPR (RZ = 255) |
| sel is immediate | 63:48 | **opcode 0x36c0** |
| sel is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| sel is immediate | 56 | immediate sign (bit 19) |
| sel is c[] constant | 63:48 | **opcode 0x4bc0** |
| sel is c[] constant | 38:20 | cb: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 46:39 | src1: GPR (RZ = 255) |
| always | 50:48 | mode: Index = 0, Forward4Extract = 1, Backward4Extract = 2, Replicate8 = 3, EdgeClampLeft = 4, EdgeClampRight = 5, Replicate16 = 6 |

#### Sel

| Condition | Bits | Field |
|---|---|---|
| src1 is GPR or RZ | 63:48 | **opcode 0x5ca0** |
| src1 is GPR or RZ | 27:20 | src1: GPR (RZ = 255) |
| src1 is immediate | 63:48 | **opcode 0x38a0** |
| src1 is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| src1 is immediate | 56 | immediate sign (bit 19) |
| src1 is c[] constant | 63:48 | **opcode 0x4ca0** |
| src1 is c[] constant | 38:20 | cbuf: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 41:39 | cond: predicate (PT = 7) |
| always | 42 | cond: invert |

#### Shfl

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xef10** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 50:48 | in_bounds: predicate dst (PT = 7 when unused) |
| always | 15:8 | src: GPR (RZ = 255) |
| lane is GPR or RZ | 28 | false |
| lane is GPR or RZ | 27:20 | lane: GPR (RZ = 255) |
| lane is immediate | 28 | true |
| lane is immediate | 24:20 | imm32 |
| c is GPR or RZ | 29 | false |
| c is GPR or RZ | 46:39 | c: GPR (RZ = 255) |
| c is immediate | 29 | true |
| c is immediate | 46:34 | imm32 |
| always | 31:30 | op: Idx = 0, Up = 1, Down = 2, Bfly = 3 |

#### PSetP

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0x5090** |
| always | 5:3 | dst0: predicate dst (PT = 7 when unused) |
| always | 2:0 | dst1: predicate dst (PT = 7 when unused) |
| always | 14:12 | src0: predicate (PT = 7) |
| always | 15 | src0: invert |
| always | 31:29 | src1: predicate (PT = 7) |
| always | 32 | src1: invert |
| always | 41:39 | src2: predicate (PT = 7) |
| always | 42 | src2: invert |
| always | 25:24 | set_pred_set_op: ops[0] |
| always | 46:45 | set_pred_set_op: ops[1] |

#### Tex

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:48 | **opcode 0x0380** |
| tex is Bound(idx) | 48:36 | idx |
| tex is Bound(idx) | 54 | offset_mode == AddOffI |
| tex is Bound(idx) | 56:55 | set_tex_lod_mode: lod_mode |
| tex is Bindless | 63:48 | **opcode 0xdeb8** |
| tex is Bindless | 36 | offset_mode == AddOffI |
| tex is Bindless | 38:37 | set_tex_lod_mode: lod_mode |
| always | 7:0 | dst0: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 27:20 | src1: GPR (RZ = 255) |
| always | 30:28 | set_tex_dim: dim |
| always | 34:31 | set_tex_channel_mask: channel_mask |
| always | 35 | set_tex_ndv: deriv_mode |
| always | 49 | nodep |
| always | 50 | z_cmpr |

#### Tld

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:48 | **opcode 0xdc38** |
| tex is Bound(idx) | 48:36 | idx |
| tex is Bindless | 63:48 | **opcode 0xdd38** |
| always | 7:0 | dst0: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 27:20 | src1: GPR (RZ = 255) |
| always | 30:28 | set_tex_dim: dim |
| always | 34:31 | set_tex_channel_mask: channel_mask |
| always | 35 | offset_mode == AddOffI |
| always | 49 | nodep |
| always | 50 | is_ms |
| always | 55 | lod_mode == Lod |

#### Tld4

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:48 | **opcode 0xc838** |
| tex is Bound(idx) | 48:36 | idx |
| tex is Bound(idx) | 55:54 | offset_mode |
| tex is Bound(idx) | 57:56 | comp |
| tex is Bindless | 63:48 | **opcode 0xdef8** |
| tex is Bindless | 37:36 | offset_mode |
| tex is Bindless | 39:38 | comp |
| always | 7:0 | dst0: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 27:20 | src1: GPR (RZ = 255) |
| always | 30:28 | set_tex_dim: dim |
| always | 34:31 | set_tex_channel_mask: channel_mask |
| always | 35 | false |
| always | 49 | nodep |
| always | 50 | z_cmpr |

#### Tmml

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:48 | **opcode 0xdf58** |
| tex is Bound(idx) | 48:36 | idx |
| tex is Bindless | 63:48 | **opcode 0xdf60** |
| always | 7:0 | dst0: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 27:20 | src1: GPR (RZ = 255) |
| always | 30:28 | set_tex_dim: dim |
| always | 34:31 | set_tex_channel_mask: channel_mask |
| always | 35 | set_tex_ndv: deriv_mode |
| always | 49 | nodep |

#### Txd

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:48 | **opcode 0xde38** |
| tex is Bound(idx) | 48:36 | idx |
| tex is Bindless | 63:48 | **opcode 0xde78** |
| always | 7:0 | dst0: GPR (RZ = 255) |
| always | 15:8 | src0: GPR (RZ = 255) |
| always | 27:20 | src1: GPR (RZ = 255) |
| always | 30:28 | set_tex_dim: dim |
| always | 34:31 | set_tex_channel_mask: channel_mask |
| always | 35 | offset_mode == AddOffI |
| always | 49 | nodep |

#### Txq

| Condition | Bits | Field |
|---|---|---|
| tex is Bound(idx) | 63:48 | **opcode 0xdf48** |
| tex is Bound(idx) | 48:36 | idx |
| tex is Bindless | 63:48 | **opcode 0xdf50** |
| always | 7:0 | dst0: GPR (RZ = 255) |
| always | 15:8 | src: GPR (RZ = 255) |
| always | 27:22 | query: Dimension = 1, TextureType = 2, SamplerPos = 5 |
| always | 34:31 | set_tex_channel_mask: channel_mask |
| always | 49 | nodep |

#### SuLd

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xeb00** |
| image_access is Binary(mem_type) | 52 | true |
| image_access is Binary(mem_type) | 22:20 | set_mem_type: mem_type |
| image_access is Formatted(channel_mask) | 52 | false |
| image_access is Formatted(channel_mask) | 23:20 | set_image_channel_mask: channel_mask |
| always | 35:33 | set_image_dim: image_dim |
| always | - | where cache_op = select( e.sm, Global(A64), mem_order, mem_eviction_priority, ) |
| always | 25:24 | set_ld_cache_op: cache_op |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | coord: GPR (RZ = 255) |
| always | 46:39 | handle: GPR (RZ = 255) |

#### SuSt

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xeb20** |
| image_access is Binary(mem_type) | 52 | true |
| image_access is Binary(mem_type) | 22:20 | set_mem_type: mem_type |
| image_access is Formatted(channel_mask) | 52 | false |
| image_access is Formatted(channel_mask) | 23:20 | set_image_channel_mask: channel_mask |
| always | 15:8 | coord: GPR (RZ = 255) |
| always | 7:0 | data: GPR (RZ = 255) |
| always | 46:39 | handle: GPR (RZ = 255) |
| always | - | where cache_op = select( e.sm, Global(A64), mem_order, mem_eviction_priority, ) |
| always | 25:24 | set_st_cache_op: cache_op |
| always | 35:33 | set_image_dim: image_dim |

#### SuAtom

| Condition | Bits | Field |
|---|---|---|
| if let CmpExch(cmp_src) = atom_op | 63:48 | **opcode 0xeac0** |
| otherwise | 63:48 | **opcode 0xea60** |
| otherwise | 32:29 | set_atom_op: atom_op |
| always | - | where atom_type = match atom_type { |
| always | 35:33 | set_image_dim: image_dim |
| always | 38:36 | atom_type |
| always | 52 | true |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 27:20 | data: GPR (RZ = 255) |
| always | 15:8 | coord: GPR (RZ = 255) |
| always | 46:39 | handle: GPR (RZ = 255) |

#### Ld

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode match self.access.space { MemSpace::Global(_) => 0xeed0, MemSpace::Local => 0xef40, MemSpace::Shared => 0xef48, }** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | addr: GPR (RZ = 255) |
| always | 43:20 | offset |
| always | - | set_mem_access(access) |
| always | 47:46 | set_ld_cache_op: access.ld_cache_op(e.sm) |

#### Ldc

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xef90** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | offset: GPR (RZ = 255) |
| always | 35:20 | cb.offset |
| always | 40:36 | cb_idx |
| always | 45:44 | mode: Indexed = 0, IndexedLinear = 1, IndexedSegmented = 2, IndexedSegmentedLinear = 3 |
| always | 50:48 | set_mem_type: mem_type |

#### St

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode match self.access.space { MemSpace::Global(_) => 0xeed8, MemSpace::Local => 0xef50, MemSpace::Shared => 0xef58, }** |
| always | 7:0 | data: GPR (RZ = 255) |
| always | 15:8 | addr: GPR (RZ = 255) |
| always | 43:20 | offset |
| always | - | set_mem_access(access) |
| always | 47:46 | set_st_cache_op: access.st_cache_op(e.sm) |

#### Atom

| Condition | Bits | Field |
|---|---|---|
| mem_space is Global(addr_type); if dst.is_none() | 63:48 | **opcode 0xebf8** |
| mem_space is Global(addr_type); if dst.is_none() | 7:0 | data: GPR (RZ = 255) |
| mem_space is Global(addr_type); if dst.is_none() | 22:20 | data_type |
| mem_space is Global(addr_type); if dst.is_none() | 25:23 | set_atom_op: atom_op |
| mem_space is Global(addr_type); else if let CmpExch(cmp_src) = atom_op | 63:48 | **opcode 0xee00** |
| mem_space is Global(addr_type); else if let CmpExch(cmp_src) = atom_op | 7:0 | dst: GPR (RZ = 255) |
| mem_space is Global(addr_type) | 27:20 | data_src: GPR (RZ = 255) |
| mem_space is Global(addr_type) | 49 | data_type |
| mem_space is Global(addr_type) | 51:50 | data_layout |
| mem_space is Global(addr_type) | 55:52 | 15 |
| otherwise | 63:48 | **opcode 0xed00** |
| otherwise | 7:0 | dst: GPR (RZ = 255) |
| otherwise | 27:20 | data: GPR (RZ = 255) |
| otherwise | 51:49 | data_type |
| otherwise | 55:52 | set_atom_op: atom_op |
| always | 15:8 | addr: GPR (RZ = 255) |
| always | 47:28 | addr_offset |
| always | 48 | addr_type: A32 = 0, A64 = 1 |
|  is Shared; if let CmpExch(cmp_src) = atom_op | 63:48 | **opcode 0xee00** |
|  is Shared; if let CmpExch(cmp_src) = atom_op | 27:20 | data: GPR (RZ = 255) |
|  is Shared; if let CmpExch(cmp_src) = atom_op | 55:52 | subop |
|  is Shared; otherwise | 63:48 | **opcode 0xec00** |
|  is Shared; otherwise | 27:20 | data: GPR (RZ = 255) |
|  is Shared; otherwise | 29:28 | data_type |
|  is Shared; otherwise | 55:52 | set_atom_op: atom_op |
|  is Shared | 7:0 | dst: GPR (RZ = 255) |
|  is Shared | 15:8 | addr: GPR (RZ = 255) |
|  is Shared | 51:30 | addr_offset / 4 |

#### AL2P

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xefa0** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | offset: GPR (RZ = 255) |
| always | 30:20 | addr |
| always | 32 | output |
| always | 48:47 | 0 |
| always | 46:44 | unused: predicate dst (PT = 7 when unused) |

#### ALd

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xefd8** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | offset: GPR (RZ = 255) |
| always | 46:39 | vtx: GPR (RZ = 255) |
| always | 29:20 | addr |
| always | 31 | patch |
| always | 32 | output |
| always | 48:47 | comps - 1 |

#### ASt

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xeff0** |
| always | 7:0 | data: GPR (RZ = 255) |
| always | 15:8 | offset: GPR (RZ = 255) |
| always | 46:39 | vtx: GPR (RZ = 255) |
| always | 29:20 | addr |
| always | 31 | patch |
| always | 32 | true |
| always | 48:47 | comps - 1 |

#### Ipa

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xe000** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | 0: GPR (RZ = 255) |
| always | 27:20 | inv_w: GPR (RZ = 255) |
| always | 46:39 | offset: GPR (RZ = 255) |
| always | 37:28 | addr |
| always | 38 | false |
| always | 49:47 | unused: predicate dst (PT = 7 when unused) |
| always | 51 | false |
| always | 53:52 | loc: Default = 0, Centroid = 1, Offset = 2 |
| always | 55:54 | freq: Pass = 0, PassMulW = 1, Constant = 2, State = 3 |

#### CCtl

| Condition | Bits | Field |
|---|---|---|
| mem_space is Global(addr_type) | 63:48 | **opcode 0xef60** |
| mem_space is Global(addr_type) | 51:22 | addr_offset / 4 |
| mem_space is Global(addr_type) | 52 | addr_type: A32 = 0, A64 = 1 |
| mem_space is Shared | 63:48 | **opcode 0xef80** |
| mem_space is Shared | 43:22 | addr_offset / 4 |
| always | 3:0 | op: Qry1 = 0, PF1 = 1, PF1_5 = 2, PF2 = 3, WB = 4, IV = 5, IVAll = 6, RS = 7, RSLB = 7, op = not encodable |
| always | 15:8 | addr: GPR (RZ = 255) |

#### MemBar

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xef98** |
| always | 9:8 | scope: CTA = 0, GPU = 1, System = 2 |

#### Bra

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xe240** |
| always | 43:20 | set_rel_offset: target |
| always | 4:0 | 0xF |

#### SSy

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xe290** |
| always | 43:20 | set_rel_offset: target |
| always | 4:0 | 0xF |

#### Sync

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xf0f8** |
| always | 4:0 | 0xF |

#### Brk

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xe340** |
| always | 4:0 | 0xF |

#### PBk

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xe2a0** |
| always | 43:20 | set_rel_offset: target |
| always | 4:0 | 0xF |

#### Cont

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xe350** |
| always | 4:0 | 0xF |

#### PCnt

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xe2b0** |
| always | 43:20 | set_rel_offset: target |
| always | 4:0 | 0xF |

#### Exit

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xe300** |
| always | 3:0 | 0xf |

#### Bar

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xf0a8** |
| always | 15:8 | Zero: GPR (RZ = 255) |
| always | 36:35 | 0 |
| always | 34:32 | 0 |
| always | 41:39 | True: predicate (PT = 7) |
| always | 42 | True: invert |

#### CS2R

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0x50c8** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 27:20 | idx |

#### Isberd

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xefd0** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | offset: GPR (RZ = 255) |

#### Kill

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xe330** |
| always | 4:0 | 0x0f |

#### Nop

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0x50b0** |
| always | 11:8 | 0xf |

#### PixLd

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xefe8** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 15:8 | 0: GPR (RZ = 255) |
| always | 33:31 | val: CovMask = 1, Covered = 2, Offset = 3, CentroidOffset = 4, MyIndex = 5, other = not encodable |
| always | 47:45 | unused: predicate dst (PT = 7 when unused) |

#### S2R

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0xf0c8** |
| always | 7:0 | dst: GPR (RZ = 255) |
| always | 27:20 | idx |

#### Vote

| Condition | Bits | Field |
|---|---|---|
| always | 63:48 | **opcode 0x50d8** |
| always | 7:0 | ballot: GPR (RZ = 255) |
| always | 47:45 | vote: predicate dst (PT = 7 when unused) |
| always | 41:39 | pred: predicate (PT = 7) |
| always | 42 | pred: invert |
| always | 49:48 | op: All = 0, Any = 1, Eq = 2 |

#### Out

| Condition | Bits | Field |
|---|---|---|
| stream is GPR or RZ | 63:48 | **opcode 0xfbe0** |
| stream is GPR or RZ | 27:20 | stream: GPR (RZ = 255) |
| stream is immediate | 63:48 | **opcode 0xf6e0** |
| stream is immediate | 38:20 | imm32: signed 20-bit immediate, low 19 bits |
| stream is immediate | 56 | immediate sign (bit 19) |
| stream is c[] constant | 63:48 | **opcode 0xebe0** |
| stream is c[] constant | 38:20 | cbuf: c[]: bits 13:0 = byte offset/4, bits 18:14 = buffer index (relative to field start) |
| always | 40:39 | out_type: Emit = 1, Cut = 2, EmitThenCut = 3 |
| always | 15:8 | handle: GPR (RZ = 255) |
| always | 7:0 | dst: GPR (RZ = 255) |

### Helper field encodings

Value tables of the multi-bit fields referred to above by helper name. The bit range is given by the caller.

#### set_float_cmp_op (SM50Encoder)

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

#### set_pred_set_op (SM50Encoder)

Selector `op`:

| Value of selector | Encoding |
|---|---|
| And | 0 |
| Or | 1 |
| Xor | 2 |

| Condition | Bits | Field |
|---|---|---|
| always | range | op: And = 0, Or = 1, Xor = 2 |

#### set_int_cmp_op (SM50Encoder)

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

#### set_tex_dim (SM50Encoder)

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

#### set_tex_lod_mode (SM50Encoder)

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

#### set_tex_ndv (SM50Encoder)

Selector `deriv_mode`:

| Value of selector | Encoding |
|---|---|
| Auto | false |
| NonDivergent | true |
| _ | not encodable |

| Condition | Bits | Field |
|---|---|---|
| always | bit | ndv |

#### set_tex_channel_mask (SM50Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | range | channel_mask.to_bits() |

#### set_mem_type (SM50Encoder)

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

#### set_mem_access (SM50Encoder)

Selector `access.space.addr_type()`:

| Value of selector | Encoding |
|---|---|
| A32 | 0 |
| A64 | 1 |

| Condition | Bits | Field |
|---|---|---|
| always | 45 | access.space.addr_type(): A32 = 0, A64 = 1 |
| always | 50:48 | set_mem_type: access.mem_type |

#### set_ld_cache_op (SM50Encoder)

Selector `op`:

| Value of selector | Encoding |
|---|---|
| CacheAll | 0 |
| CacheGlobal | 1 |
| CacheIncoherent | 2 |
| CacheInvalidate | 3 |
| _ | not encodable |

| Condition | Bits | Field |
|---|---|---|
| always | range | cache_op |

#### set_st_cache_op (SM50Encoder)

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

#### set_image_dim (SM50Encoder)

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

#### set_image_channel_mask (SM50Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | range | channel_mask.to_bits() |

#### set_atom_op (SM50Encoder)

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

#### set_rel_offset (SM50Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | - | where ip = u32::try_from(ip).unwrap() |
| always | - | where ip = i32::try_from(ip).unwrap() |
| always | - | where target_ip = labels.get(label).unwrap() |
| always | - | where target_ip = u32::try_from(target_ip).unwrap() |
| always | - | where target_ip = i32::try_from(target_ip).unwrap() |
| always | - | where rel_offset = target_ip - ip - 8 |
| always | range | rel_offset |

## Codegen encodings (GM107 emitter)

#### Pred (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if predSrc >= 0 | 18:16 | getSrc(predSrc).id |
| if predSrc >= 0 | 19 | cc == CC_NOT_P |
| otherwise | 18:16 | 7 |

#### Insn (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000000 |
| always | 63:32 | word 1 = hi |
| if pred | - | emitPred() |

#### GPR

| Condition | Bits | Value |
|---|---|---|
| always | pos (+8) | val && !val->inFile(FILE_FLAGS) ? val.id : 255 |

#### SYS

| Condition | Bits | Value |
|---|---|---|
| always | - | where id = val ? val.id : -1 |
| id is SV_LANEID | - | id = 0x00 |
| id is SV_VERTEX_COUNT | - | id = 0x10 |
| id is SV_INVOCATION_ID | - | id = 0x11 |
| id is SV_THREAD_KILL | - | id = 0x13 |
| id is SV_INVOCATION_INFO | - | id = 0x1d |
| id is SV_COMBINED_TID | - | id = 0x20 |
| id is SV_TID | - | id = 0x21 + val->reg.data.sv.index |
| id is SV_CTAID | - | id = 0x25 + val->reg.data.sv.index |
| id is SV_LANEMASK_EQ | - | id = 0x38 |
| id is SV_LANEMASK_LT | - | id = 0x39 |
| id is SV_LANEMASK_LE | - | id = 0x3a |
| id is SV_LANEMASK_GT | - | id = 0x3b |
| id is SV_LANEMASK_GE | - | id = 0x3c |
| id is SV_CLOCK | - | id = 0x50 + val->reg.data.sv.index |
| id is default | - | id = 0 |
| always | pos (+8) | id |

#### PRED

| Condition | Bits | Value |
|---|---|---|
| always | pos (+3) | val ? val.id : 7 |

#### ADDR

| Condition | Bits | Value |
|---|---|---|
| if gpr >= 0 | gpr | GPR ref.getIndirect(0) |
| always | off (+len) | v->reg.data.offset >> shr |

#### CBUF

| Condition | Bits | Value |
|---|---|---|
| always | buf (+5) | v->reg.fileIndex |
| if gpr >= 0 | gpr | GPR ref.getIndirect(0) |
| always | off (+16) | s->reg.data.offset >> shr |

#### longIMMD (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | not encodable (emitter fails) |

#### IMMD

| Condition | Bits | Value |
|---|---|---|
| always | - | where val = imm->reg.data.u32 |
| if len == 19; if sType == TYPE_F32 \|\| sType == TYPE_F16 | - | val >>= 12 |
| if len == 19; else if sType == TYPE_F64 | - | val = imm->reg.data.u64 >> 44 |
| if len == 19 | 56 | (val & 0x80000) >> 19 |
| if len == 19 | pos (+len) | (val & 0x7ffff) |
| otherwise | pos (+len) | val |

#### Cond3 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where data = 0 |
| code is CC_FL | - | data = 0x00 |
| code is CC_LTU or CC_LT | - | data = 0x01 |
| code is CC_EQU or CC_EQ | - | data = 0x02 |
| code is CC_LEU or CC_LE | - | data = 0x03 |
| code is CC_GTU or CC_GT | - | data = 0x04 |
| code is CC_NEU or CC_NE | - | data = 0x05 |
| code is CC_GEU or CC_GE | - | data = 0x06 |
| code is CC_TR | - | data = 0x07 |
| always | pos (+3) | data |

#### Cond4 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where data = 0 |
| code is CC_FL | - | data = 0x00 |
| code is CC_LT | - | data = 0x01 |
| code is CC_EQ | - | data = 0x02 |
| code is CC_LE | - | data = 0x03 |
| code is CC_GT | - | data = 0x04 |
| code is CC_NE | - | data = 0x05 |
| code is CC_GE | - | data = 0x06 |
| code is CC_LTU | - | data = 0x09 |
| code is CC_EQU | - | data = 0x0a |
| code is CC_LEU | - | data = 0x0b |
| code is CC_GTU | - | data = 0x0c |
| code is CC_NEU | - | data = 0x0d |
| code is CC_GEU | - | data = 0x0e |
| code is CC_TR | - | data = 0x0f |
| always | pos (+4) | data |

#### O

| Condition | Bits | Value |
|---|---|---|
| always | pos (+1) | src0->reg.file == FILE_SHADER_OUTPUT |

#### P

| Condition | Bits | Value |
|---|---|---|
| always | pos (+1) | perPatch |

#### SAT

| Condition | Bits | Value |
|---|---|---|
| always | pos (+1) | saturate |

#### CC

| Condition | Bits | Value |
|---|---|---|
| always | pos (+1) | flagsDef >= 0 |

#### X

| Condition | Bits | Value |
|---|---|---|
| always | pos (+1) | flagsSrc >= 0 |

#### ABS

| Condition | Bits | Value |
|---|---|---|
| always | pos (+1) | ref.mod.abs() |

#### NEG

| Condition | Bits | Value |
|---|---|---|
| always | pos (+1) | ref.mod.neg() |

#### NEG2

| Condition | Bits | Value |
|---|---|---|
| always | pos (+1) | a.mod.neg() ^ b.mod.neg() |

#### FMZ

| Condition | Bits | Value |
|---|---|---|
| always | pos (+len) | dnz << 1 \| ftz |

#### RND

| Condition | Bits | Value |
|---|---|---|
| always | - | where rm = 0, ri = 0 |
| rnd is ROUND_NI | - | ri = 1 |
| rnd is ROUND_NI or ROUND_N | - | rm = 0 |
| rnd is ROUND_MI | - | ri = 1 |
| rnd is ROUND_MI or ROUND_M | - | rm = 1 |
| rnd is ROUND_PI | - | ri = 1 |
| rnd is ROUND_PI or ROUND_P | - | rm = 2 |
| rnd is ROUND_ZI | - | ri = 1 |
| rnd is ROUND_ZI or ROUND_Z | - | rm = 3 |
| always | rip (+1) | ri |
| always | rmp (+2) | rm |

#### PDIV

| Condition | Bits | Value |
|---|---|---|
| if postFactor > 0 | pos (+3) | 7 - postFactor |
| otherwise | pos (+3) | 0 - postFactor |

#### INV

| Condition | Bits | Value |
|---|---|---|
| always | pos (+1) | !!(ref.mod & Modifier(NV50_IR_MOD_NOT)) |

#### EXIT

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe3000000** |
| always | 0 | emitCond5(0x00, CC_TR) |

#### BRA

| Condition | Bits | Value |
|---|---|---|
| always | - | where gpr = -1 |
| if indirect; if absolute | 63:32 | **opcode word 1 = 0xe2000000** |
| if indirect; otherwise | 63:32 | **opcode word 1 = 0xe2500000** |
| if indirect | - | gpr = 0x08 |
| otherwise; if absolute | 63:32 | **opcode word 1 = 0xe2100000** |
| otherwise; otherwise | 63:32 | **opcode word 1 = 0xe2400000** |
| otherwise | 7 | allWarp |
| always | 6 | limit |
| always | 0 | emitCond5(0x00, CC_TR) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST | - | where pos = target.bb->binPos |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST; if writeIssueDelays && !(pos & 0x1f) | - | pos += 8 |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST; if !absolute | 43:20 | pos - (codeSize + 8) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST; otherwise | 51:20 | pos |
| otherwise | 36 | emitCBUF(0x24, gpr, 20, 16, 0, src0) |
| otherwise | 5 | 1 |

#### CAL

| Condition | Bits | Value |
|---|---|---|
| if absolute | 63:32 | **opcode word 1 = 0xe2200000** (no predicate field) |
| otherwise | 63:32 | **opcode word 1 = 0xe2600000** (no predicate field) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST; if !absolute | 43:20 | target.bb->binPos - (codeSize + 8) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST; otherwise; if builtin | - | where pcAbs = targGM107->getBuiltinOffset(target.builtin) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST; otherwise; if builtin | - | addReloc(RelocEntry::TYPE_BUILTIN, 0, pcAbs, 0xfff00000, 20) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST; otherwise; if builtin | - | addReloc(RelocEntry::TYPE_BUILTIN, 1, pcAbs, 0x000fffff, -12) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST; otherwise; otherwise | 51:20 | target.bb->binPos |
| otherwise | 36 | emitCBUF(0x24, -1, 20, 16, 0, src0) |
| otherwise | 5 | 1 |

#### PCNT

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe2b00000** (no predicate field) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST | 43:20 | target.bb->binPos - (codeSize + 8) |
| otherwise | 36 | emitCBUF(0x24, -1, 20, 16, 0, src0) |
| otherwise | 5 | 1 |

#### CONT

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe3500000** |
| always | 0 | emitCond5(0x00, CC_TR) |

#### PBK

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe2a00000** (no predicate field) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST | 43:20 | target.bb->binPos - (codeSize + 8) |
| otherwise | 36 | emitCBUF(0x24, -1, 20, 16, 0, src0) |
| otherwise | 5 | 1 |

#### BRK

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe3400000** |
| always | 0 | emitCond5(0x00, CC_TR) |

#### PRET

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe2700000** (no predicate field) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST | 43:20 | target.bb->binPos - (codeSize + 8) |
| otherwise | 36 | emitCBUF(0x24, -1, 20, 16, 0, src0) |
| otherwise | 5 | 1 |

#### RET

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe3200000** |
| always | 0 | emitCond5(0x00, CC_TR) |

#### SSY

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe2900000** (no predicate field) |
| if !srcExists(0) \|\| src0.getFile() != FILE_MEMORY_CONST | 43:20 | target.bb->binPos - (codeSize + 8) |
| otherwise | 36 | emitCBUF(0x24, -1, 20, 16, 0, src0) |
| otherwise | 5 | 1 |

#### SYNC

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xf0f80000** |
| always | 0 | emitCond5(0x00, CC_TR) |

#### SAM

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe3700000** (no predicate field) |

#### RAM

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe3800000** (no predicate field) |

#### PSETP

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x50900000** |
| op is OP_AND | 26:24 | 0 |
| op is OP_OR | 26:24 | 1 |
| op is OP_XOR | 26:24 | 2 |
| always | 41:39 | predicate PT (7) |
| always | 32 | emitINV(0x20, src1) |
| always | 31:29 | predicate src1 |
| always | 15 | emitINV(0x0f, src0) |
| always | 14:12 | predicate src0 |
| always | 5:3 | predicate def0 |
| always | 2:0 | predicate PT (7) |

#### MOV

| Condition | Bits | Value |
|---|---|---|
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_GPR; if def0.getFile() == FILE_PREDICATE | 63:32 | **opcode word 1 = 0x5b6a0000** |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_GPR; if def0.getFile() == FILE_PREDICATE | 15:8 | GPR RZ (255) |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_GPR; otherwise | 63:32 | **opcode word 1 = 0x5c980000** |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_GPR | 27:20 | GPR src0 |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c980000** |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src0) |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38980000** |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src0) |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_PREDICATE | 63:32 | **opcode word 1 = 0x50880000** |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_PREDICATE | 14:12 | predicate src0 |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_PREDICATE | 31:29 | predicate PT (7) |
| if src0.getFile() != FILE_IMMEDIATE; src0.getFile() is FILE_PREDICATE | 41:39 | predicate PT (7) |
| if src0.getFile() != FILE_IMMEDIATE; if def0.getFile() != FILE_PREDICATE && src0.getFile() != FILE_PREDICATE | 42:39 | lanes |
| otherwise | 63:32 | **opcode word 1 = 0x01000000** |
| otherwise | 20 | emitIMMD(0x14, 32, src0) |
| otherwise | 15:12 | lanes |
| if def0.getFile() == FILE_PREDICATE | 41:39 | predicate PT (7) |
| if def0.getFile() == FILE_PREDICATE | 5:3 | predicate def0 |
| if def0.getFile() == FILE_PREDICATE | 2:0 | predicate PT (7) |
| otherwise | 7:0 | GPR def0 |

#### S2R

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xf0c80000** |
| always | 20 | emitSYS(0x14, src0) |
| always | 7:0 | GPR def0 |

#### CS2R

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x50c80000** |
| always | 20 | emitSYS(0x14, src0) |
| always | 7:0 | GPR def0 |

#### F2F

| Condition | Bits | Value |
|---|---|---|
| always | - | where rnd = rnd |
| op is OP_FLOOR | - | rnd = ROUND_MI |
| op is OP_CEIL | - | rnd = ROUND_PI |
| op is OP_TRUNC | - | rnd = ROUND_ZI |
| src0.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5ca80000** |
| src0.getFile() is FILE_GPR | 27:20 | GPR src0 |
| src0.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4ca80000** |
| src0.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src0) |
| src0.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38a80000** |
| src0.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src0) |
| always | 50 | (op == OP_SAT) \|\| saturate |
| always | 49 | (op == OP_ABS) \|\| src0.mod.abs() |
| always | 47 | emitCC(0x2f) |
| always | 45 | (op == OP_NEG) \|\| src0.mod.neg() |
| always | 44 | emitFMZ(0x2c, 1) |
| always | 41 | subOp |
| always | 39 | emitRND(0x27, rnd, 0x2a) |
| always | 11:10 | util_logbase2(typeSizeof(sType)) |
| always | 9:8 | util_logbase2(typeSizeof(dType)) |
| always | 7:0 | GPR def0 |

#### F2I

| Condition | Bits | Value |
|---|---|---|
| always | - | where rnd = rnd |
| op is OP_FLOOR | - | rnd = ROUND_M |
| op is OP_CEIL | - | rnd = ROUND_P |
| op is OP_TRUNC | - | rnd = ROUND_Z |
| src0.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5cb00000** |
| src0.getFile() is FILE_GPR | 27:20 | GPR src0 |
| src0.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4cb00000** |
| src0.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src0) |
| src0.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38b00000** |
| src0.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src0) |
| always | 49 | (op == OP_ABS) \|\| src0.mod.abs() |
| always | 47 | emitCC(0x2f) |
| always | 45 | (op == OP_NEG) \|\| src0.mod.neg() |
| always | 44 | emitFMZ(0x2c, 1) |
| always | 39 | emitRND(0x27, rnd, 0x2a) |
| always | 12 | isSignedType(dType) |
| always | 11:10 | util_logbase2(typeSizeof(sType)) |
| always | 9:8 | util_logbase2(typeSizeof(dType)) |
| always | 7:0 | GPR def0 |

#### I2F

| Condition | Bits | Value |
|---|---|---|
| always | - | where rnd = rnd |
| op is OP_FLOOR | - | rnd = ROUND_M |
| op is OP_CEIL | - | rnd = ROUND_P |
| op is OP_TRUNC | - | rnd = ROUND_Z |
| src0.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5cb80000** |
| src0.getFile() is FILE_GPR | 27:20 | GPR src0 |
| src0.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4cb80000** |
| src0.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src0) |
| src0.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38b80000** |
| src0.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src0) |
| always | 49 | (op == OP_ABS) \|\| src0.mod.abs() |
| always | 47 | emitCC(0x2f) |
| always | 45 | (op == OP_NEG) \|\| src0.mod.neg() |
| always | 42:41 | subOp |
| always | 39 | emitRND(0x27, rnd, -1) |
| always | 13 | isSignedType(sType) |
| always | 11:10 | util_logbase2(typeSizeof(sType)) |
| always | 9:8 | util_logbase2(typeSizeof(dType)) |
| always | 7:0 | GPR def0 |

#### I2I

| Condition | Bits | Value |
|---|---|---|
| src0.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5ce00000** |
| src0.getFile() is FILE_GPR | 27:20 | GPR src0 |
| src0.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4ce00000** |
| src0.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src0) |
| src0.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38e00000** |
| src0.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src0) |
| always | 50 | emitSAT(0x32) |
| always | 49 | (op == OP_ABS) \|\| src0.mod.abs() |
| always | 47 | emitCC(0x2f) |
| always | 45 | (op == OP_NEG) \|\| src0.mod.neg() |
| always | 42:41 | subOp |
| always | 13 | isSignedType(sType) |
| always | 12 | isSignedType(dType) |
| always | 11:10 | util_logbase2(typeSizeof(sType)) |
| always | 9:8 | util_logbase2(typeSizeof(dType)) |
| always | 7:0 | GPR def0 |

#### SEL

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5ca00000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4ca00000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38a00000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| always | 42 | emitINV(0x2a, src2) |
| always | 41:39 | predicate src2 |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |
| if subOp >= 1 | - | addInterp(subOp - 1, 0, gm107_selpFlip) |

#### SHFL

| Condition | Bits | Value |
|---|---|---|
| always | - | where type = 0 |
| always | 63:32 | **opcode word 1 = 0xef100000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 5, src1) |
| src1.getFile() is FILE_IMMEDIATE | - | type \|= 1 |
| src2.getFile() is FILE_GPR | 46:39 | GPR src2 |
| src2.getFile() is FILE_IMMEDIATE | 34 | emitIMMD(0x22, 13, src2) |
| src2.getFile() is FILE_IMMEDIATE | - | type \|= 2 |
| if !defExists(1) | 50:48 | predicate PT (7) |
| otherwise | 50:48 | predicate def1 |
| always | 31:30 | subOp |
| always | 29:28 | type |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### DADD

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c700000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c700000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38700000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| always | 49 | emitABS(0x31, src1) |
| always | 48 | emitNEG(0x30, src0) |
| always | 47 | emitCC(0x2f) |
| always | 46 | emitABS(0x2e, src0) |
| always | 45 | emitNEG(0x2d, src1) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### DMUL

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c800000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c800000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38800000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| always | 48 | emitNEG2(0x30, src0, src1) |
| always | 47 | emitCC(0x2f) |
| always | 39 | emitRND(0x27) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### DFMA

| Condition | Bits | Value |
|---|---|---|
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5b700000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4b700000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x36700000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| src2.getFile() is FILE_GPR | 46:39 | GPR src2 |
| src2.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x53700000** |
| src2.getFile() is FILE_MEMORY_CONST | 46:39 | GPR src1 |
| src2.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src2) |
| always | 50 | emitRND(0x32) |
| always | 49 | emitNEG(0x31, src2) |
| always | 48 | emitNEG2(0x30, src0, src1) |
| always | 47 | emitCC(0x2f) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### DMNMX

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c500000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c500000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38500000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| always | 49 | emitABS(0x31, src1) |
| always | 48 | emitNEG(0x30, src0) |
| always | 47 | emitCC(0x2f) |
| always | 46 | emitABS(0x2e, src0) |
| always | 45 | emitNEG(0x2d, src1) |
| always | 42 | op == OP_MAX |
| always | 41:39 | predicate PT (7) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### DSET

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x59000000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x49000000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x32000000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if op != OP_SET; op is OP_SET_AND | 46:45 | 0 |
| if op != OP_SET; op is OP_SET_OR | 46:45 | 1 |
| if op != OP_SET; op is OP_SET_XOR | 46:45 | 2 |
| if op != OP_SET | 41:39 | predicate src2 |
| otherwise | 41:39 | predicate PT (7) |
| always | 54 | emitABS(0x36, src0) |
| always | 53 | emitNEG(0x35, src1) |
| always | 52 | dType == TYPE_F32 |
| always | 48 | emitCond4(0x30, setCond) |
| always | 47 | emitCC(0x2f) |
| always | 44 | emitABS(0x2c, src1) |
| always | 43 | emitNEG(0x2b, src0) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### DSETP

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5b800000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4b800000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x36800000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if op != OP_SET; op is OP_SET_AND | 46:45 | 0 |
| if op != OP_SET; op is OP_SET_OR | 46:45 | 1 |
| if op != OP_SET; op is OP_SET_XOR | 46:45 | 2 |
| if op != OP_SET | 41:39 | predicate src2 |
| otherwise | 41:39 | predicate PT (7) |
| always | 48 | emitCond4(0x30, setCond) |
| always | 44 | emitABS(0x2c, src1) |
| always | 43 | emitNEG(0x2b, src0) |
| always | 15:8 | GPR src0 |
| always | 7 | emitABS(0x07, src0) |
| always | 6 | emitNEG(0x06, src1) |
| always | 5:3 | predicate def0 |
| if defExists(1) | 2:0 | predicate def1 |
| otherwise | 2:0 | predicate PT (7) |

#### FADD

| Condition | Bits | Value |
|---|---|---|
| if !longIMMD(src1); src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c580000** |
| if !longIMMD(src1); src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| if !longIMMD(src1); src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c580000** |
| if !longIMMD(src1); src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| if !longIMMD(src1); src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38580000** |
| if !longIMMD(src1); src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if !longIMMD(src1) | 50 | emitSAT(0x32) |
| if !longIMMD(src1) | 49 | emitABS(0x31, src1) |
| if !longIMMD(src1) | 48 | emitNEG(0x30, src0) |
| if !longIMMD(src1) | 47 | emitCC(0x2f) |
| if !longIMMD(src1) | 46 | emitABS(0x2e, src0) |
| if !longIMMD(src1) | 45 | emitNEG(0x2d, src1) |
| if !longIMMD(src1) | 44 | emitFMZ(0x2c, 1) |
| otherwise | 63:32 | **opcode word 1 = 0x08000000** |
| otherwise | 57 | emitABS(0x39, src1) |
| otherwise | 56 | emitNEG(0x38, src0) |
| otherwise | 55 | emitFMZ(0x37, 1) |
| otherwise | 54 | emitABS(0x36, src0) |
| otherwise | 53 | emitNEG(0x35, src1) |
| otherwise | 52 | emitCC(0x34) |
| otherwise | 20 | emitIMMD(0x14, 32, src1) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### FMUL

| Condition | Bits | Value |
|---|---|---|
| if !longIMMD(src1); src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c680000** |
| if !longIMMD(src1); src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| if !longIMMD(src1); src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c680000** |
| if !longIMMD(src1); src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| if !longIMMD(src1); src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38680000** |
| if !longIMMD(src1); src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if !longIMMD(src1) | 50 | emitSAT(0x32) |
| if !longIMMD(src1) | 48 | emitNEG2(0x30, src0, src1) |
| if !longIMMD(src1) | 47 | emitCC(0x2f) |
| if !longIMMD(src1) | 44 | emitFMZ(0x2c, 2) |
| if !longIMMD(src1) | 41 | emitPDIV(0x29) |
| if !longIMMD(src1) | 39 | emitRND(0x27) |
| otherwise | 63:32 | **opcode word 1 = 0x1e000000** |
| otherwise | 55 | emitSAT(0x37) |
| otherwise | 53 | emitFMZ(0x35, 2) |
| otherwise | 52 | emitCC(0x34) |
| otherwise | 20 | emitIMMD(0x14, 32, src1) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### FFMA

| Condition | Bits | Value |
|---|---|---|
| always | - | where isLongIMMD = false |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x59800000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x49800000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE; if longIMMD(src1) | - | isLongIMMD = true |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE; if longIMMD(src1) | 63:32 | **opcode word 1 = 0x0c000000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE; if longIMMD(src1) | 20 | emitIMMD(0x14, 32, src1) |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE; otherwise | 63:32 | **opcode word 1 = 0x32800000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE; otherwise | 20 | emitIMMD(0x14, 19, src1) |
| src2.getFile() is FILE_GPR; if !isLongIMMD | 46:39 | GPR src2 |
| src2.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x51800000** |
| src2.getFile() is FILE_MEMORY_CONST | 46:39 | GPR src1 |
| src2.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src2) |
| if isLongIMMD | 57 | emitNEG(0x39, src2) |
| if isLongIMMD | 56 | emitNEG2(0x38, src0, src1) |
| if isLongIMMD | 55 | emitSAT(0x37) |
| if isLongIMMD | 52 | emitCC(0x34) |
| otherwise | 51 | emitRND(0x33) |
| otherwise | 50 | emitSAT(0x32) |
| otherwise | 49 | emitNEG(0x31, src2) |
| otherwise | 48 | emitNEG2(0x30, src0, src1) |
| otherwise | 47 | emitCC(0x2f) |
| always | 53 | emitFMZ(0x35, 2) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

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
| always | 63:32 | **opcode word 1 = 0x50800000** |
| always | 50 | emitSAT(0x32) |
| always | 48 | emitNEG(0x30, src0) |
| always | 46 | emitABS(0x2e, src0) |
| always | 23:20 | mufu |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### FMNMX

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c600000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c600000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38600000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| always | 42 | op == OP_MAX |
| always | 41:39 | predicate PT (7) |
| always | 49 | emitABS(0x31, src1) |
| always | 48 | emitNEG(0x30, src0) |
| always | 47 | emitCC(0x2f) |
| always | 46 | emitABS(0x2e, src0) |
| always | 45 | emitNEG(0x2d, src1) |
| always | 44 | emitFMZ(0x2c, 1) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### RRO

| Condition | Bits | Value |
|---|---|---|
| src0.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c900000** |
| src0.getFile() is FILE_GPR | 27:20 | GPR src0 |
| src0.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c900000** |
| src0.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src0) |
| src0.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38900000** |
| src0.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src0) |
| always | 49 | emitABS(0x31, src0) |
| always | 45 | emitNEG(0x2d, src0) |
| always | 39 | op == OP_PREEX2 |
| always | 7:0 | GPR def0 |

#### FCMP

| Condition | Bits | Value |
|---|---|---|
| always | - | where cc = setCond |
| if src2.mod.neg() | - | cc = reverseCondCode(cc) |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5ba00000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4ba00000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x36a00000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| src2.getFile() is FILE_GPR | 46:39 | GPR src2 |
| src2.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x53a00000** |
| src2.getFile() is FILE_MEMORY_CONST | 46:39 | GPR src1 |
| src2.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src2) |
| always | 48 | emitCond4(0x30, cc) |
| always | 47 | emitFMZ(0x2f, 1) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### FSET

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x58000000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x48000000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x30000000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if op != OP_SET; op is OP_SET_AND | 46:45 | 0 |
| if op != OP_SET; op is OP_SET_OR | 46:45 | 1 |
| if op != OP_SET; op is OP_SET_XOR | 46:45 | 2 |
| if op != OP_SET | 41:39 | predicate src2 |
| otherwise | 41:39 | predicate PT (7) |
| always | 55 | emitFMZ(0x37, 1) |
| always | 54 | emitABS(0x36, src0) |
| always | 53 | emitNEG(0x35, src1) |
| always | 52 | dType == TYPE_F32 |
| always | 48 | emitCond4(0x30, setCond) |
| always | 47 | emitCC(0x2f) |
| always | 44 | emitABS(0x2c, src1) |
| always | 43 | emitNEG(0x2b, src0) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### FSETP

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5bb00000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4bb00000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x36b00000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if op != OP_SET; op is OP_SET_AND | 46:45 | 0 |
| if op != OP_SET; op is OP_SET_OR | 46:45 | 1 |
| if op != OP_SET; op is OP_SET_XOR | 46:45 | 2 |
| if op != OP_SET | 41:39 | predicate src2 |
| otherwise | 41:39 | predicate PT (7) |
| always | 48 | emitCond4(0x30, setCond) |
| always | 47 | emitFMZ(0x2f, 1) |
| always | 44 | emitABS(0x2c, src1) |
| always | 43 | emitNEG(0x2b, src0) |
| always | 15:8 | GPR src0 |
| always | 7 | emitABS(0x07, src0) |
| always | 6 | emitNEG(0x06, src1) |
| always | 5:3 | predicate def0 |
| if defExists(1) | 2:0 | predicate def1 |
| otherwise | 2:0 | predicate PT (7) |

#### FSWZADD

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x50f80000** |
| always | 47 | emitCC(0x2f) |
| always | 44 | emitFMZ(0x2c, 1) |
| always | 39 | emitRND(0x27) |
| always | 38 | lanes |
| always | 35:28 | subOp |
| if predSrc != 1 | 27:20 | GPR src1 |
| otherwise | 27:20 | GPR RZ (255) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### LOP

| Condition | Bits | Value |
|---|---|---|
| always | - | where lop = 0 |
| op is OP_AND | - | lop = 0 |
| op is OP_OR | - | lop = 1 |
| op is OP_XOR | - | lop = 2 |
| if !longIMMD(src1); src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c400000** |
| if !longIMMD(src1); src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| if !longIMMD(src1); src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c400000** |
| if !longIMMD(src1); src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| if !longIMMD(src1); src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38400000** |
| if !longIMMD(src1); src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if !longIMMD(src1) | 50:48 | predicate PT (7) |
| if !longIMMD(src1) | 47 | emitCC(0x2f) |
| if !longIMMD(src1) | 43 | emitX(0x2b) |
| if !longIMMD(src1) | 42:41 | lop |
| if !longIMMD(src1) | 40 | emitINV(0x28, src1) |
| if !longIMMD(src1) | 39 | emitINV(0x27, src0) |
| otherwise | 63:32 | **opcode word 1 = 0x04000000** |
| otherwise | 57 | emitX(0x39) |
| otherwise | 56 | emitINV(0x38, src1) |
| otherwise | 55 | emitINV(0x37, src0) |
| otherwise | 54:53 | lop |
| otherwise | 52 | emitCC(0x34) |
| otherwise | 20 | emitIMMD(0x14, 32, src1) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### NOT

| Condition | Bits | Value |
|---|---|---|
| if !longIMMD(src0); src0.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c400700** |
| if !longIMMD(src0); src0.getFile() is FILE_GPR | 27:20 | GPR src0 |
| if !longIMMD(src0); src0.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c400700** |
| if !longIMMD(src0); src0.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src0) |
| if !longIMMD(src0); src0.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38400700** |
| if !longIMMD(src0); src0.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src0) |
| if !longIMMD(src0) | 50:48 | predicate PT (7) |
| otherwise | 63:32 | **opcode word 1 = 0x05600000** |
| otherwise | 20 | emitIMMD(0x14, 32, src1) |
| always | 15:8 | GPR RZ (255) |
| always | 7:0 | GPR def0 |

#### IADD

| Condition | Bits | Value |
|---|---|---|
| if !longIMMD(src1); src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c100000** |
| if !longIMMD(src1); src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| if !longIMMD(src1); src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c100000** |
| if !longIMMD(src1); src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| if !longIMMD(src1); src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38100000** |
| if !longIMMD(src1); src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if !longIMMD(src1) | 50 | emitSAT(0x32) |
| if !longIMMD(src1) | 49 | emitNEG(0x31, src0) |
| if !longIMMD(src1) | 48 | emitNEG(0x30, src1) |
| if !longIMMD(src1) | 47 | emitCC(0x2f) |
| if !longIMMD(src1) | 43 | emitX(0x2b) |
| otherwise | 63:32 | **opcode word 1 = 0x1c000000** |
| otherwise | 56 | emitNEG(0x38, src0) |
| otherwise | 54 | emitSAT(0x36) |
| otherwise | 53 | emitX(0x35) |
| otherwise | 52 | emitCC(0x34) |
| otherwise | 20 | emitIMMD(0x14, 32, src1) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### IMUL

| Condition | Bits | Value |
|---|---|---|
| if !longIMMD(src1); src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c380000** |
| if !longIMMD(src1); src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| if !longIMMD(src1); src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c380000** |
| if !longIMMD(src1); src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| if !longIMMD(src1); src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38380000** |
| if !longIMMD(src1); src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if !longIMMD(src1) | 47 | emitCC(0x2f) |
| if !longIMMD(src1) | 41 | isSignedType(sType) |
| if !longIMMD(src1) | 40 | isSignedType(dType) |
| if !longIMMD(src1) | 39 | subOp == MUL_HIGH |
| otherwise | 63:32 | **opcode word 1 = 0x1f000000** |
| otherwise | 55 | isSignedType(sType) |
| otherwise | 54 | isSignedType(dType) |
| otherwise | 53 | subOp == MUL_HIGH |
| otherwise | 52 | emitCC(0x34) |
| otherwise | 20 | emitIMMD(0x14, 32, src1) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### IMAD

| Condition | Bits | Value |
|---|---|---|
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5a000000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4a000000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x34000000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| src2.getFile() is FILE_GPR | 46:39 | GPR src2 |
| src2.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x52000000** |
| src2.getFile() is FILE_MEMORY_CONST | 46:39 | GPR src1 |
| src2.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src2) |
| always | 54 | subOp == MUL_HIGH |
| always | 53 | isSignedType(sType) |
| always | 52 | emitNEG(0x34, src2) |
| always | 51 | emitNEG2(0x33, src0, src1) |
| always | 50 | emitSAT(0x32) |
| always | 49 | emitX(0x31) |
| always | 48 | isSignedType(dType) |
| always | 47 | emitCC(0x2f) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### ISCADD

| Condition | Bits | Value |
|---|---|---|
| src2.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c180000** |
| src2.getFile() is FILE_GPR | 27:20 | GPR src2 |
| src2.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c180000** |
| src2.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src2) |
| src2.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38180000** |
| src2.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src2) |
| always | 49 | emitNEG(0x31, src0) |
| always | 48 | emitNEG(0x30, src2) |
| always | 47 | emitCC(0x2f) |
| always | 39 | emitIMMD(0x27, 5, src1) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### XMAD

| Condition | Bits | Value |
|---|---|---|
| always | - | where constbuf = false |
| always | - | where psl_mrg = true |
| always | - | where immediate = false |
| if src2.getFile() == FILE_MEMORY_CONST | - | constbuf = true |
| if src2.getFile() == FILE_MEMORY_CONST | - | psl_mrg = false |
| if src2.getFile() == FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x51000000** |
| if src2.getFile() == FILE_MEMORY_CONST | 46:39 | GPR src1 |
| if src2.getFile() == FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src2) |
| else if src1.getFile() == FILE_MEMORY_CONST | - | constbuf = true |
| else if src1.getFile() == FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4e000000** |
| else if src1.getFile() == FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| else if src1.getFile() == FILE_MEMORY_CONST | 46:39 | GPR src2 |
| else if src1.getFile() == FILE_IMMEDIATE | - | immediate = true |
| else if src1.getFile() == FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x36000000** |
| else if src1.getFile() == FILE_IMMEDIATE | 20 | emitIMMD(0x14, 16, src1) |
| else if src1.getFile() == FILE_IMMEDIATE | 46:39 | GPR src2 |
| otherwise | 63:32 | **opcode word 1 = 0x5b000000** |
| otherwise | 27:20 | GPR src1 |
| otherwise | 46:39 | GPR src2 |
| if psl_mrg | constbuf ? 0x37 : 0x24 (+2) | subOp & 0x3 |
| always | - | where cmode = (subOp & XMAD_CMODE_MASK) |
| always | - | cmode >>= XMAD_CMODE_SHIFT |
| always | 0x32 (+constbuf ? 2 : 3) | cmode |
| always | constbuf ? 0x36 : 0x26 | emitX(constbuf ? 0x36 : 0x26) |
| always | 47 | emitCC(0x2f) |
| always | 7:0 | GPR def0 |
| always | 15:8 | GPR src0 |
| if isSignedType(sType) | - | where h1s = subOp & XMAD_H1_MASK |
| if isSignedType(sType) | 49:48 | h1s >> XMAD_H1_SHIFT |
| always | 53 | subOp & XMAD_H1(0) ? 1 : 0 |
| if !immediate | - | where h1 = subOp & XMAD_H1(1) |
| if !immediate | constbuf ? 0x34 : 0x23 (+1) | h1 |

#### IMNMX

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c200000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c200000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38200000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| always | 48 | isSignedType(dType) |
| always | 47 | emitCC(0x2f) |
| always | 44:43 | subOp |
| always | 42 | op == OP_MAX |
| always | 41:39 | predicate PT (7) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### ICMP

| Condition | Bits | Value |
|---|---|---|
| always | - | where cc = setCond |
| if src2.mod.neg() | - | cc = reverseCondCode(cc) |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5b400000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4b400000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x36400000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| src2.getFile() is FILE_GPR | 46:39 | GPR src2 |
| src2.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x53400000** |
| src2.getFile() is FILE_MEMORY_CONST | 46:39 | GPR src1 |
| src2.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src2) |
| always | 49 | emitCond3(0x31, cc) |
| always | 48 | isSignedType(sType) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### ISET

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5b500000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4b500000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x36500000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if op != OP_SET; op is OP_SET_AND | 46:45 | 0 |
| if op != OP_SET; op is OP_SET_OR | 46:45 | 1 |
| if op != OP_SET; op is OP_SET_XOR | 46:45 | 2 |
| if op != OP_SET | 41:39 | predicate src2 |
| otherwise | 41:39 | predicate PT (7) |
| always | 49 | emitCond3(0x31, setCond) |
| always | 48 | isSignedType(sType) |
| always | 47 | emitCC(0x2f) |
| always | 44 | dType == TYPE_F32 |
| always | 43 | emitX(0x2b) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### ISETP

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5b600000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4b600000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x36600000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| if op != OP_SET; op is OP_SET_AND | 46:45 | 0 |
| if op != OP_SET; op is OP_SET_OR | 46:45 | 1 |
| if op != OP_SET; op is OP_SET_XOR | 46:45 | 2 |
| if op != OP_SET | 41:39 | predicate src2 |
| otherwise | 41:39 | predicate PT (7) |
| always | 49 | emitCond3(0x31, setCond) |
| always | 48 | isSignedType(sType) |
| always | 43 | emitX(0x2b) |
| always | 15:8 | GPR src0 |
| always | 5:3 | predicate def0 |
| if defExists(1) | 2:0 | predicate def1 |
| otherwise | 2:0 | predicate PT (7) |

#### SHL

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c480000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c480000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38480000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| always | 47 | emitCC(0x2f) |
| always | 43 | emitX(0x2b) |
| always | 39 | subOp == SHIFT_WRAP |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### SHR

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c280000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c280000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38280000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| always | 48 | isSignedType(dType) |
| always | 47 | emitCC(0x2f) |
| always | 44 | emitX(0x2c) |
| always | 39 | subOp == SHIFT_WRAP |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### SHF

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = op == OP_SHL ? 0x5bf80000 : 0x5cf80000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = op == OP_SHL ? 0x36f80000 : 0x38f80000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| sType is TYPE_U64 | - | type = 2 |
| sType is TYPE_S64 | - | type = 3 |
| sType is default | - | type = 0 |
| always | 50 | !!(subOp & SHIFT_WRAP) |
| always | 49 | emitX(0x31) |
| always | 48 | !!(subOp & SHIFT_HIGH) |
| always | 47 | emitCC(0x2f) |
| always | 46:39 | GPR src2 |
| always | 38:37 | type |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### POPC

| Condition | Bits | Value |
|---|---|---|
| src0.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c080000** |
| src0.getFile() is FILE_GPR | 27:20 | GPR src0 |
| src0.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c080000** |
| src0.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src0) |
| src0.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38080000** |
| src0.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src0) |
| always | 40 | emitINV(0x28, src0) |
| always | 7:0 | GPR def0 |

#### BFI

| Condition | Bits | Value |
|---|---|---|
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5bf00000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4bf00000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x36f00000** |
| src2.getFile() is FILE_GPR; src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| src2.getFile() is FILE_GPR | 46:39 | GPR src2 |
| src2.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x53f00000** |
| src2.getFile() is FILE_MEMORY_CONST | 46:39 | GPR src1 |
| src2.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src2) |
| always | 47 | emitCC(0x2f) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### BFE

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c000000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c000000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38000000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| always | 48 | isSignedType(dType) |
| always | 47 | emitCC(0x2f) |
| always | 40 | subOp == EXTBF_REV |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### FLO

| Condition | Bits | Value |
|---|---|---|
| src0.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5c300000** |
| src0.getFile() is FILE_GPR | 27:20 | GPR src0 |
| src0.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4c300000** |
| src0.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src0) |
| src0.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x38300000** |
| src0.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src0) |
| always | 48 | isSignedType(dType) |
| always | 47 | emitCC(0x2f) |
| always | 41 | subOp == BFIND_SAMT |
| always | 40 | emitINV(0x28, src0) |
| always | 7:0 | GPR def0 |

#### PRMT

| Condition | Bits | Value |
|---|---|---|
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0x5bc00000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0x4bc00000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0x36c00000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| always | 50:48 | subOp |
| always | 46:39 | GPR src2 |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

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

#### LDSTc (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where mode = 0 |
| cache is CACHE_CA | - | mode = 0 |
| cache is CACHE_CG | - | mode = 1 |
| cache is CACHE_CS | - | mode = 2 |
| cache is CACHE_CV | - | mode = 3 |
| always | pos (+2) | mode |

#### LDC

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xef900000** |
| always | - | emitLDSTs(0x30, dType) |
| always | 45:44 | subOp |
| always | 36 | emitCBUF(0x24, 0x08, 0x14, 16, 0, src0) |
| always | 7:0 | GPR def0 |

#### LDL

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xef400000** |
| always | - | emitLDSTs(0x30, dType) |
| always | - | emitLDSTc(0x2c) |
| always | 8 | emitADDR(0x08, 0x14, 24, 0, src0) |
| always | 7:0 | GPR def0 |

#### LDS

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xef480000** |
| always | - | emitLDSTs(0x30, dType) |
| always | 8 | emitADDR(0x08, 0x14, 24, 0, src0) |
| always | 7:0 | GPR def0 |

#### LD

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x80000000** |
| always | 60:58 | predicate PT (7) |
| always | - | emitLDSTc(0x38) |
| always | - | emitLDSTs(0x35, dType) |
| always | 52 | src0.getIndirect(0)->getSize() == 8 |
| always | 8 | emitADDR(0x08, 0x14, 32, 0, src0) |
| always | 7:0 | GPR def0 |

#### STL

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xef500000** |
| always | - | emitLDSTs(0x30, dType) |
| always | - | emitLDSTc(0x2c) |
| always | 8 | emitADDR(0x08, 0x14, 24, 0, src0) |
| always | 7:0 | GPR src1 |

#### STS

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xef580000** |
| always | - | emitLDSTs(0x30, dType) |
| always | 8 | emitADDR(0x08, 0x14, 24, 0, src0) |
| always | 7:0 | GPR src1 |

#### ST

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xa0000000** |
| always | 60:58 | predicate PT (7) |
| always | - | emitLDSTc(0x38) |
| always | - | emitLDSTs(0x35, dType) |
| always | 52 | src0.getIndirect(0)->getSize() == 8 |
| always | 8 | emitADDR(0x08, 0x14, 32, 0, src0) |
| always | 7:0 | GPR src1 |

#### ALD

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xefd80000** |
| always | 48:47 | (def0->reg.size / 4) - 1 |
| always | 46:39 | GPR src0.getIndirect(1) |
| always | 32 | emitO(0x20) |
| always | 31 | emitP(0x1f) |
| always | 8 | emitADDR(0x08, 20, 10, 0, src0) |
| always | 7:0 | GPR def0 |

#### AST

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xeff00000** |
| always | 48:47 | (typeSizeof(dType) / 4) - 1 |
| always | 46:39 | GPR src0.getIndirect(1) |
| always | 31 | emitP(0x1f) |
| always | 8 | emitADDR(0x08, 20, 10, 0, src0) |
| always | 7:0 | GPR src1 |

#### ISBERD

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xefd00000** |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### AL2P

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xefa00000** |
| always | 48:47 | (def0->reg.size / 4) - 1 |
| always | 46:44 | predicate PT (7) |
| always | 32 | emitO(0x20) |
| always | 30:20 | src0.get()->reg.data.offset |
| always | 15:8 | GPR src0.getIndirect(0) |
| always | 7:0 | GPR def0 |

#### IPA

| Condition | Bits | Value |
|---|---|---|
| always | - | where ipam = 0, ipas = 0 |
| getInterpMode() is NV50_IR_INTERP_LINEAR | - | ipam = 0 |
| getInterpMode() is NV50_IR_INTERP_PERSPECTIVE | - | ipam = 1 |
| getInterpMode() is NV50_IR_INTERP_FLAT | - | ipam = 2 |
| getInterpMode() is NV50_IR_INTERP_SC | - | ipam = 3 |
| getSampleMode() is NV50_IR_INTERP_DEFAULT | - | ipas = 0 |
| getSampleMode() is NV50_IR_INTERP_CENTROID | - | ipas = 1 |
| getSampleMode() is NV50_IR_INTERP_OFFSET | - | ipas = 2 |
| always | 63:32 | **opcode word 1 = 0xe0000000** |
| always | 55:54 | ipam |
| always | 53:52 | ipas |
| always | 51 | emitSAT(0x33) |
| always | 49:47 | 7 |
| always | 8 | emitADDR(0x08, 0x1c, 10, 0, src0) |
| if (code[0] & 0x0000ff00) != 0x0000ff00 | 38 | set (word 1 \|= 0x00000040) |
| always | 7:0 | GPR def0 |
| if op == OP_PINTERP | 27:20 | GPR src1 |
| if op == OP_PINTERP; if getSampleMode() == NV50_IR_INTERP_OFFSET | 46:39 | GPR src2 |
| if op == OP_PINTERP | - | addInterp(ipa, src1.id, gm107_interpApply) |
| otherwise; if getSampleMode() == NV50_IR_INTERP_OFFSET | 46:39 | GPR src1 |
| otherwise | 27:20 | GPR RZ (255) |
| otherwise | - | addInterp(ipa, 0xff, gm107_interpApply) |
| if getSampleMode() != NV50_IR_INTERP_OFFSET | 46:39 | GPR RZ (255) |

#### ATOM

| Condition | Bits | Value |
|---|---|---|
| if subOp == ATOM_CAS; dType is TYPE_U32 | - | dType = 0 |
| if subOp == ATOM_CAS; dType is TYPE_U64 | - | dType = 1 |
| if subOp == ATOM_CAS; dType is default | - | dType = 0 |
| if subOp == ATOM_CAS | - | subOp = 15 |
| if subOp == ATOM_CAS | 63:32 | **opcode word 1 = 0xee000000** |
| otherwise; dType is TYPE_U32 | - | dType = 0 |
| otherwise; dType is TYPE_S32 | - | dType = 1 |
| otherwise; dType is TYPE_U64 | - | dType = 2 |
| otherwise; dType is TYPE_F32 | - | dType = 3 |
| otherwise; dType is TYPE_B128 | - | dType = 4 |
| otherwise; dType is TYPE_S64 | - | dType = 5 |
| otherwise; dType is default | - | dType = 0 |
| otherwise; if subOp == ATOM_EXCH | - | subOp = 8 |
| otherwise; otherwise | - | subOp = subOp |
| otherwise | 63:32 | **opcode word 1 = 0xed000000** |
| always | 55:52 | subOp |
| always | 51:49 | dType |
| always | 48 | src0.getIndirect(0)->getSize() == 8 |
| always | 27:20 | GPR src1 |
| always | 8 | emitADDR(0x08, 0x1c, 20, 0, src0) |
| always | 7:0 | GPR def0 |

#### ATOMS

| Condition | Bits | Value |
|---|---|---|
| if subOp == ATOM_CAS; dType is TYPE_U32 | - | dType = 0 |
| if subOp == ATOM_CAS; dType is TYPE_U64 | - | dType = 1 |
| if subOp == ATOM_CAS; dType is default | - | dType = 0 |
| if subOp == ATOM_CAS | - | subOp = 4 |
| if subOp == ATOM_CAS | 63:32 | **opcode word 1 = 0xee000000** |
| if subOp == ATOM_CAS | 52 | dType |
| otherwise; dType is TYPE_U32 | - | dType = 0 |
| otherwise; dType is TYPE_S32 | - | dType = 1 |
| otherwise; dType is TYPE_U64 | - | dType = 2 |
| otherwise; dType is TYPE_S64 | - | dType = 3 |
| otherwise; dType is default | - | dType = 0 |
| otherwise; if subOp == ATOM_EXCH | - | subOp = 8 |
| otherwise; otherwise | - | subOp = subOp |
| otherwise | 63:32 | **opcode word 1 = 0xec000000** |
| otherwise | 30:28 | dType |
| always | 55:52 | subOp |
| always | 27:20 | GPR src1 |
| always | 8 | emitADDR(0x08, 0x1e, 22, 2, src0) |
| always | 7:0 | GPR def0 |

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
| always | 63:32 | **opcode word 1 = 0xebf80000** |
| always | 48 | src0.getIndirect(0)->getSize() == 8 |
| always | 25:23 | subOp |
| always | 22:20 | dType |
| always | 8 | emitADDR(0x08, 0x1c, 20, 0, src0) |
| always | 7:0 | GPR src1 |

#### CCTL

| Condition | Bits | Value |
|---|---|---|
| if src0.getFile() == FILE_MEMORY_GLOBAL | 63:32 | **opcode word 1 = 0xef600000** |
| if src0.getFile() == FILE_MEMORY_GLOBAL | - | width = 30 |
| otherwise | 63:32 | **opcode word 1 = 0xef800000** |
| otherwise | - | width = 22 |
| always | 52 | src0.getIndirect(0)->getSize() == 8 |
| always | 8 | emitADDR(0x08, 0x16, width, 2, src0) |
| always | 3:0 | subOp |

#### PIXLD

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xefe80000** |
| always | 47:45 | predicate PT (7) |
| always | 33:31 | subOp |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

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
| if tex.rIndirectSrc >= 0 | 63:32 | **opcode word 1 = 0xdeb80000** |
| if tex.rIndirectSrc >= 0 | 38:37 | lodm |
| if tex.rIndirectSrc >= 0 | 36 | tex.useOffsets == 1 |
| otherwise | 63:32 | **opcode word 1 = 0xc0380000** |
| otherwise | 56:55 | lodm |
| otherwise | 54 | tex.useOffsets == 1 |
| otherwise | 48:36 | tex.r |
| always | 50 | tex.target.isShadow() |
| always | 49 | tex.liveOnly |
| always | 35 | tex.derivAll |
| always | 34:31 | tex.mask |
| always | 30:29 | tex.target.isCube() ? 3 : tex.target.getDim() - 1 |
| always | 28 | tex.target.isArray() |
| always | - | emitTEXs(0x14) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### TEXS

| Condition | Bits | Value |
|---|---|---|
| op is OP_TEX or OP_TXL | 63:32 | **opcode word 1 = 0xd8000000** |
| op is OP_TEX or OP_TXL | 56:53 | getTEXSTarget(insn) |
| op is OP_TEX or OP_TXL | 52:50 | getTEXSMask(tex.mask) |
| op is OP_TXF | 63:32 | **opcode word 1 = 0xda000000** |
| op is OP_TXF | 56:53 | getTLDSTarget(insn) |
| op is OP_TXF | 52:50 | getTEXSMask(tex.mask) |
| op is OP_TXG | 63:32 | **opcode word 1 = 0xdf000000** |
| op is OP_TXG | 53:52 | tex.gatherComp |
| op is OP_TXG | 51 | tex.useOffsets == 1 |
| op is OP_TXG | 50 | tex.target.isShadow() |
| op is default | - | UNREACHABLE("unknown op in emitTEXS()") |
| always | 49 | tex.liveOnly |
| always | 48:36 | tex.r |
| if defExists(1) | 35:28 | GPR def1 |
| otherwise | 35:28 | GPR RZ (255) |
| if srcExists(1) | 27:20 | GPR src1 |
| otherwise | 27:20 | GPR RZ (255) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### TLD

| Condition | Bits | Value |
|---|---|---|
| if tex.rIndirectSrc >= 0 | 63:32 | **opcode word 1 = 0xdd380000** |
| otherwise | 63:32 | **opcode word 1 = 0xdc380000** |
| otherwise | 48:36 | tex.r |
| always | 55 | tex.levelZero == 0 |
| always | 50 | tex.target.isMS() |
| always | 49 | tex.liveOnly |
| always | 35 | tex.useOffsets == 1 |
| always | 34:31 | tex.mask |
| always | 30:29 | tex.target.isCube() ? 3 : tex.target.getDim() - 1 |
| always | 28 | tex.target.isArray() |
| always | - | emitTEXs(0x14) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### TLD4

| Condition | Bits | Value |
|---|---|---|
| if tex.rIndirectSrc >= 0 | 63:32 | **opcode word 1 = 0xdef80000** |
| if tex.rIndirectSrc >= 0 | 39:38 | tex.gatherComp |
| if tex.rIndirectSrc >= 0 | 38:37 | tex.useOffsets == 4 |
| if tex.rIndirectSrc >= 0 | 37:36 | tex.useOffsets == 1 |
| otherwise | 63:32 | **opcode word 1 = 0xc8380000** |
| otherwise | 57:56 | tex.gatherComp |
| otherwise | 56:55 | tex.useOffsets == 4 |
| otherwise | 55:54 | tex.useOffsets == 1 |
| otherwise | 48:36 | tex.r |
| always | 50 | tex.target.isShadow() |
| always | 49 | tex.liveOnly |
| always | 35 | tex.derivAll |
| always | 34:31 | tex.mask |
| always | 30:29 | tex.target.isCube() ? 3 : tex.target.getDim() - 1 |
| always | 28 | tex.target.isArray() |
| always | - | emitTEXs(0x14) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### TXD

| Condition | Bits | Value |
|---|---|---|
| if tex.rIndirectSrc >= 0 | 63:32 | **opcode word 1 = 0xde780000** |
| otherwise | 63:32 | **opcode word 1 = 0xde380000** |
| otherwise | 48:36 | tex.r |
| always | 49 | tex.liveOnly |
| always | 35 | tex.useOffsets == 1 |
| always | 34:31 | tex.mask |
| always | 30:29 | tex.target.isCube() ? 3 : tex.target.getDim() - 1 |
| always | 28 | tex.target.isArray() |
| always | - | emitTEXs(0x14) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### TMML

| Condition | Bits | Value |
|---|---|---|
| if tex.rIndirectSrc >= 0 | 63:32 | **opcode word 1 = 0xdf600000** |
| otherwise | 63:32 | **opcode word 1 = 0xdf580000** |
| otherwise | 48:36 | tex.r |
| always | 49 | tex.liveOnly |
| always | 35 | tex.derivAll |
| always | 34:31 | tex.mask |
| always | 30:29 | tex.target.isCube() ? 3 : tex.target.getDim() - 1 |
| always | 28 | tex.target.isArray() |
| always | - | emitTEXs(0x14) |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### TXQ

| Condition | Bits | Value |
|---|---|---|
| always | - | where type = 0 |
| tex.query is TXQ_DIMS | - | type = 0x01 |
| tex.query is TXQ_TYPE | - | type = 0x02 |
| tex.query is TXQ_SAMPLE_POSITION | - | type = 0x05 |
| tex.query is TXQ_FILTER | - | type = 0x10 |
| tex.query is TXQ_LOD | - | type = 0x12 |
| tex.query is TXQ_WRAP | - | type = 0x14 |
| tex.query is TXQ_BORDER_COLOUR | - | type = 0x16 |
| if tex.rIndirectSrc >= 0 | 63:32 | **opcode word 1 = 0xdf500000** |
| otherwise | 63:32 | **opcode word 1 = 0xdf480000** |
| otherwise | 48:36 | tex.r |
| always | 49 | tex.liveOnly |
| always | 34:31 | tex.mask |
| always | 27:22 | type |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### DEPBAR

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xf0f00000** |
| always | 29 | 1 |
| always | 28:26 | 5 |
| always | 25:20 | subOp |
| always | 5:0 | subOp |

#### NOP

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0x50b00000** |

#### KIL

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xe3300000** |
| always | 0 | emitCond5(0x00, CC_TR) |

#### OUT

| Condition | Bits | Value |
|---|---|---|
| always | - | where cut = op == OP_RESTART \|\| subOp |
| always | - | where emit = op == OP_EMIT |
| src1.getFile() is FILE_GPR | 63:32 | **opcode word 1 = 0xfbe00000** |
| src1.getFile() is FILE_GPR | 27:20 | GPR src1 |
| src1.getFile() is FILE_IMMEDIATE | 63:32 | **opcode word 1 = 0xf6e00000** |
| src1.getFile() is FILE_IMMEDIATE | 20 | emitIMMD(0x14, 19, src1) |
| src1.getFile() is FILE_MEMORY_CONST | 63:32 | **opcode word 1 = 0xebe00000** |
| src1.getFile() is FILE_MEMORY_CONST | 34 | emitCBUF(0x22, -1, 0x14, 16, 2, src1) |
| always | 40:39 | (cut << 1) \| emit |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |

#### BAR

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xf0a80000** |
| subOp is BAR_RED_POPC | - | subop = 0x02 |
| subOp is BAR_RED_AND | - | subop = 0x0a |
| subOp is BAR_RED_OR | - | subop = 0x12 |
| subOp is BAR_ARRIVE | - | subop = 0x81 |
| subOp is default | - | subop = 0x80 |
| always | 39:32 | subop |
| if src0.getFile() == FILE_GPR | 15:8 | GPR src0 |
| otherwise | 15:8 | imm->reg.data.u32 |
| otherwise | 43 | 1 |
| if src1.getFile() == FILE_GPR | 27:20 | GPR src1 |
| otherwise | 31:20 | imm->reg.data.u32 |
| otherwise | 44 | 1 |
| if srcExists(2) && (predSrc != 2) | 41:39 | predicate src2 |
| if srcExists(2) && (predSrc != 2) | 42 | src2.mod == Modifier(NV50_IR_MOD_NOT) |
| otherwise | 41:39 | 7 |

#### MEMBAR

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xef980000** |
| always | 9:8 | subOp >> 2 |

#### VOTE

| Condition | Bits | Value |
|---|---|---|
| always | - | where r = -1, p = -1 |
| for int i = 0; defExists(i); i++; if def(i).getFile() == FILE_GPR | - | r = i |
| for int i = 0; defExists(i); i++; else if def(i).getFile() == FILE_PREDICATE | - | p = i |
| always | 63:32 | **opcode word 1 = 0x50d80000** |
| always | 49:48 | subOp |
| if r >= 0 | 7:0 | GPR def(r) |
| otherwise | 7:0 | GPR RZ (255) |
| if p >= 0 | 47:45 | predicate def(p) |
| otherwise | 47:45 | predicate PT (7) |
| src0.getFile() is FILE_PREDICATE | 42 | src0.mod == Modifier(NV50_IR_MOD_NOT) |
| src0.getFile() is FILE_PREDICATE | 41:39 | predicate src0 |
| src0.getFile() is FILE_IMMEDIATE | - | imm = src0->asImm() |
| src0.getFile() is FILE_IMMEDIATE | - | u32 = imm->reg.data.u32 |
| src0.getFile() is FILE_IMMEDIATE | 41:39 | predicate PT (7) |
| src0.getFile() is FILE_IMMEDIATE | 42 | u32 == 0 |

#### SUTarget (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where target = 0 |
| if tex.target == TEX_TARGET_BUFFER | - | target = 2 |
| else if tex.target == TEX_TARGET_1D_ARRAY | - | target = 4 |
| else if tex.target == TEX_TARGET_2D \|\| tex.target == TEX_TARGET_RECT | - | target = 6 |
| else if tex.target == TEX_TARGET_2D_ARRAY \|\| tex.target == TEX_TARGET_CUBE \|\| tex.target == TEX_TARGET_CUBE_ARRAY | - | target = 8 |
| else if tex.target == TEX_TARGET_3D | - | target = 10 |
| always | 35:32 | target |

#### SUHandle (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if src(s).getFile() == FILE_GPR | 46:39 | GPR src(s) |
| otherwise | 51 | 1 |
| otherwise | 48:36 | imm->reg.data.u32 |

#### SUSTx (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xeb200000** |
| if op == OP_SUSTB | 52 | 1 |
| always | - | emitSUTarget() |
| always | - | emitLDSTc(0x18) |
| always | 23:20 | 0xf |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR src1 |
| always | - | emitSUHandle(2) |

#### SULDx (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 63:32 | **opcode word 1 = 0xeb000000** |
| if op == OP_SULDB | - | where type = 0 |
| if op == OP_SULDB | 52 | 1 |
| if op == OP_SULDB; dType is TYPE_S8 | - | type = 1 |
| if op == OP_SULDB; dType is TYPE_U16 | - | type = 2 |
| if op == OP_SULDB; dType is TYPE_S16 | - | type = 3 |
| if op == OP_SULDB; dType is TYPE_U32 | - | type = 4 |
| if op == OP_SULDB; dType is TYPE_U64 | - | type = 5 |
| if op == OP_SULDB; dType is TYPE_B128 | - | type = 6 |
| if op == OP_SULDB | 22:20 | type |
| otherwise | 23:20 | 0xf |
| always | - | emitSUTarget() |
| always | - | emitLDSTc(0x18) |
| always | 7:0 | GPR def0 |
| always | 15:8 | GPR src0 |
| always | - | emitSUHandle(1) |

#### SUREDx (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where type = 0, subOp |
| if subOp == ATOM_CAS | 63:32 | **opcode word 1 = 0xeac00000** |
| otherwise | 63:32 | **opcode word 1 = 0xea600000** |
| if op == OP_SUREDB | 52 | 1 |
| always | - | emitSUTarget() |
| dType is TYPE_S32 | - | type = 1 |
| dType is TYPE_U64 | - | type = 2 |
| dType is TYPE_F32 | - | type = 3 |
| dType is TYPE_S64 | - | type = 5 |
| if subOp == ATOM_CAS | - | subOp = 0 |
| else if subOp == ATOM_EXCH | - | subOp = 8 |
| otherwise | - | subOp = subOp |
| always | 38:36 | type |
| always | 32:29 | subOp |
| always | 27:20 | GPR src1 |
| always | 15:8 | GPR src0 |
| always | 7:0 | GPR def0 |
| always | - | emitSUHandle(2) |

