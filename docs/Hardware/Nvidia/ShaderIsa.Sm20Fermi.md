# NVIDIA shader ISA: SM20/SM21 (Fermi) and SM30 (Kepler GK10x) instruction encodings

This file lists the instruction encodings of Fermi (GF100 to GF119, SM 2.0 and 2.1). Kepler GK104, GK106, GK107
(SM 3.0) uses the same 64-bit encodings with a scheduling word added before every seven instructions; see
[ShaderIsa.md](ShaderIsa.md#63-kepler-scheduling-words). The first part comes from NAK (the Rust compiler used by NVK), the
second from the nv50_ir code generator of the Gallium driver.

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

## NAK encodings (SM20, also used for SM30)

#### FAdd

| Condition | Bits | Field |
|---|---|---|
| if src1 is a 32-bit immediate that does not fit 20 bits | 2:0, 63:58 | **form A imm32, opcode 0xa**: dst = dst; src0 = src0; imm = imm32 |
| otherwise | 2:0, 63:58 | **form A unit Float opcode 0x14**: dst; src0; src1; unused |
| otherwise | 49 | saturate |
| otherwise | 56:55 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 5 | ftz |
| always | 6 | src1.abs |
| always | 7 | src0.abs |
| always | 8 | src1.neg |
| always | 9 | src0.neg |

#### FFma

| Condition | Bits | Field |
|---|---|---|
| if src1 is a 32-bit immediate that does not fit 20 bits | 2:0, 63:58 | **form A imm32, opcode 0x8**: dst = dst; src0 = src0; imm = imm32 |
| otherwise | 2:0, 63:58 | **form A unit Float opcode 0xc**: dst; src0; src1; (src2) |
| otherwise | 56:55 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 5 | saturate |
| always | 6 | ftz |
| always | 7 | dnz |
| always | 8 | src2.neg |
| always | - | where neg0 = src0.neg |
| always | - | where neg1 = src1.neg |
| always | 9 | neg0 ^ neg1 |

#### FMnMx

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Float opcode 0x2**: dst; src0; src1; unused |
| always | 5 | ftz |
| always | 6 | src1.abs |
| always | 7 | src0.abs |
| always | 8 | src1.neg |
| always | 9 | src0.neg |
| always | 51:49 | min: predicate (PT = 7) |
| always | 52 | min: invert |

#### FMul

| Condition | Bits | Field |
|---|---|---|
| if src1 is a 32-bit immediate that does not fit 20 bits | 2:0, 63:58 | **form A imm32, opcode 0xc**: dst = dst; src0 = src0; imm = imm32 |
| otherwise | 2:0, 63:58 | **form A unit Float opcode 0x16**: dst; src0; src1; unused |
| otherwise | 56:55 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| otherwise | - | where neg0 = src0.neg |
| otherwise | - | where neg1 = src1.neg |
| otherwise | 57 | neg0 ^ neg1 |
| always | 5 | saturate |
| always | 6 | ftz |
| always | 7 | dnz |

#### Rro

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form B unit Float opcode 0x18**: dst; src |
| always | 5 | op: SinCos = 0, Exp2 = 1 |
| always | 6 | src.abs |
| always | 8 | src.neg |

#### MuFu

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Float |
| always | 63:58 | **opcode 0x32** |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | src: GPR (RZ = 63) |
| always | 5 | false |
| always | 6 | src.abs |
| always | 8 | src.neg |
| always | 29:26 | op: Cos = 0, Sin = 1, Exp2 = 2, Log2 = 3, Rcp = 4, Rsq = 5, Rcp64H = 6, Rsq64H = 7, _ = not encodable |

#### FSet

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Float opcode 0x6**: dst; src0; src1; unused |
| always | 5 | true |
| always | 6 | src1.abs |
| always | 7 | src0.abs |
| always | 8 | src1.neg |
| always | 9 | src0.neg |
| always | 51:49 | True: predicate (PT = 7) |
| always | 52 | True: invert |
| always | 58:55 | set_float_cmp_op: cmp_op |
| always | 59 | ftz |

#### FSetP

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A (no dst) unit Float opcode 0x8**: src0; src1 |
| always | 6 | src1.abs |
| always | 7 | src0.abs |
| always | 8 | src1.neg |
| always | 9 | src0.neg |
| always | 16:14 | unused: predicate dst (PT = 7 when unused) |
| always | 19:17 | dst: predicate dst (PT = 7 when unused) |
| always | 51:49 | accum: predicate (PT = 7) |
| always | 52 | accum: invert |
| always | 54:53 | set_pred_set_op: set_op |
| always | 58:55 | set_float_cmp_op: cmp_op |
| always | 59 | ftz |

#### FSwz

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Float |
| always | 63:58 | **opcode 0x12** |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | src0: GPR (RZ = 63) |
| always | 31:26 | src1: GPR (RZ = 63) |
| always | 5 | ftz |
| always | 8:6 | shuffle: Quad0 = 0, Quad1 = 1, Quad2 = 2, Quad3 = 3, SwapHorizontal = 4, SwapVertical = 5 |
| always | 9 | set_tex_ndv: deriv_mode |
| for each lane i = 0-3 | 33+2i:32+2i (lane 0 at 33:32, lane 3 at 39:38) | op: Add = 0, SubLeft = 1, SubRight = 2, MoveLeft = 3 |
| always | 56:55 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### DAdd

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Double opcode 0x12**: dst; src0; src1; unused |
| always | 6 | src1.abs |
| always | 7 | src0.abs |
| always | 8 | src1.neg |
| always | 9 | src0.neg |
| always | 56:55 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### DFma

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Double opcode 0x8**: dst; src0; src1; (src2) |
| always | 8 | src2.neg |
| always | - | where neg0 = src0.neg |
| always | - | where neg1 = src1.neg |
| always | 9 | neg0 ^ neg1 |
| always | 56:55 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### DMnMx

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Double opcode 0x2**: dst; src0; src1; unused |
| always | 6 | src1.abs |
| always | 7 | src0.abs |
| always | 8 | src1.neg |
| always | 9 | src0.neg |
| always | 51:49 | min: predicate (PT = 7) |
| always | 52 | min: invert |

#### DMul

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Double opcode 0x14**: dst; src0; src1; unused |
| always | - | where neg0 = src0.neg |
| always | - | where neg1 = src1.neg |
| always | 9 | neg0 ^ neg1 |
| always | 56:55 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |

#### DSetP

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A (no dst) unit Double opcode 0x6**: src0; src1 |
| always | 6 | src1.abs |
| always | 7 | src0.abs |
| always | 8 | src1.neg |
| always | 9 | src0.neg |
| always | 16:14 | unused: predicate dst (PT = 7 when unused) |
| always | 19:17 | dst: predicate dst (PT = 7 when unused) |
| always | 51:49 | accum: predicate (PT = 7) |
| always | 52 | accum: invert |
| always | 54:53 | set_pred_set_op: set_op |
| always | 58:55 | set_float_cmp_op: cmp_op |

#### Bfe

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Int opcode 0x1c**: dst; base; range; unused |
| always | 5 | signed |
| always | 8 | reverse |

#### Flo

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form B unit Int opcode 0x1e**: dst; src |
| always | 5 | signed |
| always | 6 | return_shift_amount |
| always | 8 | src.not |

#### IAdd2

| Condition | Bits | Field |
|---|---|---|
| if let (imm32) = src1.as_imm_not_i20() | 2:0, 63:58 | **form A imm32, opcode 0x2**: dst = dst; src0 = src0; imm = imm32 |
| if let (imm32) = src1.as_imm_not_i20() | 58 | set_carry_out: carry_out |
| otherwise | 2:0, 63:58 | **form A unit Int opcode 0x12**: dst; src0; src1; unused |
| otherwise | 48 | set_carry_out: carry_out |
| always | 5 | false |
| always | 8 | src1.neg |
| always | 9 | src0.neg |

#### IAdd2X

| Condition | Bits | Field |
|---|---|---|
| if let (imm32) = src1.as_imm_not_i20() | 2:0, 63:58 | **form A imm32, opcode 0x2**: dst = dst; src0 = src0; imm = imm32 |
| if let (imm32) = src1.as_imm_not_i20() | 58 | set_carry_out: carry_out |
| otherwise | 2:0, 63:58 | **form A unit Int opcode 0x12**: dst; src0; src1; unused |
| otherwise | 48 | set_carry_out: carry_out |
| always | 5 | false |
| always | 6 | set_carry_in: carry_in |
| always | 8 | src1.not |
| always | 9 | src0.not |

#### IMad

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Int opcode 0x8**: dst; src0; src1; (src2) |
| always | 5 | signed |
| always | 7 | signed |
| always | - | where neg_ab = src0.neg ^ src1.neg |
| always | - | where neg_c = src2.neg |
| always | 8 | neg_c |
| always | 9 | neg_ab |
| always | 56 | false |

#### IMul

| Condition | Bits | Field |
|---|---|---|
| if let (imm32) = src1.as_imm_not_i20() | 2:0, 63:58 | **form A imm32, opcode 0x4**: dst = dst; src0 = src0; imm = imm32 |
| otherwise | 2:0, 63:58 | **form A unit Int opcode 0x14**: dst; src0; src1; unused |
| always | 5 | signed[0] |
| always | 6 | high |
| always | 7 | signed[1] |

#### IMnMx

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Int opcode 0x2**: dst; src0; src1; unused |
| always | 5 | cmp_type: U32 = 0, I32 = 1 |
| always | 51:49 | min: predicate (PT = 7) |
| always | 52 | min: invert |

#### ISetP

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A (no dst) unit Int opcode 0x6**: src0; src1 |
| always | 5 | cmp_type.is_signed() |
| always | 6 | ex |
| always | 16:14 | unused: predicate dst (PT = 7 when unused) |
| always | 19:17 | dst: predicate dst (PT = 7 when unused) |
| always | 51:49 | accum: predicate (PT = 7) |
| always | 52 | accum: invert |
| always | 54:53 | set_pred_set_op: set_op |
| always | 57:55 | set_int_cmp_op: cmp_op |

#### Lop2

| Condition | Bits | Field |
|---|---|---|
| if let (imm32) = src1.as_imm_not_i20() | 2:0, 63:58 | **form A imm32, opcode 0xe**: dst = dst; src0 = src0; imm = imm32 |
| otherwise | 2:0, 63:58 | **form A unit Int opcode 0x1a**: dst; src0; src1; unused |
| always | 5 | false |
| always | 7:6 | op: And = 0, Or = 1, Xor = 2, PassB = 3 |
| always | 8 | src1.not |
| always | 9 | src0.not |

#### PopC

| Condition | Bits | Field |
|---|---|---|
| always | - | where mask = from(0).bnot() |
| always | 2:0, 63:58 | **form A unit Move opcode 0x15**: dst; mask; src; unused |
| always | 8 | src.not |
| always | 9 | mask.not |

#### Shl

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Int opcode 0x18**: dst; src; shift; unused |
| always | 9 | wrap |

#### Shr

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Int opcode 0x16**: dst; src; shift; unused |
| always | 5 | signed |
| always | 9 | wrap |

#### F2F

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form B unit Move (immediate typed as Float) opcode 0x4**: dst; src |
| always | 5 | false |
| always | 6 | src.abs |
| always | 7 | integer_rnd |
| always | 8 | src.neg |
| always | 21:20 | (dst_type.bits() / 8).ilog2() |
| always | 24:23 | (src_type.bits() / 8).ilog2() |
| always | 50:49 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 55 | ftz |
| always | 56 | src.src_swizzle == Yy |

#### F2I

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form B unit Move (immediate typed as Float) opcode 0x5**: dst; src |
| always | 6 | src.abs |
| always | 7 | dst_type.is_signed() |
| always | 8 | src.neg |
| always | 21:20 | (dst_type.bits() / 8).ilog2() |
| always | 24:23 | (src_type.bits() / 8).ilog2() |
| always | 50:49 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 55 | ftz |
| always | 56 | src.src_swizzle == Yy |

#### I2F

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form B unit Move opcode 0x6**: dst; src |
| always | 6 | false |
| always | 8 | false |
| always | 9 | src_type.is_signed() |
| always | 21:20 | (dst_type.bits() / 8).ilog2() |
| always | 24:23 | (src_type.bits() / 8).ilog2() |
| always | 50:49 | rounding rnd_mode: RN = 0, RM = 1, RP = 2, RZ = 3 |
| always | 56:55 | 0 |

#### I2I

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form B unit Move opcode 0x7**: dst; src |
| always | 5 | saturate |
| always | 6 | abs |
| always | 7 | dst_type.is_signed() |
| always | 8 | neg |
| always | 9 | src_type.is_signed() |
| always | 21:20 | (dst_type.bits() / 8).ilog2() |
| always | 24:23 | (src_type.bits() / 8).ilog2() |
| always | 56:55 | 0 |

#### Mov

| Condition | Bits | Field |
|---|---|---|
| if let (imm32) = src.as_imm_not_i20() | 2:0, 63:58 | **form B imm32 opcode 0x6**: dst; imm32 |
| otherwise | 2:0, 63:58 | **form B unit Move opcode 0xa**: dst; src |
| always | 8:5 | quad_lanes |

#### Prmt

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Move opcode 0x9**: dst; src0; sel; (src1) |
| always | 7:5 | mode: Index = 0, Forward4Extract = 1, Backward4Extract = 2, Replicate8 = 3, EdgeClampLeft = 4, EdgeClampRight = 5, Replicate16 = 6 |

#### Sel

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Move opcode 0x8**: dst; src0; src1; unused |
| always | 51:49 | cond: predicate (PT = 7) |
| always | 52 | cond: invert |

#### Shfl

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Mem |
| always | 63:58 | **opcode 0x22** |
| always | 9:8 + 58 | in_bounds: predicate dst split over two fields |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | src: GPR (RZ = 63) |
| if let (u) = lane.as_u32() | 31:26 | u |
| if let (u) = lane.as_u32() | 5 | true |
| otherwise | 31:26 | lane: GPR (RZ = 63) |
| otherwise | 5 | false |
| if let (u) = c.as_u32() | 54:42 | u |
| if let (u) = c.as_u32() | 6 | true |
| otherwise | 54:49 | c: GPR (RZ = 63) |
| otherwise | 6 | false |
| always | 56:55 | op: Idx = 0, Up = 1, Down = 2, Bfly = 3 |

#### PSetP

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Move |
| always | 63:58 | **opcode 0x3** |
| always | 16:14 | dst1: predicate dst (PT = 7 when unused) |
| always | 19:17 | dst0: predicate dst (PT = 7 when unused) |
| always | 22:20 | src0: predicate (PT = 7) |
| always | 23 | src0: invert |
| always | 28:26 | src1: predicate (PT = 7) |
| always | 29 | src1: invert |
| always | 31:30 | set_pred_set_op: ops[0] |
| always | 51:49 | src2: predicate (PT = 7) |
| always | 52 | src2: invert |
| always | 54:53 | set_pred_set_op: ops[1] |

#### Tex

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x20** |
| tex is Bound(idx) | 39:32 | idx |
| tex is Bound(idx) | 50 | false |
| tex is Bindless | 39:32 | 0xff |
| tex is Bindless | 50 | true |
| always | 8:7 | 0x2 |
| always | 9 | nodep |
| always | 19:14 | dst0: GPR (RZ = 63) |
| always | 25:20 | src0: GPR (RZ = 63) |
| always | 31:26 | src1: GPR (RZ = 63) |
| always | 45 | set_tex_ndv: deriv_mode |
| always | 49:46 | set_tex_channel_mask: channel_mask |
| always | 53:51 | set_tex_dim: dim |
| always | 54 | offset_mode == AddOffI |
| always | 56 | z_cmpr |
| always | 58:57 | set_tex_lod_mode: lod_mode |

#### Tld

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x24** |
| tex is Bound(idx) | 39:32 | idx |
| tex is Bound(idx) | 50 | false |
| tex is Bindless | 39:32 | 0xff |
| tex is Bindless | 50 | true |
| always | 8:7 | 0x2 |
| always | 9 | nodep |
| always | 19:14 | dst0: GPR (RZ = 63) |
| always | 25:20 | src0: GPR (RZ = 63) |
| always | 31:26 | src1: GPR (RZ = 63) |
| always | 49:46 | set_tex_channel_mask: channel_mask |
| always | 53:51 | set_tex_dim: dim |
| always | 54 | offset_mode == AddOffI |
| always | 55 | is_ms |
| always | 56 | false |
| always | 57 | lod_mode: Zero = 0, Lod = 1, _ = not encodable |

#### Tld4

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x28** |
| tex is Bound(idx) | 39:32 | idx |
| tex is Bound(idx) | 50 | false |
| tex is Bindless | 39:32 | 0xff |
| tex is Bindless | 50 | true |
| always | 6:5 | comp |
| always | 8:7 | 0x2 |
| always | 9 | nodep |
| always | 19:14 | dst0: GPR (RZ = 63) |
| always | 25:20 | src0: GPR (RZ = 63) |
| always | 31:26 | src1: GPR (RZ = 63) |
| always | 45 | false |
| always | 49:46 | set_tex_channel_mask: channel_mask |
| always | 53:51 | set_tex_dim: dim |
| always | 55:54 | offset_mode: unused = 0, AddOffI = 1, PerPx = 2 |
| always | 56 | z_cmpr |

#### Tmml

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x2c** |
| tex is Bound(idx) | 39:32 | idx |
| tex is Bound(idx) | 50 | false |
| tex is Bindless | 39:32 | 0xff |
| tex is Bindless | 50 | true |
| always | 8:7 | 0x2 |
| always | 9 | nodep |
| always | 19:14 | dst0: GPR (RZ = 63) |
| always | 25:20 | src0: GPR (RZ = 63) |
| always | 31:26 | src1: GPR (RZ = 63) |
| always | 45 | set_tex_ndv: deriv_mode |
| always | 49:46 | set_tex_channel_mask: channel_mask |
| always | 53:51 | set_tex_dim: dim |

#### Txd

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x38** |
| tex is Bound(idx) | 39:32 | idx |
| tex is Bound(idx) | 50 | false |
| tex is Bindless | 39:32 | 0xff |
| tex is Bindless | 50 | true |
| always | 8:7 | 0x2 |
| always | 9 | nodep |
| always | 19:14 | dst0: GPR (RZ = 63) |
| always | 25:20 | src0: GPR (RZ = 63) |
| always | 31:26 | src1: GPR (RZ = 63) |
| always | 49:46 | set_tex_channel_mask: channel_mask |
| always | 53:51 | set_tex_dim: dim |
| always | 54 | offset_mode == AddOffI |

#### Txq

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x30** |
| tex is Bound(idx) | 39:32 | idx |
| tex is Bound(idx) | 50 | false |
| tex is Bindless | 39:32 | 0xff |
| tex is Bindless | 50 | true |
| always | 8:7 | 0x2 |
| always | 9 | nodep |
| always | 19:14 | dst0: GPR (RZ = 63) |
| always | 25:20 | src: GPR (RZ = 63) |
| always | 31:26 | 0: GPR (RZ = 63) |
| always | 49:46 | set_tex_channel_mask: channel_mask |
| always | 56:54 | query: Dimension = 0, TextureType = 1, SamplerPos = 2 |

#### SuClamp

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Move opcode 0x16**: dst; coords; params; unused |
| always | 8:5 | (mode, round): (StoredInDescriptor, R1) = 0, (StoredInDescriptor, R2) = 1, (StoredInDescriptor, R4) = 2, (StoredInDescriptor, R8) = 3, (StoredInDescriptor, R16) = 4, (PitchLinear, R1) = 5, (PitchLinear, R2) = 6, (PitchLinear, R4) = 7, (PitchLinear, R8) = 8, (PitchLinear, R16) = 9, (BlockLinear, R1) = 10, (BlockLinear, R2) = 11, (BlockLinear, R4) = 12, (BlockLinear, R8) = 13, (BlockLinear, R16) = 14 |
| always | 9 | is_s32 |
| always | 48 | is_2d |
| always | 54:49 | imm |
| always | 57:55 | out_of_bounds: predicate dst (PT = 7 when unused) |

#### SuBfm

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Move opcode 0x17**: dst; src0; src1; (src2) |
| always | 48 | is_3d |
| always | 57:55 | pdst: predicate dst (PT = 7 when unused) |

#### SuEau

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Move opcode 0x18**: dst; off; bit_field; (addr) |

#### IMadSp

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Int opcode 0x0**: dst; src0; src1; (src2) |
| mode is Explicit([src0, src1, src2]) | 5 | src1.sign() |
| mode is Explicit([src0, src1, src2]) | 6 | src1.unsigned(): U24 = 1, U16Lo = 0, _ = not encodable |
| mode is Explicit([src0, src1, src2]) | 7 | src0.sign() |
| mode is Explicit([src0, src1, src2]) | 9:8 | src0.unsigned(): U32 = 0, U24 = 1, U16Lo = 2, U16Hi = 3, _ = not encodable |
| mode is Explicit([src0, src1, src2]) | 56:55 | src2.unsigned(): U32 = 0, U24 = 1, U16Lo = 2, U16Hi = not encodable |
| mode is FromSrc1 | 56:55 | 3 |

#### SuLdGa

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Mem |
| always | 63:58 | **opcode 0x35** |
| always | 7:5 | set_mem_type: mem_type |
| always | 9:8 | set_ld_cache_op: cache_op |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | addr: GPR (RZ = 63) |
| format is GPR or RZ | 31:26 | format: GPR (RZ = 63) |
| format is GPR or RZ | 53 | false |
| always | 39:26 | cb.offset >> 2 |
| always | 44:40 | idx |
| always | 53 | true |
| always | 46:45 | set_su_ga_offset_mode: offset_mode |
| always | 48:47 | 0 |
| always | 51:49 | out_of_bounds: predicate (PT = 7) |
| always | 52 | out_of_bounds: invert |

#### SuStGa

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Mem |
| always | 63:58 | **opcode 0x37** |
| image_access is Binary(mem_type) | 7:5 | set_mem_type: mem_type |
| image_access is Binary(mem_type) | 57:54 | 0 |
| image_access is Formatted(channel_mask) | 57:54 | channel_mask.to_bits() |
| always | 9:8 | set_st_cache_op: cache_op |
| always | 19:14 | data: GPR (RZ = 63) |
| always | 25:20 | addr: GPR (RZ = 63) |
| format is GPR or RZ | 31:26 | format: GPR (RZ = 63) |
| format is GPR or RZ | 53 | false |
| always | 39:26 | cb.offset >> 2 |
| always | 44:40 | idx |
| always | 53 | true |
| always | 46:45 | set_su_ga_offset_mode: offset_mode |
| always | 48:47 | 0 |
| always | 51:49 | out_of_bounds: predicate (PT = 7) |
| always | 52 | out_of_bounds: invert |

#### Ld

| Condition | Bits | Field |
|---|---|---|
| access.space is Global(addr_type) | 2:0 | unit Mem |
| access.space is Global(addr_type) | 63:58 | **opcode 0x20** |
| access.space is Global(addr_type) | 57:26 | offset |
| access.space is Global(addr_type) | 58 | addr_type == A64 |
| access.space is Local | 2:0 | unit Mem |
| access.space is Local | 63:58 | **opcode 0x30** |
| access.space is Local | 56 | false |
| access.space is Local | 49:26 | offset |
| access.space is Shared | 2:0 | unit Mem |
| access.space is Shared | 63:58 | **opcode 0x30** |
| access.space is Shared | 56 | true |
| access.space is Shared | 49:26 | offset |
| always | 7:5 | set_mem_type: access.mem_type |
| always | 9:8 | set_ld_cache_op: access.ld_cache_op(e.sm) |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | addr: GPR (RZ = 63) |

#### Ldc

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x5** |
| always | 7:5 | set_mem_type: mem_type |
| always | 9:8 | mode: Indexed = 0, IndexedLinear = 1, IndexedSegmented = 2, IndexedSegmentedLinear = 3 |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | offset: GPR (RZ = 63) |
| always | 41:26 | cb.offset |
| always | 46:42 | cb_idx |

#### LdSharedLock

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Mem |
| always | 63:58 | **opcode 0x2a** |
| always | 7:5 | set_mem_type: mem_type |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | addr: GPR (RZ = 63) |
| always | 49:26 | offset |
| always | 9:8 + 58 | locked: predicate dst split over two fields |

#### St

| Condition | Bits | Field |
|---|---|---|
| access.space is Global(addr_type) | 2:0 | unit Mem |
| access.space is Global(addr_type) | 63:58 | **opcode 0x24** |
| access.space is Global(addr_type) | 57:26 | offset |
| access.space is Global(addr_type) | 58 | addr_type == A64 |
| access.space is Local | 2:0 | unit Mem |
| access.space is Local | 63:58 | **opcode 0x32** |
| access.space is Local | 56 | false |
| access.space is Local | 49:26 | offset |
| access.space is Shared | 2:0 | unit Mem |
| access.space is Shared | 63:58 | **opcode 0x32** |
| access.space is Shared | 56 | true |
| access.space is Shared | 49:26 | offset |
| always | 7:5 | set_mem_type: access.mem_type |
| always | 9:8 | set_st_cache_op: access.st_cache_op(e.sm) |
| always | 19:14 | data: GPR (RZ = 63) |
| always | 25:20 | addr: GPR (RZ = 63) |

#### StSCheckUnlock

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Mem |
| always | 63:58 | **opcode 0x2e** |
| always | 7:5 | set_mem_type: mem_type |
| always | 19:14 | data: GPR (RZ = 63) |
| always | 25:20 | addr: GPR (RZ = 63) |
| always | 49:26 | offset |
| always | 9:8 + 58 | locked: predicate dst split over two fields |

#### Atom

| Condition | Bits | Field |
|---|---|---|
| if dst.is_none() | 2:0 | unit Mem |
| if dst.is_none() | 63:58 | **opcode 0x1** |
| otherwise | 2:0 | unit Mem |
| otherwise | 63:58 | **opcode 0x11** |
| always | 8:5 | op |
| always | 9 | typ & 0x1 |
| always | 61:59 | typ >> 1 |
| always | 25:20 | addr: GPR (RZ = 63) |
| always | 19:14 | data: GPR (RZ = 63) |
| if dst.is_none() | 57:26 | addr_offset |
| otherwise | 48:43 | dst: GPR (RZ = 63) |
| otherwise | 42:26 | addr_offset & 0x1ffff |
| otherwise | 57:55 | addr_offset >> 17 |
| if let CmpExch(cmp_src) = atom_op | - | where cmpr_data = data.as_reg().unwrap() |
| if let CmpExch(cmp_src) = atom_op | - | where data_comps = cmpr_data.comps() / 2 |
| if let CmpExch(cmp_src) = atom_op | - | where data_idx = cmpr_data.base_idx() + data_comps |
| if let CmpExch(cmp_src) = atom_op | - | where data = new(cmpr_data.file(), data_idx, data_comps) |
| if let CmpExch(cmp_src) = atom_op | 54:49 | data: GPR (RZ = 63) |
| else if !dst.is_none() | 54:49 | 0: GPR (RZ = 63) |

#### AL2P

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x3** |
| always | 6:5 | comps.ilog2() |
| always | 9 | output |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | offset: GPR (RZ = 63) |
| always | 42:32 | addr |

#### ALd

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x1** |
| always | 6:5 | comps - 1 |
| always | 8 | patch |
| always | 9 | output |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | offset: GPR (RZ = 63) |
| always | 31:26 | vtx: GPR (RZ = 63) |
| always | 41:32 | addr |

#### ASt

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x2** |
| always | 6:5 | comps - 1 |
| always | 8 | patch |
| always | 25:20 | offset: GPR (RZ = 63) |
| always | 31:26 | data: GPR (RZ = 63) |
| always | 41:32 | addr |
| always | 54:49 | vtx: GPR (RZ = 63) |

#### Ipa

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Float |
| always | 63:58 | **opcode 0x30** |
| always | 5 | false |
| always | 7:6 | freq: Pass = 0, PassMulW = 1, Constant = 2, State = 3 |
| always | 9:8 | loc: Default = 0, Centroid = 1, Offset = 2 |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | 0: GPR (RZ = 63) |
| always | 31:26 | inv_w: GPR (RZ = 63) |
| always | 54:49 | offset: GPR (RZ = 63) |
| always | 41:32 | addr |

#### CCtl

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Mem |
| always | 63:58 | **opcode op** |
| always | 9:5 | op: Qry1 = 0, PF1 = 1, PF1_5 = 2, PF2 = 3, WB = 4, IV = 5, IVAll = 6, RS = 7, WBAll = 8, RSLB = 9, IVAllP \| WBAllP = not encodable |
| always | 19:14 | unused: GPR (RZ = 63) |
| always | 25:20 | addr: GPR (RZ = 63) |
| always | 27:26 | 0 |
| if matches!(mem_space, Global(_)) | 57:28 | addr_offset / 4 |
| otherwise | 49:28 | addr_offset / 4 |

#### MemBar

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Mem |
| always | 63:58 | **opcode 0x38** |
| always | 6:5 | scope: CTA = 0, GPU = 1, System = 2 |

#### Bra

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Exec |
| always | 63:58 | **opcode 0x10** |
| always | 8:5 | 0xf |
| always | 15 | false |
| always | 16 | false |
| always | 49:26 | set_rel_offset: target |

#### SSy

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Exec |
| always | 63:58 | **opcode 0x18** |
| always | 49:26 | set_rel_offset: target |

#### Sync

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Move |
| always | 63:58 | **opcode 0x10** |
| always | 8:5 | 0xf |
| always | 4 | true |

#### Brk

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Exec |
| always | 63:58 | **opcode 0x2a** |
| always | 8:5 | 0xf |

#### PBk

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Exec |
| always | 63:58 | **opcode 0x1a** |
| always | 49:26 | set_rel_offset: target |

#### Cont

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Exec |
| always | 63:58 | **opcode 0x2c** |
| always | 8:5 | 0xf |

#### PCnt

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Exec |
| always | 63:58 | **opcode 0x1c** |
| always | 49:26 | set_rel_offset: target |

#### Exit

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Exec |
| always | 63:58 | **opcode 0x20** |
| always | 8:5 | 0xf |

#### Bar

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Move |
| always | 63:58 | **opcode 0x14** |
| always | 6:5 | 0 |
| always | 8:7 | 0 |
| always | 25:20 | 0: GPR (RZ = 63) |
| always | 31:26 | 0: GPR (RZ = 63) |
| always | 46 | false |
| always | 47 | false |
| always | 51:49 | true: predicate (PT = 7) |
| always | 52 | true: invert |
| always | 55:53 | unused: predicate dst (PT = 7 when unused) |

#### TexDepBar

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x3c** |
| always | 8:5 | 0xf |
| always | 31:26 | textures_left |

#### ViLd

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x0** |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | idx: GPR (RZ = 63) |
| always | 41:26 | off |

#### Kill

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Exec |
| always | 63:58 | **opcode 0x26** |
| always | 8:5 | 0xf |

#### Nop

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Move |
| always | 63:58 | **opcode 0x10** |
| always | 8:5 | 0xf |

#### PixLd

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Tex |
| always | 63:58 | **opcode 0x4** |
| always | 7:5 | val: CovMask = 1, Covered = 2, Offset = 3, CentroidOffset = 4, MyIndex = 5, other = not encodable |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 25:20 | 0: GPR (RZ = 63) |
| always | 33:26 | 0 |
| always | 55:53 | unused: predicate dst (PT = 7 when unused) |

#### S2R

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Move |
| always | 63:58 | **opcode 0xb** |
| always | 19:14 | dst: GPR (RZ = 63) |
| always | 35:26 | idx |

#### Vote

| Condition | Bits | Field |
|---|---|---|
| always | 2:0 | unit Move |
| always | 63:58 | **opcode 0x12** |
| always | 6:5 | op: All = 0, Any = 1, Eq = 2 |
| always | 19:14 | ballot: GPR (RZ = 63) |
| always | 22:20 | pred: predicate (PT = 7) |
| always | 23 | pred: invert |
| always | 56:54 | vote: predicate dst (PT = 7 when unused) |

#### Out

| Condition | Bits | Field |
|---|---|---|
| always | 2:0, 63:58 | **form A unit Tex opcode 0x7**: dst; handle; stream; unused |
| always | 6:5 | out_type: Emit = 1, Cut = 2, EmitThenCut = 3 |

### Helper field encodings

Value tables of the multi-bit fields referred to above by helper name. The bit range is given by the caller.

#### set_float_cmp_op (SM20Encoder)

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

#### set_pred_set_op (SM20Encoder)

Selector `op`:

| Value of selector | Encoding |
|---|---|
| And | 0 |
| Or | 1 |
| Xor | 2 |

| Condition | Bits | Field |
|---|---|---|
| always | range | op: And = 0, Or = 1, Xor = 2 |

#### set_int_cmp_op (SM20Encoder)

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

#### set_tex_dim (SM20Encoder)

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

#### set_tex_lod_mode (SM20Encoder)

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

#### set_tex_ndv (SM20Encoder)

Selector `deriv_mode`:

| Value of selector | Encoding |
|---|---|
| Auto | false |
| NonDivergent | true |
| _ | not encodable |

| Condition | Bits | Field |
|---|---|---|
| always | bit | ndv |

#### set_tex_channel_mask (SM20Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | range | channel_mask.to_bits() |

#### set_mem_type (SM20Encoder)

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

#### set_ld_cache_op (SM20Encoder)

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

#### set_st_cache_op (SM20Encoder)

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

#### set_su_ga_offset_mode (SM20Encoder)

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

#### set_rel_offset (SM20Encoder)

| Condition | Bits | Field |
|---|---|---|
| always | - | where ip = u32::try_from(ip).unwrap() |
| always | - | where ip = i32::try_from(ip).unwrap() |
| always | - | where target_ip = labels.get(label).unwrap() |
| always | - | where target_ip = u32::try_from(target_ip).unwrap() |
| always | - | where target_ip = i32::try_from(target_ip).unwrap() |
| always | - | where rel_offset = target_ip - ip - 8 |
| always | range | rel_offset |

## Codegen encodings (NVC0 emitter, SM20 and SM30)

#### srcId (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where r = srcExists(s) ? SDATA(src(s)).id : 63 |

#### srcAddr32 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where offset = SDATA(src).offset >> shr |
| if pos && (pos < 32) | - | word 1 \|= offset >> (32 - pos) |

#### defId (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if defExists(d) | pos | register index of def(d) |

#### roundMode_A (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| rnd is ROUND_M | 55 | 1 << 23 (word 1) |
| rnd is ROUND_P | 56 | 2 << 23 (word 1) |
| rnd is ROUND_Z | 56:55 | 3 << 23 (word 1) |

#### NegAbs12 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if src1.mod.abs() | 6 | 1 << 6 (word 0) |
| if src0.mod.abs() | 7 | 1 << 7 (word 0) |
| if src1.mod.neg() | 8 | 1 << 8 (word 0) |
| if src0.mod.neg() | 9 | 1 << 9 (word 0) |

#### CondCode (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| cc is CC_LT | - | val = 0x1 |
| cc is CC_LTU | - | val = 0x9 |
| cc is CC_EQ | - | val = 0x2 |
| cc is CC_EQU | - | val = 0xa |
| cc is CC_LE | - | val = 0x3 |
| cc is CC_LEU | - | val = 0xb |
| cc is CC_GT | - | val = 0x4 |
| cc is CC_GTU | - | val = 0xc |
| cc is CC_NE | - | val = 0x5 |
| cc is CC_NEU | - | val = 0xd |
| cc is CC_GE | - | val = 0x6 |
| cc is CC_GEU | - | val = 0xe |
| cc is CC_TR | - | val = 0xf |
| cc is CC_FL | - | val = 0x0 |
| cc is CC_A | - | val = 0x14 |
| cc is CC_NA | - | val = 0x13 |
| cc is CC_S | - | val = 0x15 |
| cc is CC_NS | - | val = 0x12 |
| cc is CC_C | - | val = 0x16 |
| cc is CC_NC | - | val = 0x11 |
| cc is CC_O | - | val = 0x17 |
| cc is CC_NO | - | val = 0x10 |
| cc is default | - | val = 0 |

#### Predicate (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if predSrc >= 0 | 10+ | register index of src(predSrc) |
| if predSrc >= 0; if cc == CC_NOT_P | 13 | set (word 0 \|= 0x00002000) |
| otherwise | 12:10 | set (word 0 \|= 0x00001c00) |

#### setAddressByFile (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| src.getFile() is FILE_MEMORY_GLOBAL | - | srcAddr32(src, 26, 0) |
| src.getFile() is FILE_MEMORY_LOCAL or FILE_MEMORY_SHARED | - | setAddress24(src) |
| src.getFile() is default | - | setAddress16(src) |

#### setAddress16 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 26+ | sym->reg.data.offset & 0x003f |
| always | - | word 1 \|= (sym->reg.data.offset & 0xffc0) >> 6 |

#### setAddress24 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 26+ | sym->reg.data.offset & 0x00003f |
| always | - | word 1 \|= (sym->reg.data.offset & 0xffffc0) >> 6 |

#### setImmediate (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | u32 = imm->reg.data.u32 |
| if (code[0] & 0xf) == 0x1 | - | where u64 = imm->reg.data.u64 |
| if (code[0] & 0xf) == 0x1 | 26+ | (u64 >> 44) & 0x3f |
| if (code[0] & 0xf) == 0x1 | - | word 1 \|= 0xc000 \| (u64 >> 50) |
| else if (code[0] & 0xf) == 0x2 | 26+ | u32 & 0x3f |
| else if (code[0] & 0xf) == 0x2 | - | word 1 \|= u32 >> 6 |
| else if (code[0] & 0xf) == 0x3 \|\| (code[0] & 0xf) == 4 | - | u32 &= 0xfffff |
| else if (code[0] & 0xf) == 0x3 \|\| (code[0] & 0xf) == 4 | 26+ | u32 & 0x3f |
| else if (code[0] & 0xf) == 0x3 \|\| (code[0] & 0xf) == 4 | - | word 1 \|= 0xc000 \| (u32 >> 6) |
| otherwise | 26+ | (u32 >> 12) & 0x3f |
| otherwise | - | word 1 \|= 0xc000 \| (u32 >> 18) |

#### setImmediateS8 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where s8 = static_cast<int8_t>(imm->reg.data.s32) |
| always | 26+ | s8 & 0x3f |
| always | 8+ | s8 >> 6 |

#### setPDSTL (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where pred = d >= 0 ? DDATA(def(d)).id : 7 |
| always | 8+ | pred & 3 |
| always | - | word 1 \|= (pred & 4) << (26 - 2) |

#### Form_A (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = opc |
| always | 63:32 | word 1 = opc >> 32 |
| always | - | emitPredicate(i) |
| always | 14+ | register index of def0 |
| always | - | where s1 = 26 |
| if srcExists(2) && src2->reg.file == FILE_MEMORY_CONST | - | s1 = 49 |
| for int s = 0; s < 3 && srcExists(s); ++s; getSrc(s)->reg.file is FILE_MEMORY_CONST | - | word 1 \|= (s == 2) ? 0x8000 : 0x4000 |
| for int s = 0; s < 3 && srcExists(s); ++s; getSrc(s)->reg.file is FILE_MEMORY_CONST | 42+ | getSrc(s)->reg.fileIndex |
| for int s = 0; s < 3 && srcExists(s); ++s; getSrc(s)->reg.file is FILE_MEMORY_CONST | - | setAddress16(src(s)) |
| for int s = 0; s < 3 && srcExists(s); ++s; getSrc(s)->reg.file is FILE_IMMEDIATE | - | setImmediate(i, s) |
| for int s = 0; s < 3 && srcExists(s); ++s; getSrc(s)->reg.file is FILE_GPR | s ? ((s == 2) ? 49 : s1) : 20 | register index of src(s) |
| for int s = 0; s < 3 && srcExists(s); ++s; getSrc(s)->reg.file is default; if op == OP_SELP | 49+ | register index of src(s) |

#### Form_B (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = opc |
| always | 63:32 | word 1 = opc >> 32 |
| always | - | emitPredicate(i) |
| always | 14+ | register index of def0 |
| src0.getFile() is FILE_MEMORY_CONST | - | word 1 \|= 0x4000 \| (src0.get()->reg.fileIndex << 10) |
| src0.getFile() is FILE_MEMORY_CONST | - | setAddress16(src0) |
| src0.getFile() is FILE_IMMEDIATE | - | setImmediate(i, 0) |
| src0.getFile() is FILE_GPR | 26+ | register index of src0 |

#### Form_S (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = opc |
| always | - | where ss2a = 0 |
| if opc == 0x0d \|\| opc == 0x0e | - | ss2a = 2 |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0 |
| if pred | - | emitPredicate(i) |
| for int s = 1; s < 3 && srcExists(s); ++s; if src(s).get()->reg.file == FILE_MEMORY_CONST; src(s).get()->reg.fileIndex is 0 | - | word 0 \|= 0x100 >> ss2a |
| for int s = 1; s < 3 && srcExists(s); ++s; if src(s).get()->reg.file == FILE_MEMORY_CONST; src(s).get()->reg.fileIndex is 1 | - | word 0 \|= 0x200 >> ss2a |
| for int s = 1; s < 3 && srcExists(s); ++s; if src(s).get()->reg.file == FILE_MEMORY_CONST; src(s).get()->reg.fileIndex is 16 | - | word 0 \|= 0x300 >> ss2a |
| for int s = 1; s < 3 && srcExists(s); ++s; if src(s).get()->reg.file == FILE_MEMORY_CONST; if s == 1 | 24+ | getSrc(s)->reg.data.offset |
| for int s = 1; s < 3 && srcExists(s); ++s; if src(s).get()->reg.file == FILE_MEMORY_CONST; otherwise | 6+ | getSrc(s)->reg.data.offset |
| for int s = 1; s < 3 && srcExists(s); ++s; else if src(s).getFile() == FILE_IMMEDIATE | - | setImmediateS8(src(s)) |
| for int s = 1; s < 3 && srcExists(s); ++s; else if src(s).getFile() == FILE_GPR | (s == 1) ? 26 : 8 | register index of src(s) |

#### ShortSrc2 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if src.getFile() == FILE_MEMORY_CONST; src.get()->reg.fileIndex is 0 | 8 | set (word 0 \|= 0x00000100) |
| if src.getFile() == FILE_MEMORY_CONST; src.get()->reg.fileIndex is 1 | 9 | set (word 0 \|= 0x00000200) |
| if src.getFile() == FILE_MEMORY_CONST; src.get()->reg.fileIndex is 16 | 9:8 | set (word 0 \|= 0x00000300) |
| if src.getFile() == FILE_MEMORY_CONST | - | srcAddr32(src, 20, 2) |
| otherwise | 20+ | register index of src |

#### NOP

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x000001e4 |
| always | 63:32 | word 1 = 0x40000000 |
| always | - | emitPredicate(i) |

#### FMAD

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg1 = (src0.mod ^ src1.mod).neg() |
| if encSize == 8; if isLIMM(src1, TYPE_F32) | 63:0 | **emitForm_A base 0x2000000000000002** |
| if encSize == 8; otherwise | 63:0 | **emitForm_A base 0x3000000000000000** |
| if encSize == 8; otherwise; if src2.mod.neg() | 8 | 1 << 8 (word 0) |
| if encSize == 8 | - | roundMode_A(i) |
| if encSize == 8; if neg1 | 9 | 1 << 9 (word 0) |
| if encSize == 8; if saturate | 5 | 1 << 5 (word 0) |
| if encSize == 8; if dnz | 7 | 1 << 7 (word 0) |
| if encSize == 8; else if ftz | 6 | 1 << 6 (word 0) |
| otherwise | 63:0 | **emitForm_S base (src2.getFile() == FILE_MEMORY_CONST) ? 0x2e : 0x0e** |
| otherwise; if neg1 | 4 | 1 << 4 (word 0) |

#### DMAD

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg1 = (src0.mod ^ src1.mod).neg() |
| always | 63:0 | **emitForm_A base 0x2000000000000001** |
| if src2.mod.neg() | 8 | 1 << 8 (word 0) |
| always | - | roundMode_A(i) |
| if neg1 | 9 | 1 << 9 (word 0) |

#### FMUL

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg = (src0.mod ^ src1.mod).neg() |
| if encSize == 8; if isLIMM(src1, TYPE_F32) | 63:0 | **emitForm_A base 0x3000000000000002** |
| if encSize == 8; otherwise | 63:0 | **emitForm_A base 0x5800000000000000** |
| if encSize == 8; otherwise | - | roundMode_A(i) |
| if encSize == 8; otherwise | 49+ | (postFactor > 0) ? (7 - postFactor) : (0 - postFactor) |
| if encSize == 8; if saturate | 5 | 1 << 5 (word 0) |
| if encSize == 8; if dnz | 7 | 1 << 7 (word 0) |
| if encSize == 8; else if ftz | 6 | 1 << 6 (word 0) |
| otherwise | 31:0 | **emitForm_S base 0x000000a8** |

#### DMUL

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg = (src0.mod ^ src1.mod).neg() |
| always | 63:0 | **emitForm_A base 0x5000000000000001** |
| always | - | roundMode_A(i) |
| if neg | 9 | 1 << 9 (word 0) |

#### UMUL

| Condition | Bits | Value |
|---|---|---|
| if encSize == 8; if isLIMM(src1, TYPE_U32) | 63:0 | **emitForm_A base 0x1000000000000002** |
| if encSize == 8; otherwise | 63:0 | **emitForm_A base 0x5000000000000003** |
| if encSize == 8; if subOp == MUL_HIGH | 6 | 1 << 6 (word 0) |
| if encSize == 8; if sType == TYPE_S32 | 5 | 1 << 5 (word 0) |
| if encSize == 8; if dType == TYPE_S32 | 7 | 1 << 7 (word 0) |
| otherwise | 63:0 | **emitForm_S base src1.getFile() == FILE_IMMEDIATE ? 0xaa : 0x2a** |
| otherwise; if sType == TYPE_S32 | 6 | 1 << 6 (word 0) |

#### FADD

| Condition | Bits | Value |
|---|---|---|
| if encSize == 8; if isLIMM(src1, TYPE_F32) | 63:0 | **emitForm_A base 0x2800000000000002** |
| if encSize == 8; if isLIMM(src1, TYPE_F32) | 7+ | src0.mod.abs() |
| if encSize == 8; if isLIMM(src1, TYPE_F32) | 9+ | src0.mod.neg() |
| if encSize == 8; if isLIMM(src1, TYPE_F32); if src1.mod.abs() | - | word 1 &= 0xfdffffff |
| if encSize == 8; otherwise | 63:0 | **emitForm_A base 0x5000000000000000** |
| if encSize == 8; otherwise | - | roundMode_A(i) |
| if encSize == 8; otherwise; if saturate | 49 | 1 << 17 (word 1) |
| if encSize == 8; otherwise | - | emitNegAbs12(i) |
| if encSize == 8; if ftz | 5 | 1 << 5 (word 0) |
| otherwise | 31:0 | **emitForm_S base 0x00000049** |
| otherwise; if src0.mod.neg() | 7 | 1 << 7 (word 0) |

#### DADD

| Condition | Bits | Value |
|---|---|---|
| always | 63:0 | **emitForm_A base 0x4800000000000001** |
| always | - | roundMode_A(i) |
| always | - | emitNegAbs12(i) |

#### UADD

| Condition | Bits | Value |
|---|---|---|
| always | - | where addOp = 0 |
| if src0.mod.neg() | - | addOp \|= 0x200 |
| if src1.mod.neg() | - | addOp \|= 0x100 |
| if encSize == 8; if isLIMM(src1, TYPE_U32) | 63:0 | **emitForm_A base 0x0800000000000002** |
| if encSize == 8; if isLIMM(src1, TYPE_U32); if flagsDef >= 0 | 58 | 1 << 26 (word 1) |
| if encSize == 8; otherwise | 63:0 | **emitForm_A base 0x4800000000000003** |
| if encSize == 8; otherwise; if flagsDef >= 0 | 48 | 1 << 16 (word 1) |
| if encSize == 8 | - | word 0 \|= addOp |
| if encSize == 8; if saturate | 5 | 1 << 5 (word 0) |
| if encSize == 8; if flagsSrc >= 0 | 6 | 1 << 6 (word 0) |
| otherwise | 63:0 | **emitForm_S base (addOp >> 3) \| ((src1.getFile() == FILE_IMMEDIATE) ? 0xac : 0x2c)** |

#### IMAD

| Condition | Bits | Value |
|---|---|---|
| always | - | where addOp = src2.mod.neg() \| ((src0.mod.neg() ^ src1.mod.neg()) << 1) |
| always | 63:0 | **emitForm_A base 0x2000000000000003** |
| always | 8+ | addOp |
| if isSignedType(dType) | 7 | 1 << 7 (word 0) |
| if isSignedType(sType) | 5 | 1 << 5 (word 0) |
| always | 56+ | saturate |
| if flagsDef >= 0 | 48 | 1 << 16 (word 1) |
| if flagsSrc >= 0 | 55 | 1 << 23 (word 1) |
| if subOp == MUL_HIGH | 6 | 1 << 6 (word 0) |

#### SHLADD

| Condition | Bits | Value |
|---|---|---|
| always | - | where addOp = (src0.mod.neg() << 1) \| src2.mod.neg() |
| always | 31:0 | word 0 = 0x00000003 |
| always | 63:32 | word 1 = 0x40000000 \| addOp << 23 |
| always | - | emitPredicate(i) |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0 |
| if flagsDef >= 0 | 48 | 1 << 16 (word 1) |
| always | 5+ | imm->reg.data.u32 |
| src2.getFile() is FILE_GPR | 26+ | register index of src2 |
| src2.getFile() is FILE_MEMORY_CONST | 46 | set (word 1 \|= 0x00004000) |
| src2.getFile() is FILE_MEMORY_CONST | 42+ | src2->reg.fileIndex |
| src2.getFile() is FILE_MEMORY_CONST | - | setAddress16(src2) |
| src2.getFile() is FILE_IMMEDIATE | - | setImmediate(i, 2) |

#### MADSP

| Condition | Bits | Value |
|---|---|---|
| always | 63:0 | **emitForm_A base 0x0000000000000003** |
| if subOp == MADSP_SD | 56:55 | set (word 1 \|= 0x01800000) |
| otherwise | 7+ | subOp & 0x00f |
| otherwise | 1+ | subOp & 0x0f0 |
| otherwise | - | word 0 \|= (subOp & 0x100) >> 3 |
| otherwise | - | word 0 \|= (subOp & 0x200) >> 2 |
| otherwise | 45+ | subOp & 0xc00 |
| if flagsDef >= 0 | 48 | 1 << 16 (word 1) |

#### ISAD

| Condition | Bits | Value |
|---|---|---|
| always | 63:0 | **emitForm_A base 0x3800000000000003** |
| if dType == TYPE_S32 | 5 | 1 << 5 (word 0) |

#### NOT

| Condition | Bits | Value |
|---|---|---|
| if getPredicate() | - | moveSources(1, 1) |
| always | - | setSrc(1, src0) |
| always | 63:0 | **emitForm_A base 0x68000000000001c3** |

#### LogicOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if def0.getFile() == FILE_PREDICATE | 31:0 | word 0 = 0x00000004 \| (subOp << 30) |
| if def0.getFile() == FILE_PREDICATE | 63:32 | word 1 = 0x0c000000 |
| if def0.getFile() == FILE_PREDICATE | - | emitPredicate(i) |
| if def0.getFile() == FILE_PREDICATE | 17+ | register index of def0 |
| if def0.getFile() == FILE_PREDICATE | 20+ | register index of src0 |
| if def0.getFile() == FILE_PREDICATE; if src0.mod == Modifier(NV50_IR_MOD_NOT) | 23 | 1 << 23 (word 0) |
| if def0.getFile() == FILE_PREDICATE | 26+ | register index of src1 |
| if def0.getFile() == FILE_PREDICATE; if src1.mod == Modifier(NV50_IR_MOD_NOT) | 29 | 1 << 29 (word 0) |
| if def0.getFile() == FILE_PREDICATE; if defExists(1) | 14+ | register index of def1 |
| if def0.getFile() == FILE_PREDICATE; otherwise | 16:14 | 7 << 14 (word 0) |
| if def0.getFile() == FILE_PREDICATE; if predSrc != 2 && srcExists(2) | 53+ | subOp |
| if def0.getFile() == FILE_PREDICATE; if predSrc != 2 && srcExists(2) | 49+ | register index of src2 |
| if def0.getFile() == FILE_PREDICATE; if predSrc != 2 && srcExists(2); if src2.mod == Modifier(NV50_IR_MOD_NOT) | 52 | 1 << 20 (word 1) |
| if def0.getFile() == FILE_PREDICATE; otherwise | 51:49 | set (word 1 \|= 0x000e0000) |
| else if encSize == 8; if isLIMM(src1, TYPE_U32) | 63:0 | **emitForm_A base 0x3800000000000002** |
| else if encSize == 8; if isLIMM(src1, TYPE_U32); if flagsDef >= 0 | 58 | 1 << 26 (word 1) |
| else if encSize == 8; otherwise | 63:0 | **emitForm_A base 0x6800000000000003** |
| else if encSize == 8; otherwise; if flagsDef >= 0 | 48 | 1 << 16 (word 1) |
| else if encSize == 8 | 6+ | subOp |
| else if encSize == 8; if flagsSrc >= 0 | 5 | 1 << 5 (word 0) |
| else if encSize == 8; if src0.mod & Modifier(NV50_IR_MOD_NOT) | 9 | 1 << 9 (word 0) |
| else if encSize == 8; if src1.mod & Modifier(NV50_IR_MOD_NOT) | 8 | 1 << 8 (word 0) |
| otherwise | 63:0 | **emitForm_S base (subOp << 5) \| ((src1.getFile() == FILE_IMMEDIATE) ? 0x1d : 0x8d)** |

#### POPC

| Condition | Bits | Value |
|---|---|---|
| always | 63:0 | **emitForm_A base 0x5400000000000004** |
| if src0.mod & Modifier(NV50_IR_MOD_NOT) | 9 | 1 << 9 (word 0) |
| if src1.mod & Modifier(NV50_IR_MOD_NOT) | 8 | 1 << 8 (word 0) |

#### INSBF

| Condition | Bits | Value |
|---|---|---|
| always | 63:0 | **emitForm_A base 0x2800000000000003** |

#### EXTBF

| Condition | Bits | Value |
|---|---|---|
| always | 63:0 | **emitForm_A base 0x7000000000000003** |
| if dType == TYPE_S32 | 5 | 1 << 5 (word 0) |
| if subOp == EXTBF_REV | 8 | 1 << 8 (word 0) |

#### BFIND

| Condition | Bits | Value |
|---|---|---|
| always | 63:0 | **emitForm_B base 0x7800000000000003** |
| if dType == TYPE_S32 | 5 | 1 << 5 (word 0) |
| if src0.mod == Modifier(NV50_IR_MOD_NOT) | 8 | 1 << 8 (word 0) |
| if subOp == BFIND_SAMT | 6 | 1 << 6 (word 0) |

#### PERMT

| Condition | Bits | Value |
|---|---|---|
| always | 63:0 | **emitForm_A base 0x2400000000000004** |
| always | 5+ | subOp |

#### Shift (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if op == OP_SHR | 63:0 | **emitForm_A base 0x5800000000000003** |
| otherwise | 63:0 | **emitForm_A base 0x6000000000000003** |
| if subOp == SHIFT_WRAP | 9 | 1 << 9 (word 0) |

#### PreOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if encSize == 8 | 63:0 | **emitForm_B base 0x6000000000000000** |
| if encSize == 8; if op == OP_PREEX2 | 5 | set (word 0 \|= 0x00000020) |
| if encSize == 8; if src0.mod.abs() | 6 | 1 << 6 (word 0) |
| if encSize == 8; if src0.mod.neg() | 8 | 1 << 8 (word 0) |
| otherwise | 63:0 | **emitForm_S base op == OP_PREEX2 ? 0x74000008 : 0x70000008** |

#### SFnOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if encSize == 8 | 31:0 | word 0 = 0x00000000 \| (subOp << 26) |
| if encSize == 8 | 63:32 | word 1 = 0xc8000000 |
| if encSize == 8 | - | emitPredicate(i) |
| if encSize == 8 | 14+ | register index of def0 |
| if encSize == 8 | 20+ | register index of src0 |
| if encSize == 8; if saturate | 5 | 1 << 5 (word 0) |
| if encSize == 8; if src0.mod.abs() | 7 | 1 << 7 (word 0) |
| if encSize == 8; if src0.mod.neg() | 9 | 1 << 9 (word 0) |
| otherwise | 63:0 | **emitForm_S base 0x80000008 \| (subOp << 26)** |
| otherwise; if src0.mod.abs() | 30 | 1 << 30 (word 0) |

#### MINMAX

| Condition | Bits | Value |
|---|---|---|
| always | - | op = (op == OP_MIN) ? 0x080e000000000000ULL : 0x081e000000000000ULL |
| if ftz | - | op \|= 1 << 5 |
| else if !isFloatType(dType) | - | op \|= isSignedType(dType) ? 0x23 : 0x03 |
| else if !isFloatType(dType) | - | op \|= subOp << 6 |
| if dType == TYPE_F64 | - | op \|= 0x01 |
| always | 63:0 | **emitForm_A base op** |
| always | - | emitNegAbs12(i) |
| if flagsDef >= 0 | 48 | 1 << 16 (word 1) |

#### roundMode_C (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| rnd is ROUND_M | 49 | 1 << 17 (word 1) |
| rnd is ROUND_P | 50 | 2 << 17 (word 1) |
| rnd is ROUND_Z | 50:49 | 3 << 17 (word 1) |
| rnd is ROUND_NI | 7 | 1 << 7 (word 0) |
| rnd is ROUND_MI | 7 | 1 << 7 (word 0) |
| rnd is ROUND_MI | 49 | 1 << 17 (word 1) |
| rnd is ROUND_PI | 7 | 1 << 7 (word 0) |
| rnd is ROUND_PI | 50 | 2 << 17 (word 1) |
| rnd is ROUND_ZI | 7 | 1 << 7 (word 0) |
| rnd is ROUND_ZI | 50:49 | 3 << 17 (word 1) |

#### roundMode_CS (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| rnd is ROUND_M or ROUND_MI | 16 | 1 << 16 (word 0) |
| rnd is ROUND_P or ROUND_PI | 17 | 2 << 16 (word 0) |
| rnd is ROUND_Z or ROUND_ZI | 17:16 | 3 << 16 (word 0) |

#### CVT

| Condition | Bits | Value |
|---|---|---|
| always | - | where f2f = isFloatType(dType) && isFloatType(sType) |
| always | - | where sat = (op == OP_SAT) \|\| saturate |
| always | - | where abs = (op == OP_ABS) \|\| src0.mod.abs() |
| always | - | where neg = (op == OP_NEG) \|\| src0.mod.neg() |
| if op == OP_NEG && dType == TYPE_U32 | - | dType = TYPE_S32 |
| otherwise | - | dType = dType |
| if encSize == 8 | 63:0 | **emitForm_B base 0x1000000000000004** |
| if encSize == 8 | - | roundMode_C(i) |
| if encSize == 8 | 20+ | util_logbase2(typeSizeof(dType)) |
| if encSize == 8 | 23+ | util_logbase2(typeSizeof(sType)) |
| if encSize == 8; if !isFloatType(sType) | 55+ | subOp |
| if encSize == 8; otherwise | 56+ | subOp |
| if encSize == 8; if sat | 5 | set (word 0 \|= 0x00000020) |
| if encSize == 8; if abs | 6 | 1 << 6 (word 0) |
| if encSize == 8; if neg && op != OP_ABS | 8 | 1 << 8 (word 0) |
| if encSize == 8; if ftz | 55 | 1 << 23 (word 1) |
| if encSize == 8; if isSignedIntType(dType) | 7 | set (word 0 \|= 0x00000080) |
| if encSize == 8; if isSignedIntType(sType) | 9 | set (word 0 \|= 0x00000200) |
| if encSize == 8; if isFloatType(dType); if !isFloatType(sType) | 59 | set (word 1 \|= 0x08000000) |
| if encSize == 8; otherwise; if isFloatType(sType) | 58 | set (word 1 \|= 0x04000000) |
| if encSize == 8; otherwise; otherwise | 59:58 | set (word 1 \|= 0x0c000000) |
| otherwise; if op == OP_CEIL \|\| op == OP_FLOOR \|\| op == OP_TRUNC | 31:0 | word 0 = 0x00000298 |
| otherwise; else if isFloatType(dType); if isFloatType(sType) | 31:0 | word 0 = 0x00000098 |
| otherwise; else if isFloatType(dType); otherwise | 31:0 | word 0 = 0x088 \| (isSignedType(sType) ? (1 << 8) : 0) |
| otherwise; otherwise | 31:0 | word 0 = 0x288 \| (isSignedType(sType) ? (1 << 8) : 0) |
| otherwise; if neg | 16 | 1 << 16 (word 0) |
| otherwise; if sat | 18 | 1 << 18 (word 0) |
| otherwise; if abs | 19 | 1 << 19 (word 0) |
| otherwise | - | roundMode_CS(i) |

#### SET

| Condition | Bits | Value |
|---|---|---|
| always | - | where lo = 0 |
| if sType == TYPE_F64 | - | lo = 0x1 |
| else if !isFloatType(sType) | - | lo = 0x3 |
| if isSignedIntType(sType) | - | lo \|= 0x20 |
| if isFloatType(dType); if isFloatType(sType) | - | lo \|= 0x20 |
| if isFloatType(dType); otherwise | - | lo \|= 0x80 |
| op is OP_SET_AND | - | hi = 0x10000000 |
| op is OP_SET_OR | - | hi = 0x10200000 |
| op is OP_SET_XOR | - | hi = 0x10400000 |
| op is default | - | hi = 0x100e0000 |
| always | 63:0 | **emitForm_A base (static_cast<uint64_t>(hi) << 32) \| lo** |
| if op != OP_SET | 32 + 17 | register index of src2 |
| if def0.getFile() == FILE_PREDICATE | - | word 0 &= ~0xfc000 |
| if def0.getFile() == FILE_PREDICATE | 17+ | register index of def0 |
| if def0.getFile() == FILE_PREDICATE; if defExists(1) | 14+ | register index of def1 |
| if def0.getFile() == FILE_PREDICATE; otherwise | 16:14 | set (word 0 \|= 0x0001c000) |
| if ftz | 59 | 1 << 27 (word 1) |
| if flagsSrc >= 0 | 6 | 1 << 6 (word 0) |
| always | - | emitCondCode(setCond, 32 + 23) |
| always | - | emitNegAbs12(i) |

#### SLCT

| Condition | Bits | Value |
|---|---|---|
| dType is TYPE_S32 | - | op = HEX64(30000000, 00000023) |
| dType is TYPE_U32 | - | op = HEX64(30000000, 00000003) |
| dType is TYPE_F32 | - | op = HEX64(38000000, 00000000) |
| dType is default | - | op = 0 |
| always | 63:0 | **emitForm_A base op** |
| always | - | where cc = setCond |
| if src2.mod.neg() | - | cc = reverseCondCode(cc) |
| always | - | emitCondCode(cc, 32 + 23) |
| if ftz | 5 | 1 << 5 (word 0) |

#### SELP

| Condition | Bits | Value |
|---|---|---|
| always | 63:0 | **emitForm_A base 0x2000000000000004** |
| if src2.mod & Modifier(NV50_IR_MOD_NOT) | 52 | 1 << 20 (word 1) |
| if subOp >= 1 | - | addInterp(subOp - 1, 0, nvc0_selpFlip) |

#### TEXBAR

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000006 \| (subOp << 26) |
| always | 63:32 | word 1 = 0xf0000000 |
| always | - | emitPredicate(i) |
| always | - | emitCondCode(flagsSrc >= 0 ? cc : CC_ALWAYS, 5) |

#### TEXCSAA

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000086 |
| always | 63:32 | word 1 = 0xd0000000 |
| always | - | word 1 \|= tex.r |
| always | 40+ | tex.s |
| if tex.liveOnly | 9 | 1 << 9 (word 0) |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0 |

#### TEX

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000006 |
| if isNextIndependentTex(i) | 7 | set (word 0 \|= 0x00000080) |
| otherwise | 8 | set (word 0 \|= 0x00000100) |
| if tex.liveOnly | 9 | 1 << 9 (word 0) |
| op is OP_TEX | 63:32 | word 1 = 0x80000000 |
| op is OP_TXB | 63:32 | word 1 = 0x84000000 |
| op is OP_TXL | 63:32 | word 1 = 0x86000000 |
| op is OP_TXF | 63:32 | word 1 = 0x90000000 |
| op is OP_TXG | 63:32 | word 1 = 0xa0000000 |
| op is OP_TXLQ | 63:32 | word 1 = 0xb0000000 |
| op is OP_TXD | 63:32 | word 1 = 0xe0000000 |
| if op == OP_TXF; if !tex.levelZero | 57 | set (word 1 \|= 0x02000000) |
| else if tex.levelZero | 57 | set (word 1 \|= 0x02000000) |
| if op != OP_TXD && tex.derivAll | 45 | 1 << 13 (word 1) |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0 |
| always | - | emitPredicate(i) |
| if op == OP_TXG | 5+ | tex.gatherComp |
| always | 46+ | tex.mask |
| always | - | word 1 \|= tex.r |
| always | 40+ | tex.s |
| if tex.rIndirectSrc >= 0 \|\| tex.sIndirectSrc >= 0 | 50 | 1 << 18 (word 1) |
| always | 52+ | tex.target.getDim() - 1 |
| if tex.target.isArray() | 51 | 1 << 19 (word 1) |
| if tex.target.isShadow() | 56 | 1 << 24 (word 1) |
| always | - | where src1 = (predSrc == 1) ? 2 : 1 |
| if srcExists(src1) && src(src1).getFile() == FILE_IMMEDIATE; if op == OP_TXL | - | word 1 &= ~(1 << 26) |
| if srcExists(src1) && src(src1).getFile() == FILE_IMMEDIATE; else if op == OP_TXF | - | word 1 &= ~(1 << 25) |
| if tex.target == TEX_TARGET_2D_MS \|\| tex.target == TEX_TARGET_2D_MS_ARRAY | 55 | 1 << 23 (word 1) |
| if tex.useOffsets == 1 | 54 | 1 << 22 (word 1) |
| if tex.useOffsets == 4 | 55 | 1 << 23 (word 1) |
| always | 26+ | register index of i |

#### TXQ

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000086 |
| always | 63:32 | word 1 = 0xc0000000 |
| tex.query is TXQ_DIMS |  | 0 << 22 (word 1) |
| tex.query is TXQ_TYPE | 54 | 1 << 22 (word 1) |
| tex.query is TXQ_SAMPLE_POSITION | 55 | 2 << 22 (word 1) |
| tex.query is TXQ_FILTER | 55:54 | 3 << 22 (word 1) |
| tex.query is TXQ_LOD | 56 | 4 << 22 (word 1) |
| tex.query is TXQ_BORDER_COLOUR | 54, 56 | 5 << 22 (word 1) |
| always | 46+ | tex.mask |
| always | - | word 1 \|= tex.r |
| always | 40+ | tex.s |
| if tex.sIndirectSrc >= 0 \|\| tex.rIndirectSrc >= 0 | 50 | 1 << 18 (word 1) |
| always | - | where src1 = (predSrc == 1) ? 2 : 1 |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0 |
| always | 26+ | register index of i |
| always | - | emitPredicate(i) |

#### QUADOP

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000200 \| (laneMask << 6) |
| always | 63:32 | word 1 = 0x48000000 \| qOp |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0 |
| always | 26+ | register index of (srcExists(1) && predSrc != 1) ? src1 : src0 |
| always | - | emitPredicate(i) |

#### Flow (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000007 |
| op is OP_BRA | 63:32 | word 1 = f->absolute ? 0x00000000 : 0x40000000 |
| op is OP_BRA; if srcExists(0) && src0.getFile() == FILE_MEMORY_CONST | 14 | set (word 0 \|= 0x00004000) |
| op is OP_BRA | - | mask = 3 |
| op is OP_CALL | 63:32 | word 1 = f->absolute ? 0x10000000 : 0x50000000 |
| op is OP_CALL; if f->indirect | 14 | set (word 0 \|= 0x00004000) |
| op is OP_CALL | - | mask = 2 |
| op is OP_EXIT | 63:32 | word 1 = 0x80000000 |
| op is OP_EXIT | - | mask = 1 |
| op is OP_RET | 63:32 | word 1 = 0x90000000 |
| op is OP_RET | - | mask = 1 |
| op is OP_DISCARD | 63:32 | word 1 = 0x98000000 |
| op is OP_DISCARD | - | mask = 1 |
| op is OP_BREAK | 63:32 | word 1 = 0xa8000000 |
| op is OP_BREAK | - | mask = 1 |
| op is OP_CONT | 63:32 | word 1 = 0xb0000000 |
| op is OP_CONT | - | mask = 1 |
| op is OP_JOINAT | 63:32 | word 1 = 0x60000000 |
| op is OP_JOINAT | - | mask = 2 |
| op is OP_PREBREAK | 63:32 | word 1 = 0x68000000 |
| op is OP_PREBREAK | - | mask = 2 |
| op is OP_PRECONT | 63:32 | word 1 = 0x70000000 |
| op is OP_PRECONT | - | mask = 2 |
| op is OP_PRERET | 63:32 | word 1 = 0x78000000 |
| op is OP_PRERET | - | mask = 2 |
| op is OP_QUADON | 63:32 | word 1 = 0xc0000000 |
| op is OP_QUADON | - | mask = 0 |
| op is OP_QUADPOP | 63:32 | word 1 = 0xc8000000 |
| op is OP_QUADPOP | - | mask = 0 |
| op is OP_BRKPT | 63:32 | word 1 = 0xd0000000 |
| op is OP_BRKPT | - | mask = 0 |
| if mask & 1 | - | emitPredicate(i) |
| if mask & 1; if flagsSrc < 0 | 8:5 | set (word 0 \|= 0x000001e0) |
| if f->allWarp | 15 | 1 << 15 (word 0) |
| if f->limit | 16 | 1 << 16 (word 0) |
| if f->indirect; if code[0] & 0x4000 | - | setAddress16(src0) |
| if f->indirect; if code[0] & 0x4000 | 42+ | src0->reg.fileIndex |
| if f->indirect; if code[0] & 0x4000; if f->op == OP_BRA | 20+ | register index of f->src0.getIndirect(0) |
| if f->indirect; otherwise | 20+ | register index of f |
| if f->op == OP_CALL; else if f->builtin | - | where pcAbs = targNVC0->getBuiltinOffset(f->target.builtin) |
| if f->op == OP_CALL; else if f->builtin | - | addReloc(RelocEntry::TYPE_BUILTIN, 0, pcAbs, 0xfc000000, 26) |
| if f->op == OP_CALL; else if f->builtin | - | addReloc(RelocEntry::TYPE_BUILTIN, 1, pcAbs, 0x03ffffff, -6) |
| if f->op == OP_CALL; otherwise | - | where pcRel = f->target.fn->binPos - (codeSize + 8) |
| if f->op == OP_CALL; otherwise | 26+ | pcRel & 0x3f |
| if f->op == OP_CALL; otherwise | - | word 1 \|= (pcRel >> 6) & 0x3ffff |
| else if mask & 2 | - | where pcRel = f->target.bb->binPos - (codeSize + 8) |
| else if mask & 2; if writeIssueDelays && !(f->target.bb->binPos & 0x3f) | - | pcRel += 8 |
| else if mask & 2 | 26+ | pcRel & 0x3f |
| else if mask & 2 | - | word 1 \|= (pcRel >> 6) & 0x3ffff |

#### BAR

| Condition | Bits | Value |
|---|---|---|
| subOp is BAR_ARRIVE | 31:0 | word 0 = 0x00000084 |
| subOp is BAR_RED_AND | 31:0 | word 0 = 0x00000024 |
| subOp is BAR_RED_OR | 31:0 | word 0 = 0x00000044 |
| subOp is BAR_RED_POPC | 31:0 | word 0 = 0x00000004 |
| subOp is default | 31:0 | word 0 = 0x00000004 |
| always | 63:32 | word 1 = 0x50000000 |
| always | 19:14 | 63 << 14 (word 0) |
| always | 55:53 | 7 << 21 (word 1) |
| always | - | emitPredicate(i) |
| if src0.getFile() == FILE_GPR | 20+ | register index of src0 |
| otherwise | 20+ | imm->reg.data.u32 |
| otherwise | 47 | set (word 1 \|= 0x00008000) |
| if src1.getFile() == FILE_GPR | 26+ | register index of src1 |
| otherwise | 26+ | imm->reg.data.u32 |
| otherwise | - | word 1 \|= imm->reg.data.u32 >> 6 |
| otherwise | 46 | set (word 1 \|= 0x00004000) |
| if srcExists(2) && (predSrc != 2) | 32 + 17 | register index of src2 |
| if srcExists(2) && (predSrc != 2); if src2.mod == Modifier(NV50_IR_MOD_NOT) | 52 | 1 << 20 (word 1) |
| otherwise | 51:49 | 7 << 17 (word 1) |
| if defExists(0); if def0.getFile() == FILE_GPR | - | rDef = def0 |
| if defExists(0); otherwise | - | pDef = def0 |
| if defExists(0); if defExists(1); if def1.getFile() == FILE_GPR | - | rDef = def1 |
| if defExists(0); if defExists(1); otherwise | - | pDef = def1 |
| if rDef | - | word 0 &= ~(63 << 14) |
| if rDef | 14+ | register index of rDef |
| if pDef | - | word 1 &= ~(7 << 21) |
| if pDef | 32 + 21 | register index of pDef |

#### AFETCH

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000006 |
| always | 63:32 | word 1 = 0x0c000000 \| (src0.get()->reg.data.offset & 0x7ff) |
| if src0->reg.file == FILE_SHADER_OUTPUT | 9 | set (word 0 \|= 0x00000200) |
| always | - | emitPredicate(i) |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0.getIndirect(0) |

#### PFETCH

| Condition | Bits | Value |
|---|---|---|
| always | - | where prim = src0.get()->reg.data.u32 |
| always | 31:0 | word 0 = 0x00000006 \| ((prim & 0x3f) << 26) |
| always | 63:32 | word 1 = 0x00000000 \| (prim >> 6) |
| always | - | emitPredicate(i) |
| always | - | where src1 = (predSrc == 1) ? 2 : 1 |
| always | 14+ | register index of def0 |
| always | 20+ | register index of i |

#### VFETCH

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000006 |
| always | 63:32 | word 1 = 0x06000000 \| src0.get()->reg.data.offset |
| if perPatch | 8 | set (word 0 \|= 0x00000100) |
| if src0->reg.file == FILE_SHADER_OUTPUT | 9 | set (word 0 \|= 0x00000200) |
| always | - | emitPredicate(i) |
| always | 5+ | (def0->reg.size / 4) - 1 |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0.getIndirect(0) |
| always | 26+ | register index of src0.getIndirect(1) |

#### EXPORT

| Condition | Bits | Value |
|---|---|---|
| always | - | where size = typeSizeof(dType) |
| always | 31:0 | word 0 = 0x00000006 \| ((size / 4 - 1) << 5) |
| always | 63:32 | word 1 = 0x0a000000 \| src0.get()->reg.data.offset |
| if perPatch | 8 | set (word 0 \|= 0x00000100) |
| always | - | emitPredicate(i) |
| always | 20+ | register index of src0.getIndirect(0) |
| always | 32 + 17 | register index of src0.getIndirect(1) |
| always | 26+ | register index of src1 |

#### OUT

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000006 |
| always | 63:32 | word 1 = 0x1c000000 |
| always | - | emitPredicate(i) |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0 |
| if op == OP_EMIT | 5 | 1 << 5 (word 0) |
| if op == OP_RESTART \|\| subOp == EMIT_RESTART | 6 | 1 << 6 (word 0) |
| if src1.getFile() == FILE_IMMEDIATE | - | where stream = SDATA(src1).u32 |
| if src1.getFile() == FILE_IMMEDIATE; if stream | 47:46 | set (word 1 \|= 0x0000c000) |
| if src1.getFile() == FILE_IMMEDIATE; if stream | 26+ | stream |
| if src1.getFile() == FILE_IMMEDIATE; otherwise | 26+ | register index of NULL |
| otherwise | 26+ | register index of src1 |

#### InterpMode (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if encSize == 8 | 6+ | ipa |
| otherwise; if getInterpMode() == NV50_IR_INTERP_SC | 7 | set (word 0 \|= 0x00000080) |

#### INTERP

| Condition | Bits | Value |
|---|---|---|
| always | - | where base = src0->reg.data.offset |
| if encSize == 8 | 31:0 | word 0 = 0x00000000 |
| if encSize == 8 | 63:32 | word 1 = 0xc0000000 \| (base & 0xffff) |
| if encSize == 8; if saturate | 5 | 1 << 5 (word 0) |
| if encSize == 8; if op == OP_PINTERP | 26+ | register index of src1 |
| if encSize == 8; if op == OP_PINTERP | - | addInterp(ipa, SDATA(src1).id, nvc0_interpApply) |
| if encSize == 8; otherwise | 31:26 | 63 << 26 (word 0) |
| if encSize == 8; otherwise | - | addInterp(ipa, 0x3f, nvc0_interpApply) |
| if encSize == 8 | 20+ | register index of src0.getIndirect(0) |
| otherwise | 31:0 | word 0 = 0x00000009 \| ((base & 0xc) << 6) \| ((base >> 4) << 26) |
| otherwise | 20+ | register index of src1 |
| always | - | emitInterpMode(i) |
| always | - | emitPredicate(i) |
| always | 14+ | register index of def0 |
| if getSampleMode() == NV50_IR_INTERP_OFFSET | 32 + 17 | register index of src(op == OP_PINTERP ? 2 : 1) |
| otherwise | 54:49 | 63 << 17 (word 1) |

#### LoadStoreType (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| ty is TYPE_U8 | - | val = 0x00 |
| ty is TYPE_S8 | - | val = 0x20 |
| ty is TYPE_F16 or TYPE_U16 | - | val = 0x40 |
| ty is TYPE_S16 | - | val = 0x60 |
| ty is TYPE_F32 or TYPE_U32 or TYPE_S32 | - | val = 0x80 |
| ty is TYPE_F64 or TYPE_U64 or TYPE_S64 | - | val = 0xa0 |
| ty is TYPE_B128 | - | val = 0xc0 |
| ty is default | - | val = 0x80 |
| always | - | word 0 \|= val |

#### CachingMode (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| c is CACHE_CA | - | val = 0x000 |
| c is CACHE_CG | - | val = 0x100 |
| c is CACHE_CS | - | val = 0x200 |
| c is CACHE_CV | - | val = 0x300 |
| c is default | - | val = 0 |
| always | - | word 0 \|= val |

#### STORE

| Condition | Bits | Value |
|---|---|---|
| src0.getFile() is FILE_MEMORY_GLOBAL | - | opc = 0x90000000 |
| src0.getFile() is FILE_MEMORY_LOCAL | - | opc = 0xc8000000 |
| src0.getFile() is FILE_MEMORY_SHARED; if subOp == STORE_UNLOCKED; if targ->getChipset() >= NVISA_GK104_CHIPSET | - | opc = 0xb8000000 |
| src0.getFile() is FILE_MEMORY_SHARED; if subOp == STORE_UNLOCKED; otherwise | - | opc = 0xcc000000 |
| src0.getFile() is FILE_MEMORY_SHARED; otherwise | - | opc = 0xc9000000 |
| src0.getFile() is default | - | opc = 0 |
| always | 31:0 | word 0 = 0x00000005 |
| always | 63:32 | word 1 = opc |
| if targ->getChipset() >= NVISA_GK104_CHIPSET; if src0.getFile() == FILE_MEMORY_SHARED && subOp == STORE_UNLOCKED | - | setPDSTL(i, 0) |
| always | - | setAddressByFile(src0) |
| always | 14+ | register index of src1 |
| always | 20+ | register index of src0.getIndirect(0) |
| if uses64bitAddress(i) | 58 | 1 << 26 (word 1) |
| always | - | emitPredicate(i) |
| always | - | emitLoadStoreType(dType) |
| always | - | emitCachingMode(cache) |

#### LOAD

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000005 |
| src0.getFile() is FILE_MEMORY_GLOBAL | - | opc = 0x80000000 |
| src0.getFile() is FILE_MEMORY_LOCAL | - | opc = 0xc0000000 |
| src0.getFile() is FILE_MEMORY_SHARED; if subOp == LOAD_LOCKED; if targ->getChipset() >= NVISA_GK104_CHIPSET | - | opc = 0xa8000000 |
| src0.getFile() is FILE_MEMORY_SHARED; if subOp == LOAD_LOCKED; otherwise | - | opc = 0xc4000000 |
| src0.getFile() is FILE_MEMORY_SHARED; otherwise | - | opc = 0xc1000000 |
| src0.getFile() is FILE_MEMORY_CONST; if !src0.isIndirect(0) && typeSizeof(dType) == 4 | - | emitMOV(i) |
| src0.getFile() is FILE_MEMORY_CONST | - | opc = 0x14000000 \| (src0.get()->reg.fileIndex << 10) |
| src0.getFile() is FILE_MEMORY_CONST | 31:0 | word 0 = 0x00000006 \| (subOp << 8) |
| src0.getFile() is default | - | opc = 0 |
| always | 63:32 | word 1 = opc |
| always | - | where r = 0, p = -1 |
| if src0.getFile() == FILE_MEMORY_SHARED; if subOp == LOAD_LOCKED; if def0.getFile() == FILE_PREDICATE | - | r = -1 |
| if src0.getFile() == FILE_MEMORY_SHARED; if subOp == LOAD_LOCKED; if def0.getFile() == FILE_PREDICATE | - | p = 0 |
| if src0.getFile() == FILE_MEMORY_SHARED; if subOp == LOAD_LOCKED; else if defExists(1) | - | p = 1 |
| if r >= 0 | 14+ | register index of def(r) |
| otherwise | 19:14 | 63 << 14 (word 0) |
| if p >= 0; if targ->getChipset() >= NVISA_GK104_CHIPSET | - | setPDSTL(i, p) |
| if p >= 0; otherwise | 32 + 18 | register index of def(p) |
| always | - | setAddressByFile(src0) |
| always | 20+ | register index of src0.getIndirect(0) |
| if uses64bitAddress(i) | 58 | 1 << 26 (word 1) |
| always | - | emitPredicate(i) |
| always | - | emitLoadStoreType(dType) |
| always | - | emitCachingMode(cache) |

#### MOV

| Condition | Bits | Value |
|---|---|---|
| if def0.getFile() == FILE_PREDICATE; if src0.getFile() == FILE_GPR | 31:0 | word 0 = 0xfc01c003 |
| if def0.getFile() == FILE_PREDICATE; if src0.getFile() == FILE_GPR | 63:32 | word 1 = 0x1a8e0000 |
| if def0.getFile() == FILE_PREDICATE; if src0.getFile() == FILE_GPR | 20+ | register index of src0 |
| if def0.getFile() == FILE_PREDICATE; otherwise | 31:0 | word 0 = 0x0001c004 |
| if def0.getFile() == FILE_PREDICATE; otherwise | 63:32 | word 1 = 0x0c0e0000 |
| if def0.getFile() == FILE_PREDICATE; otherwise; if src0.getFile() == FILE_IMMEDIATE | 22:20 | 7 << 20 (word 0) |
| if def0.getFile() == FILE_PREDICATE; otherwise; if src0.getFile() == FILE_IMMEDIATE; if !src0->reg.data.u32 | 23 | 1 << 23 (word 0) |
| if def0.getFile() == FILE_PREDICATE; otherwise; otherwise | 20+ | register index of src0 |
| if def0.getFile() == FILE_PREDICATE | 17+ | register index of def0 |
| if def0.getFile() == FILE_PREDICATE | - | emitPredicate(i) |
| else if src0.getFile() == FILE_SYSTEM_VALUE | - | where sr = getSRegEncoding(src0) |
| else if src0.getFile() == FILE_SYSTEM_VALUE; if encSize == 8 | 31:0 | word 0 = 0x00000004 \| (sr << 26) |
| else if src0.getFile() == FILE_SYSTEM_VALUE; if encSize == 8 | 63:32 | word 1 = 0x2c000000 |
| else if src0.getFile() == FILE_SYSTEM_VALUE; otherwise | 31:0 | word 0 = 0x40000008 \| (sr << 20) |
| else if src0.getFile() == FILE_SYSTEM_VALUE | 14+ | register index of def0 |
| else if src0.getFile() == FILE_SYSTEM_VALUE | - | emitPredicate(i) |
| else if encSize == 8; if src0.getFile() == FILE_IMMEDIATE | - | opc = HEX64(18000000, 000001e2) |
| else if encSize == 8; else if src0.getFile() == FILE_PREDICATE | - | opc = HEX64(080e0000, 1c000004) |
| else if encSize == 8; otherwise | - | opc = HEX64(28000000, 00000004) |
| else if encSize == 8; if src0.getFile() != FILE_PREDICATE | - | opc \|= lanes << 5 |
| else if encSize == 8 | 63:0 | **emitForm_B base opc** |
| else if encSize == 8; if src0.getFile() == FILE_PREDICATE | 20+ | register index of src0 |
| otherwise; if src0.getFile() == FILE_IMMEDIATE | - | imm = SDATA(src0).u32 |
| otherwise; if src0.getFile() == FILE_IMMEDIATE; if imm & 0xfff00000 | 31:0 | word 0 = 0x00000318 \| imm |
| otherwise; if src0.getFile() == FILE_IMMEDIATE; otherwise | 31:0 | word 0 = 0x00000118 \| (imm << 20) |
| otherwise; otherwise | 31:0 | word 0 = 0x00000028 |
| otherwise; otherwise | - | emitShortSrc2(src0) |
| otherwise | 14+ | register index of def0 |
| otherwise | - | emitPredicate(i) |

#### ATOM

| Condition | Bits | Value |
|---|---|---|
| always | - | where hasDst = defExists(0) |
| always | - | where casOrExch = subOp == ATOM_EXCH \|\| subOp == ATOM_CAS |
| if dType == TYPE_U64; subOp is ATOM_ADD | 31:0 | word 0 = 0x00000205 |
| if dType == TYPE_U64; subOp is ATOM_ADD; if hasDst | 63:32 | word 1 = 0x507e0000 |
| if dType == TYPE_U64; subOp is ATOM_ADD; otherwise | 63:32 | word 1 = 0x10000000 |
| if dType == TYPE_U64; subOp is ATOM_EXCH | 31:0 | word 0 = 0x00000305 |
| if dType == TYPE_U64; subOp is ATOM_EXCH | 63:32 | word 1 = 0x507e0000 |
| if dType == TYPE_U64; subOp is ATOM_CAS | 31:0 | word 0 = 0x00000325 |
| if dType == TYPE_U64; subOp is ATOM_CAS | 63:32 | word 1 = 0x50000000 |
| else if dType == TYPE_U32; subOp is ATOM_EXCH | 31:0 | word 0 = 0x00000105 |
| else if dType == TYPE_U32; subOp is ATOM_EXCH | 63:32 | word 1 = 0x507e0000 |
| else if dType == TYPE_U32; subOp is ATOM_CAS | 31:0 | word 0 = 0x00000125 |
| else if dType == TYPE_U32; subOp is ATOM_CAS | 63:32 | word 1 = 0x50000000 |
| else if dType == TYPE_U32; subOp is default | 31:0 | word 0 = 0x5 \| (subOp << 5) |
| else if dType == TYPE_U32; subOp is default; if hasDst | 63:32 | word 1 = 0x507e0000 |
| else if dType == TYPE_U32; subOp is default; otherwise | 63:32 | word 1 = 0x10000000 |
| else if dType == TYPE_S32 | 31:0 | word 0 = 0x205 \| (subOp << 5) |
| else if dType == TYPE_S32; if hasDst | 63:32 | word 1 = 0x587e0000 |
| else if dType == TYPE_S32; otherwise | 63:32 | word 1 = 0x18000000 |
| else if dType == TYPE_F32 | 31:0 | word 0 = 0x00000205 |
| else if dType == TYPE_F32; if hasDst | 63:32 | word 1 = 0x687e0000 |
| else if dType == TYPE_F32; otherwise | 63:32 | word 1 = 0x28000000 |
| always | - | emitPredicate(i) |
| always | 14+ | register index of src1 |
| if hasDst | 32 + 11 | register index of def0 |
| else if casOrExch | 48:43 | 63 << 11 (word 1) |
| if hasDst \|\| casOrExch | - | where offset = SDATA(src0).offset |
| if hasDst \|\| casOrExch | 26+ | offset |
| if hasDst \|\| casOrExch | - | word 1 \|= (offset & 0x1ffc0) >> 6 |
| if hasDst \|\| casOrExch | 38+ | offset & 0xe0000 |
| otherwise | - | srcAddr32(src0, 26, 0) |
| if getIndirect(0, 0) | 20+ | register index of getIndirect(0, 0) |
| if getIndirect(0, 0); if getIndirect(0, 0)->reg.size == 8 | 58 | 1 << 26 (word 1) |
| otherwise | 25:20 | 63 << 20 (word 0) |
| if subOp == ATOM_CAS | 49+ | SDATA(src1).id + 1 |

#### MEMBAR

| Condition | Bits | Value |
|---|---|---|
| MEMBAR_SCOPE(subOp) is MEMBAR_CTA | 31:0 | word 0 = 0x00000005 |
| MEMBAR_SCOPE(subOp) is MEMBAR_GL | 31:0 | word 0 = 0x00000025 |
| MEMBAR_SCOPE(subOp) is default | 31:0 | word 0 = 0x00000045 |
| always | 63:32 | word 1 = 0xe0000000 |
| always | - | emitPredicate(i) |

#### CCTL

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000005 \| (subOp << 5) |
| if src0.getFile() == FILE_MEMORY_GLOBAL | 63:32 | word 1 = 0x98000000 |
| if src0.getFile() == FILE_MEMORY_GLOBAL | - | srcAddr32(src0, 28, 2) |
| otherwise | 63:32 | word 1 = 0xd0000000 |
| otherwise | - | setAddress24(src0) |
| if uses64bitAddress(i) | 58 | 1 << 26 (word 1) |
| always | 20+ | register index of src0.getIndirect(0) |
| always | - | emitPredicate(i) |
| always | 14+ | register index of i |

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
| always | 5+ | m |
| if subOp & SUCLAMP_2D | 48 | 1 << 16 (word 1) |

#### SUCalc (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if srcExists(2) | - | imm = src2->asImm() |
| if srcExists(2); if imm | - | setSrc(2, NULL) |
| op is OP_SUCLAMP | - | opc = HEX64(58000000, 00000004) |
| op is OP_SUBFM | - | opc = HEX64(5c000000, 00000004) |
| op is OP_SUEAU | - | opc = HEX64(60000000, 00000004) |
| always | 63:0 | **emitForm_A base opc** |
| if op == OP_SUCLAMP; if dType == TYPE_S32 | 9 | 1 << 9 (word 0) |
| if op == OP_SUCLAMP | - | emitSUCLAMPMode(subOp) |
| if op == OP_SUBFM && subOp == SUBFM_3D | 48 | 1 << 16 (word 1) |
| if op != OP_SUEAU; if def0.getFile() == FILE_PREDICATE | 19:14 | 63 << 14 (word 0) |
| if op != OP_SUEAU; if def0.getFile() == FILE_PREDICATE | 55+ | def0.id |
| if op != OP_SUEAU; else if defExists(1) | 55+ | def1.id |
| if op != OP_SUEAU; otherwise | 57:55 | 7 << 23 (word 1) |
| if imm | - | setSrc(2, imm) |
| if imm | 49+ | imm->reg.data.u32 & 0x3f |

#### SUGType (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| ty is TYPE_S32 | 45 | 1 << 13 (word 1) |
| ty is TYPE_U8 | 46 | 2 << 13 (word 1) |
| ty is TYPE_S8 | 46:45 | 3 << 13 (word 1) |

#### setSUConst16 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where offset = getSrc(s)->reg.data.offset |
| always | 53 | 1 << 21 (word 1) |
| always | 24+ | offset |
| always | - | word 1 \|= offset >> 8 |
| always | 40+ | getSrc(s)->reg.fileIndex |

#### setSUPred (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if !srcExists(s) \|\| (predSrc == s) | 51:49 | 7 << 17 (word 1) |
| otherwise; if src(s).mod == Modifier(NV50_IR_MOD_NOT) | 52 | 1 << 20 (word 1) |
| otherwise | 32 + 17 | register index of src(s) |

#### SULDGB

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000005 |
| always | 63:32 | word 1 = 0xd4000000 \| (subOp << 15) |
| always | - | emitLoadStoreType(dType) |
| always | - | emitSUGType(sType) |
| always | - | emitCachingMode(cache) |
| always | - | emitPredicate(i) |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0 |
| if src1.getFile() == FILE_GPR | 26+ | register index of src1 |
| otherwise | - | setSUConst16(i, 1) |
| always | - | setSUPred(i, 2) |

#### SUSTGx (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000005 |
| always | 63:32 | word 1 = 0xdc000000 \| (subOp << 15) |
| if op == OP_SUSTP | 54+ | tex.mask |
| otherwise | - | emitLoadStoreType(dType) |
| always | - | emitSUGType(sType) |
| always | - | emitCachingMode(cache) |
| always | - | emitPredicate(i) |
| always | 20+ | register index of src0 |
| if src1.getFile() == FILE_GPR | 26+ | register index of src1 |
| otherwise | - | setSUConst16(i, 1) |
| always | 14+ | register index of src3 |
| always | - | setSUPred(i, 2) |

#### SUAddr (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if tex.rIndirectSrc < 0 | 46 | set (word 1 \|= 0x00004000) |
| if tex.rIndirectSrc < 0 | 26+ | tex.r |
| otherwise | 26+ | register index of i |

#### SUDim (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 44+ | tex.target.getDim() - 1 |
| if tex.target.isArray() \|\| tex.target.isCube() \|\| tex.target.getDim() == 3 | 45:44 | 3 << 12 (word 1) |
| always | 20+ | register index of src0 |

#### SULEA

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000005 |
| always | 63:32 | word 1 = 0xf0000000 |
| always | - | emitPredicate(i) |
| always | - | emitLoadStoreType(sType) |
| always | 14+ | register index of def0 |
| if defExists(1) | 32 + 22 | register index of def1 |
| otherwise | 56:54 | 7 << 22 (word 1) |
| always | - | emitSUAddr(i) |
| always | - | emitSUDim(i) |

#### SULDB

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000005 |
| always | 63:32 | word 1 = 0xd4000000 \| (subOp << 15) |
| always | - | emitPredicate(i) |
| always | - | emitLoadStoreType(dType) |
| always | 14+ | register index of def0 |
| always | - | emitCachingMode(cache) |
| always | - | emitSUAddr(i) |
| always | - | emitSUDim(i) |

#### SUSTx (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000005 |
| always | 63:32 | word 1 = 0xdc000000 \| (subOp << 15) |
| if op == OP_SUSTP | 49+ | tex.mask |
| otherwise | - | emitLoadStoreType(dType) |
| always | - | emitPredicate(i) |
| always | 14+ | register index of src1 |
| always | - | emitCachingMode(cache) |
| always | - | emitSUAddr(i) |
| always | - | emitSUDim(i) |

#### VectorSubOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| Vn(subOp) is 0 | 44+ | subOp & 0x000f |
| Vn(subOp) is 0 | - | word 1 \|= (subOp & 0x00e0) >> 5 |
| Vn(subOp) is 0 | 39+ | subOp & 0x0100 |
| Vn(subOp) is 0 | 45+ | subOp & 0x3c00 |
| Vn(subOp) is 1 | 40+ | subOp & 0x000f |
| Vn(subOp) is 1 | 43+ | subOp & 0x0010 |
| Vn(subOp) is 1 | - | word 1 \|= (subOp & 0x01e0) >> 1 |
| Vn(subOp) is 1 | 38+ | subOp & 0x0200 |
| Vn(subOp) is 1 | 34+ | subOp & 0x3c00 |
| Vn(subOp) is 1 | 34+ | mask & 0x3 |
| Vn(subOp) is 2 | 40+ | subOp & 0x000f |
| Vn(subOp) is 2 | - | word 1 \|= (subOp & 0x01e0) >> 1 |
| Vn(subOp) is 2 | 34+ | subOp & 0x3c00 |
| Vn(subOp) is 2 | 34+ | mask & 0x3 |
| Vn(subOp) is 2 | 53+ | mask & 0xc |

#### VSHL

| Condition | Bits | Value |
|---|---|---|
| always | - | where opc = 0x4 |
| Vn(subOp) is 0 | - | opc \|= 0xe8ULL << 56 |
| Vn(subOp) is 1 | - | opc \|= 0xb4ULL << 56 |
| Vn(subOp) is 2 | - | opc \|= 0x94ULL << 56 |
| if Vn(subOp) == 1; if isSignedType(dType) | - | opc \|= 1ULL << 0x2a |
| if Vn(subOp) == 1; if isSignedType(sType) | - | opc \|= (1 << 6) \| (1 << 5) |
| otherwise; if isSignedType(dType) | - | opc \|= 1ULL << 0x39 |
| otherwise; if isSignedType(sType) | - | opc \|= 1 << 6 |
| always | 63:0 | **emitForm_A base opc** |
| always | - | emitVectorSubOp(i) |
| if saturate | 9 | 1 << 9 (word 0) |
| if flagsDef >= 0 | 48 | 1 << 16 (word 1) |

#### PIXLD

| Condition | Bits | Value |
|---|---|---|
| always | 63:0 | **emitForm_A base 0x1000000000000006** |
| always | 5+ | subOp |
| always | 55:53 | set (word 1 \|= 0x00e00000) |

#### SHFL

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000005 |
| always | 63:32 | word 1 = 0x88000000 \| (subOp << 23) |
| always | - | emitPredicate(i) |
| always | 14+ | register index of def0 |
| always | 20+ | register index of src0 |
| src1.getFile() is FILE_GPR | 26+ | register index of src1 |
| src1.getFile() is FILE_IMMEDIATE | - | imm = src1->asImm() |
| src1.getFile() is FILE_IMMEDIATE | 26+ | imm->reg.data.u32 |
| src1.getFile() is FILE_IMMEDIATE | 5 | 1 << 5 (word 0) |
| src2.getFile() is FILE_GPR | 49+ | register index of src2 |
| src2.getFile() is FILE_IMMEDIATE | - | imm = src2->asImm() |
| src2.getFile() is FILE_IMMEDIATE | 42+ | imm->reg.data.u32 |
| src2.getFile() is FILE_IMMEDIATE | 6 | 1 << 6 (word 0) |
| always | - | setPDSTL(i, defExists(1) ? 1 : -1) |

#### VOTE

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000004 \| (subOp << 5) |
| always | 63:32 | word 1 = 0x48000000 |
| always | - | emitPredicate(i) |
| always | - | where rp = 0 |
| for int d = 0; defExists(d); d++; if def(d).getFile() == FILE_PREDICATE | - | rp \|= 2 |
| for int d = 0; defExists(d); d++; if def(d).getFile() == FILE_PREDICATE | 32 + 22 | register index of def(d) |
| for int d = 0; defExists(d); d++; else if def(d).getFile() == FILE_GPR | - | rp \|= 1 |
| for int d = 0; defExists(d); d++; else if def(d).getFile() == FILE_GPR | 14+ | register index of def(d) |
| if !(rp & 1) | 19:14 | 63 << 14 (word 0) |
| if !(rp & 2) | 56:54 | 7 << 22 (word 1) |
| src0.getFile() is FILE_PREDICATE; if src0.mod == Modifier(NV50_IR_MOD_NOT) | 23 | 1 << 23 (word 0) |
| src0.getFile() is FILE_PREDICATE | 20+ | register index of src0 |
| src0.getFile() is FILE_IMMEDIATE | - | imm = src0->asImm() |
| src0.getFile() is FILE_IMMEDIATE | - | u32 = imm->reg.data.u32 |
| src0.getFile() is FILE_IMMEDIATE | 20+ | u32 == 1 ? 0x7 : 0xf |

