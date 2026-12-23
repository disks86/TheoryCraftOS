/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The SM 7.0 and later instruction encoder (Volta, Turing, Ampere, Ada, Hopper, Blackwell): docs/Hardware/Nvidia/ShaderIsa.md 6.5 and the NAK
// tables of ShaderIsa.Sm70Volta.md. Every opcode and every field position comes from the generated rows (NvIsaSm70Table.hpp) through
// compile-time lookups by the document's own text; only the operand-form layout of 6.5 (where source 0, 1 and 2 and their modifiers go) is
// written out here, since the document gives it as one table in the prose.
//
// The encoder writes the instruction fields and the guard predicate. The control fields (stall, barriers, wait mask, reuse, yield; bits
// 125:105) are the scheduler's and are written afterwards with volta_set_control (NvIsaFraming.hpp); branch offsets with set_branch_offset.
//
// Operands follow NAK's model:
//   - an ALU source is a GPR, the zero register, a uniform GPR, a 32-bit immediate, or a constant-buffer word (bound, or bindless through a
//     uniform GPR); a GPR or constant-buffer source may carry negate and absolute-value modifiers (negate is also the integer negate and the
//     bitwise not, as the operation reads its source), and an FP16 source a half swizzle;
//   - an "unused" slot is not encoded (left zero), the zero register is RZ (255) or URZ (63, 255 from SM 10.0);
//   - predicates are P0-P6 or PT (7) with an invert bit; the constants true and false are PT and !PT.
// A uniform operation (`uniform = true`, SM 7.3 and later, and only for the operations 6.5 lists for the chip) runs on the uniform datapath:
// its destination and register sources are uniform registers.
//
// Every encode returns a status; on anything but Ok the output is untouched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"

namespace hardware::nv_isa {

enum class Sm70Status : uint8_t {
  Ok,
  WrongGeneration,   // the encoder was made for a chip before SM 7.0, or the operation (or its uniform form) needs a later SM
  BadRegister,       // a register number outside its file, or an operand of the wrong file for the slot
  BadOperand,        // an operand kind the slot does not take (an immediate where a register is needed, two non-register sources ...)
  BadModifier,       // a modifier or swizzle the operand cannot carry
  OutOfRange,        // a value (offset, immediate, count, enumeration) that does not fit its field
};
const char* sm70_status_name(Sm70Status status);

// --- operands -----------------------------------------------------------------------------------------------------------------------------------

inline constexpr uint8_t kSm70True = 7;   // PT / UPT

struct Sm70Pred {
  uint8_t index = kSm70True;   // P0-P6, 7 = PT (UP0-UP6, UPT for uniform predicates)
  bool invert = false;
  static constexpr Sm70Pred p(uint8_t n, bool not_ = false) { return Sm70Pred{n, not_}; }
  static constexpr Sm70Pred always() { return Sm70Pred{kSm70True, false}; }
  static constexpr Sm70Pred never() { return Sm70Pred{kSm70True, true}; }
};

// An FP16 half selection: for a scalar F16 source H0 or H1; for an F16x2 source H0 (.H0_H0) or H1 (.H1_H1). Values 0, 1, 2, 3 (6.5).
enum class Sm70Swizzle : uint8_t { None, H0, H1 };

struct Sm70Src {
  enum class Kind : uint8_t { Unused, Zero, Gpr, UGpr, Imm32, CBuf, BindlessCBuf };
  Kind kind = Kind::Unused;
  uint8_t reg = 0;          // GPR or uniform GPR; the handle uniform GPR of a bindless constant buffer
  uint8_t cb_index = 0;     // bound constant buffer 0-31
  uint16_t cb_offset = 0;   // byte offset in the constant buffer, a multiple of 4
  uint32_t imm = 0;         // 32-bit immediate (an F64 operand: its high word)
  bool neg = false;         // negate / integer negate / bitwise not
  bool abs = false;
  Sm70Swizzle swizzle = Sm70Swizzle::None;

  static constexpr Sm70Src unused() { return Sm70Src{}; }
  static constexpr Sm70Src zero() { return Sm70Src{Kind::Zero}; }
  static constexpr Sm70Src r(uint8_t n) { return Sm70Src{Kind::Gpr, n}; }
  static constexpr Sm70Src ur(uint8_t n) { return Sm70Src{Kind::UGpr, n}; }
  static constexpr Sm70Src immediate(uint32_t value) {
    Sm70Src s{Kind::Imm32};
    s.imm = value;
    return s;
  }
  static constexpr Sm70Src cbuf(uint8_t index, uint16_t offset) {
    Sm70Src s{Kind::CBuf};
    s.cb_index = index;
    s.cb_offset = offset;
    return s;
  }
  static constexpr Sm70Src bindless_cbuf(uint8_t handle_ugpr, uint16_t offset) {
    Sm70Src s{Kind::BindlessCBuf, handle_ugpr};
    s.cb_offset = offset;
    return s;
  }
  constexpr Sm70Src negated(bool on = true) const {
    Sm70Src s = *this;
    s.neg = on;
    return s;
  }
  constexpr Sm70Src absolute(bool on = true) const {
    Sm70Src s = *this;
    s.abs = on;
    return s;
  }
  constexpr Sm70Src half(Sm70Swizzle which) const {
    Sm70Src s = *this;
    s.swizzle = which;
    return s;
  }
  constexpr bool is_register() const { return kind == Kind::Unused || kind == Kind::Zero || kind == Kind::Gpr; }
};

// A register destination: a GPR, a uniform GPR, or none (RZ / URZ: the result is discarded).
struct Sm70Dst {
  bool none = true;
  uint8_t reg = 0;
  static constexpr Sm70Dst discard() { return Sm70Dst{}; }
  static constexpr Sm70Dst r(uint8_t n) { return Sm70Dst{false, n}; }
};

enum class Sm70Rounding : uint8_t { Rn = 0, Rm = 1, Rp = 2, Rz = 3 };
enum class Sm70FloatCmp : uint8_t {
  OrdLt = 0x01, OrdEq = 0x02, OrdLe = 0x03, OrdGt = 0x04, OrdNe = 0x05, OrdGe = 0x06, IsNum = 0x07, IsNan = 0x08,
  UnordLt = 0x09, UnordEq = 0x0a, UnordLe = 0x0b, UnordGt = 0x0c, UnordNe = 0x0d, UnordGe = 0x0e,
};
enum class Sm70IntCmp : uint8_t { False = 0, Lt = 1, Eq = 2, Le = 3, Gt = 4, Ne = 5, Ge = 6, True = 7 };
enum class Sm70PredSetOp : uint8_t { And = 0, Or = 1, Xor = 2 };

// --- arithmetic (E3) --------------------------------------------------------------------------------------------------------------------------

struct Sm70FAdd { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1; bool saturate = false, ftz = false; Sm70Rounding rnd = Sm70Rounding::Rn; };
struct Sm70FFma { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1, src2; bool saturate = false, ftz = false, dnz = false; Sm70Rounding rnd = Sm70Rounding::Rn; };
struct Sm70FMul { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1; bool saturate = false, ftz = false, dnz = false; Sm70Rounding rnd = Sm70Rounding::Rn; };
// min: true selects the minimum (a predicate operand; PT = min, !PT = max).
struct Sm70FMnMx { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1; Sm70Pred min; bool ftz = false, nan = false, xorsign = false; };
// FSET writes 1.0 / 0.0 (or ~0 / 0 as the BF form) into a GPR; the accumulate predicate is always true.
struct Sm70FSet { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1; Sm70FloatCmp cmp = Sm70FloatCmp::OrdEq; bool ftz = false; };
struct Sm70FSetP {
  Sm70Pred guard; bool uniform = false;
  uint8_t dst = kSm70True;   // predicate written (PT: none)
  Sm70Src src0, src1; Sm70FloatCmp cmp = Sm70FloatCmp::OrdEq; Sm70PredSetOp set_op = Sm70PredSetOp::And; Sm70Pred accum; bool ftz = false;
};
enum class Sm70MuFuOp : uint8_t { Cos = 0, Sin = 1, Exp2 = 2, Log2 = 3, Rcp = 4, Rsq = 5, Rcp64H = 6, Rsq64H = 7, Sqrt = 8, Tanh = 9 };
struct Sm70MuFu { Sm70Pred guard; Sm70Dst dst; Sm70Src src; Sm70MuFuOp op = Sm70MuFuOp::Rcp; bool f16 = false; };
struct Sm70DAdd { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70Rounding rnd = Sm70Rounding::Rn; };
struct Sm70DFma { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1, src2; Sm70Rounding rnd = Sm70Rounding::Rn; };
struct Sm70DMul { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70Rounding rnd = Sm70Rounding::Rn; };
struct Sm70DSetP { Sm70Pred guard; uint8_t dst = kSm70True; Sm70Src src0, src1; Sm70FloatCmp cmp = Sm70FloatCmp::OrdEq; Sm70PredSetOp set_op = Sm70PredSetOp::And; Sm70Pred accum; };
// FP16x2 operations: sources take the .H0_H0 / .H1_H1 swizzles; f32 writes the result as one F32 value.
struct Sm70HAdd2 { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; bool saturate = false, f32 = false, ftz = false; };
struct Sm70HFma2 { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1, src2; bool saturate = false, f32 = false, ftz = false, dnz = false; };
struct Sm70HMul2 { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; bool saturate = false, ftz = false, dnz = false; };
struct Sm70HSet2 { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70FloatCmp cmp = Sm70FloatCmp::OrdEq; Sm70PredSetOp set_op = Sm70PredSetOp::And; Sm70Pred accum; bool ftz = false; };
struct Sm70HSetP2 {
  Sm70Pred guard; uint8_t dst0 = kSm70True, dst1 = kSm70True; Sm70Src src0, src1; Sm70FloatCmp cmp = Sm70FloatCmp::OrdEq;
  Sm70PredSetOp set_op = Sm70PredSetOp::And; Sm70Pred accum; bool horizontal = false, ftz = false;
};
struct Sm70HMnMx2 { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70Pred min; bool ftz = false, nan = false, xorsign = false; };

struct Sm70BMsk { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src pos, width; bool wrap = false; };
struct Sm70BRev { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src; };
// FLO: find leading one; src.neg is the bitwise not of the source.
struct Sm70Flo { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src; bool is_signed = false, return_shift_amount = false; };
struct Sm70PopC { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src; };
struct Sm70IAbs { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src; };
// IADD3: dst = src0 + src1 + src2 (each may be negated); overflow predicates PT when not wanted. With `extended` (IADD3.X) the two carry-in
// predicates are added too.
struct Sm70IAdd3 {
  Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1, src2;
  uint8_t overflow0 = kSm70True, overflow1 = kSm70True;
  bool extended = false; Sm70Pred carry0 = Sm70Pred::never(), carry1 = Sm70Pred::never();
};
struct Sm70IDp4 { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1, src2; bool src0_signed = false, src1_signed = false; };
// IMAD: dst = src0 * src1 + src2; `wide` is IMAD.WIDE (64-bit result and src2).
struct Sm70IMad { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1, src2; bool is_signed = false, wide = false; };
struct Sm70IMnMx { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1; Sm70Pred min; bool is_signed = false; };
struct Sm70ISetP {
  Sm70Pred guard; bool uniform = false; uint8_t dst = kSm70True; Sm70Src src0, src1; Sm70IntCmp cmp = Sm70IntCmp::Eq; bool is_signed = false;
  Sm70PredSetOp set_op = Sm70PredSetOp::And; Sm70Pred accum; bool ex = false; Sm70Pred low_cmp;
};
// LEA: dst = (a << shift) + b; dst_high takes the high word (a_high is then the third operand). With `extended` (LEA.X) the carry predicate is
// added and intermediate_mod is a bitwise not; otherwise it is an integer negate of the shifted value.
struct Sm70Lea {
  Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src a, b, a_high; uint8_t shift = 0; bool dst_high = false, intermediate_mod = false;
  uint8_t overflow = kSm70True; bool extended = false; Sm70Pred carry = Sm70Pred::never();
};
struct Sm70Lop3 { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1, src2; uint8_t lut = 0; };
// PLOP3: two predicate results from three predicate sources through two 8-bit tables. A uniform source 2 of a non-uniform PLOP3 is allowed
// (src2_uniform).
struct Sm70PLop3 {
  Sm70Pred guard; bool uniform = false; uint8_t dst0 = kSm70True, dst1 = kSm70True; Sm70Pred src0, src1, src2; bool src2_uniform = false;
  uint8_t lut0 = 0, lut1 = 0;
};
enum class Sm70ShfType : uint8_t { I64 = 0, U64 = 1, I32 = 2, U32 = 3 };
struct Sm70Shf {
  Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src low, shift, high; Sm70ShfType type = Sm70ShfType::U32;
  bool right = false, wrap = false, dst_high = false;
};
struct Sm70Sgxt { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src a, bits; bool is_signed = false; };

// --- conversions and moves (E4) -----------------------------------------------------------------------------------------------------------------

// Float sizes are 16, 32 or 64 bits; integer sizes 8, 16, 32 or 64. A 64-bit source or destination selects the wide opcode.
struct Sm70F2F { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src; uint8_t src_bits = 32, dst_bits = 32; Sm70Rounding rnd = Sm70Rounding::Rn; bool ftz = false; };
// F2FP: packs two F32 values (src0 high half, src1 low half) into an F16x2 register.
struct Sm70F2FP { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1; Sm70Rounding rnd = Sm70Rounding::Rn; };
struct Sm70F2I {
  Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src; uint8_t src_bits = 32, dst_bits = 32; bool dst_signed = true;
  Sm70Rounding rnd = Sm70Rounding::Rz; bool ftz = false;
};
struct Sm70I2F { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src; uint8_t src_bits = 32, dst_bits = 32; bool src_signed = true; Sm70Rounding rnd = Sm70Rounding::Rn; };
// FRND: round to an integral value in the float type (rnd: Rn nearest even, Rm floor, Rp ceil, Rz trunc).
struct Sm70FRnd { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src; uint8_t src_bits = 32, dst_bits = 32; Sm70Rounding rnd = Sm70Rounding::Rn; bool ftz = false; };
// MOV: quad_lanes selects the lanes of each quad that write (0xf: all). A uniform MOV takes a uniform GPR or an immediate.
struct Sm70Mov { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src; uint8_t quad_lanes = 0xf; };
enum class Sm70PrmtMode : uint8_t { Index = 0, Forward4Extract = 1, Backward4Extract = 2, Replicate8 = 3, EdgeClampLeft = 4, EdgeClampRight = 5, Replicate16 = 6 };
struct Sm70Prmt { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, sel, src1; Sm70PrmtMode mode = Sm70PrmtMode::Index; };
struct Sm70Sel { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src src0, src1; Sm70Pred cond; };
enum class Sm70ShflOp : uint8_t { Idx = 0, Up = 1, Down = 2, Bfly = 3 };
// SHFL: lane and c (the clamp/segment mask) are each a GPR (or zero) or an immediate (lane 5 bits, c 13 bits).
struct Sm70Shfl { Sm70Pred guard; Sm70Dst dst; uint8_t in_bounds = kSm70True; Sm70Src src, lane, c; Sm70ShflOp op = Sm70ShflOp::Idx; };
struct Sm70R2UR { Sm70Pred guard; Sm70Dst dst; Sm70Src src; };
enum class Sm70ReduxOp : uint8_t { And = 0, Or = 1, Xor = 2, Sum = 3, Min = 4, Max = 5 };
struct Sm70Redux { Sm70Pred guard; Sm70Dst dst; Sm70Src src; Sm70ReduxOp op = Sm70ReduxOp::Sum; bool is_signed = false; };
enum class Sm70VoteOp : uint8_t { All = 0, Any = 1, Eq = 2 };
struct Sm70Vote { Sm70Pred guard; bool uniform = false; Sm70Dst ballot; uint8_t vote = kSm70True; Sm70Pred pred; Sm70VoteOp op = Sm70VoteOp::Any; };
// MATCH.ANY has no predicate result (pred must be PT); MATCH.ALL may write one.
struct Sm70Match { Sm70Pred guard; Sm70Dst mask; uint8_t pred = kSm70True; Sm70Src src; bool all = false, u64 = false; };

// --- control (E7) ----------------------------------------------------------------------------------------------------------------------------

// BRA: the target is written with set_branch_offset (NvIsaFraming.hpp) afterwards. `uniform_cond` branches on a uniform predicate.
struct Sm70Bra { Sm70Pred guard; Sm70Pred cond; bool uniform_cond = false; };
struct Sm70BSsy { Sm70Pred guard; uint8_t barrier = 0; Sm70Pred cond; };
struct Sm70BSync { Sm70Pred guard; uint8_t barrier = 0; Sm70Pred cond; };
struct Sm70Break { Sm70Pred guard; uint8_t barrier = 0; Sm70Pred cond; };
struct Sm70BClear { Sm70Pred guard; uint8_t barrier = 0; };
// BMOV between a convergence barrier and a GPR, in either direction; clear also clears the barrier.
struct Sm70BMov { Sm70Pred guard; bool to_barrier = false; uint8_t barrier = 0; Sm70Dst dst; Sm70Src src; bool clear = false; };
struct Sm70WarpSync { Sm70Pred guard; Sm70Src mask; };
struct Sm70Exit { Sm70Pred guard; };
struct Sm70Kill { Sm70Pred guard; };
struct Sm70Nop { Sm70Pred guard; };
// BAR (codegen's GV100 form; NAK emits the plain BAR.SYNC 0): the barrier id and the thread count are immediates or GPRs.
enum class Sm70BarOp : uint8_t { Sync = 0, Arrive = 1, RedPopc = 2, RedAnd = 3, RedOr = 4 };
struct Sm70Bar { Sm70Pred guard; Sm70BarOp op = Sm70BarOp::Sync; Sm70Src id = Sm70Src::immediate(0); Sm70Src count; Sm70Pred red_pred; };
enum class Sm70OutType : uint8_t { Emit = 1, Cut = 2, EmitThenCut = 3 };
struct Sm70Out { Sm70Pred guard; Sm70Dst dst; Sm70Src handle, stream; Sm70OutType type = Sm70OutType::Emit; bool final = false; };
struct Sm70Nanosleep { Sm70Pred guard; Sm70Src time; };
struct Sm70CS2R { Sm70Pred guard; Sm70Dst dst; uint8_t index = 0; bool pair = false; };
struct Sm70S2R { Sm70Pred guard; bool uniform = false; Sm70Dst dst; uint8_t index = 0; };

// --- memory and attributes (E5) ------------------------------------------------------------------------------------------------------------------

enum class Sm70MemType : uint8_t { U8 = 0, I8 = 1, U16 = 2, I16 = 3, B32 = 4, B64 = 5, B128 = 6 };
enum class Sm70MemOrder : uint8_t { Constant, Weak, Strong };
enum class Sm70MemScope : uint8_t { Cta, Gpu, System };
enum class Sm70Eviction : uint8_t { First = 0, Normal = 1, Last = 2, LastUse = 3, Unchanged = 4, NoAllocate = 5 };
enum class Sm70MemSpace : uint8_t { Global, Local, Shared };
// Shared-memory address stride (SM 7.5 encoding): the address register is scaled by 1, 4, 8 or 16.
enum class Sm70Stride : uint8_t { X1 = 0, X4 = 1, X8 = 2, X16 = 3 };

struct Sm70MemAccess {
  Sm70MemSpace space = Sm70MemSpace::Global;
  Sm70MemType type = Sm70MemType::B32;
  Sm70MemOrder order = Sm70MemOrder::Weak;
  Sm70MemScope scope = Sm70MemScope::Cta;
  Sm70Eviction eviction = Sm70Eviction::Normal;
  Sm70Stride stride = Sm70Stride::X1;   // shared only
};
// An address: a GPR (64-bit register pair for global memory with addr_64) plus a uniform GPR (SM 7.3 and later; zero: URZ) plus a signed
// 24-bit byte offset.
struct Sm70Address {
  Sm70Src addr = Sm70Src::zero();
  bool addr_64 = false;
  Sm70Src uniform = Sm70Src::zero();
  bool uniform_64 = false;
  int32_t offset = 0;
};
struct Sm70Ld { Sm70Pred guard; Sm70Dst dst; Sm70MemAccess access; Sm70Address address; Sm70Pred pred; };
struct Sm70St { Sm70Pred guard; Sm70MemAccess access; Sm70Address address; Sm70Src data; };
enum class Sm70AtomOp : uint8_t { Add = 0, Min = 1, Max = 2, Inc = 3, Dec = 4, And = 5, Or = 6, Xor = 7, Exch = 8, CmpExch = 9 };
enum class Sm70AtomType : uint8_t { U32, I32, U64, I64, F32, F64, F16x2 };
// ATOM / RED (no result: dst none) and ATOMS. CmpExch takes the compare value in cmp and the new value in data. Global atomics may not use
// the uniform address with CmpExch.
struct Sm70Atom {
  Sm70Pred guard; Sm70Dst dst; Sm70MemSpace space = Sm70MemSpace::Global; Sm70AtomOp op = Sm70AtomOp::Add; Sm70AtomType type = Sm70AtomType::U32;
  Sm70Address address; Sm70Src data, cmp; Sm70MemOrder order = Sm70MemOrder::Strong; Sm70MemScope scope = Sm70MemScope::Gpu;
  Sm70Eviction eviction = Sm70Eviction::Normal; Sm70Stride stride = Sm70Stride::X1;
};
enum class Sm70LdcMode : uint8_t { Indexed = 0, IndexedLinear = 1, IndexedSegmented = 2, IndexedSegmentedLinear = 3 };
// LDC: cb (a CBuf or BindlessCBuf source) plus a register offset (GPR, or uniform GPR for the uniform form).
struct Sm70Ldc { Sm70Pred guard; bool uniform = false; Sm70Dst dst; Sm70Src cb; Sm70Src offset = Sm70Src::zero(); Sm70MemType type = Sm70MemType::B32; Sm70LdcMode mode = Sm70LdcMode::Indexed; };
// LDCG (uniform): a global load into uniform registers through a uniform address.
struct Sm70Ldcg { Sm70Pred guard; Sm70Dst dst; Sm70Src addr = Sm70Src::zero(); int64_t offset = 0; Sm70MemType type = Sm70MemType::B32; Sm70Pred pred; };
enum class Sm70CctlOp : uint8_t { Pf1 = 0, Pf2 = 1, Wb = 2, Iv = 3, IvAll = 4, Rs = 5, IvAllP = 6, WbAll = 7, WbAllP = 8 };
struct Sm70Cctl { Sm70Pred guard; Sm70CctlOp op = Sm70CctlOp::IvAll; Sm70Src addr = Sm70Src::zero(); int32_t offset = 0; };
struct Sm70MemBar { Sm70Pred guard; Sm70MemScope scope = Sm70MemScope::Gpu; };
// Attribute access (11.2 addresses): AL2P converts an attribute address to a physical one; ALD / AST read and write 1-4 components.
struct Sm70AL2P { Sm70Pred guard; Sm70Dst dst; Sm70Src offset = Sm70Src::zero(); uint16_t addr = 0; bool output = false; };
struct Sm70ALd { Sm70Pred guard; Sm70Dst dst; Sm70Src vertex = Sm70Src::zero(), offset = Sm70Src::zero(); uint16_t addr = 0; uint8_t comps = 1; bool patch = false, phys = false, output = false; };
struct Sm70ASt { Sm70Pred guard; Sm70Src data, vertex = Sm70Src::zero(), offset = Sm70Src::zero(); uint16_t addr = 0; uint8_t comps = 1; bool patch = false, phys = false; };
enum class Sm70IpaLoc : uint8_t { Default = 0, Centroid = 1, Offset = 2 };
enum class Sm70IpaFreq : uint8_t { Pass = 0, Constant = 1, State = 2 };
struct Sm70Ipa { Sm70Pred guard; Sm70Dst dst; uint16_t addr = 0; Sm70IpaLoc loc = Sm70IpaLoc::Default; Sm70IpaFreq freq = Sm70IpaFreq::Pass; Sm70Src offset = Sm70Src::zero(); };
enum class Sm70IsbeType : uint8_t { U8 = 0, U16 = 1, B32 = 2 };
enum class Sm70IsbeAccess : uint8_t { Map = 0, Patch = 1, Primitive = 2, Attribute = 3 };
struct Sm70Isberd { Sm70Pred guard; Sm70Dst dst; Sm70Src offset = Sm70Src::zero(); uint16_t imm_offset = 0; Sm70IsbeType type = Sm70IsbeType::B32; Sm70IsbeAccess access = Sm70IsbeAccess::Map; bool skew = false, output = false; };
struct Sm70Isbewr { Sm70Pred guard; Sm70Src offset = Sm70Src::zero(), data; uint16_t imm_offset = 0; Sm70IsbeType type = Sm70IsbeType::B32; Sm70IsbeAccess access = Sm70IsbeAccess::Map; bool skew = false, output = false; };
struct Sm70LdTram { Sm70Pred guard; Sm70Dst dst; uint16_t addr = 0; bool use_c = false; };
enum class Sm70PixVal : uint8_t { MsCount = 0, CovMask = 1, CentroidOffset = 2, MyIndex = 3, InnerCoverage = 4 };
struct Sm70PixLd { Sm70Pred guard; Sm70Dst dst; Sm70PixVal val = Sm70PixVal::CovMask; };
// LDSM (SM 7.5 and later): loads 1, 2 or 4 8x8 matrices of 16-bit elements from shared memory; `transposed` is the MT8N8 form. The address
// is a GPR plus a uniform GPR (zero: URZ) plus a signed 24-bit byte offset.
struct Sm70Ldsm { Sm70Pred guard; Sm70Dst dst; Sm70Src addr = Sm70Src::zero(), uniform_addr = Sm70Src::zero(); int32_t offset = 0; uint8_t mat_count = 1; bool transposed = false; };
// MOVM (SM 7.5 and later): transposes an 8x8 matrix of 16-bit elements held across the warp (the MT88 form, the only one the document encodes).
struct Sm70Movm { Sm70Pred guard; Sm70Dst dst; Sm70Src src; };

// --- textures and surfaces (E6) ------------------------------------------------------------------------------------------------------------
// Values as the helper tables of ShaderIsa.Sm70Volta.md give them (checked against the text at compile time).
enum class Sm70TexDim : uint8_t { D1 = 0, D2 = 1, D3 = 2, Cube = 3, Array1D = 4, Array2D = 5, ArrayCube = 7 };
enum class Sm70LodMode : uint8_t { Auto = 0, Zero = 1, Bias = 2, Lod = 3, Clamp = 4, BiasClamp = 5 };
// ForceDivergent exists only on SM 10.x, DerivXY only from SM 12.0; before SM 10.0 only Auto and NonDivergent (one bit).
enum class Sm70DerivMode : uint8_t { Auto = 0, NonDivergent = 1, ForceDivergent = 2, DerivXY = 3 };
// Texel offsets: none, an immediate offset (AddOffI) or per-pixel offsets (PerPx, TLD4 only).
enum class Sm70TexOffset : uint8_t { None = 0, AddOffI = 1, PerPx = 2 };
enum class Sm70TexQuery : uint8_t { Dimension = 0, TextureType = 1, SamplerPos = 2 };
// The texture: a handle in a constant buffer (c[index][offset], only below SM 10.0) or bindless (the handle is the first source register).
struct Sm70TexRef {
  bool bindless = true;
  uint8_t cb_index = 0;     // 0-31
  uint16_t cb_offset = 0;   // byte offset, a multiple of 4, below 65536
  static constexpr Sm70TexRef handle_in_register() { return Sm70TexRef{}; }
  static constexpr Sm70TexRef cbuf(uint8_t index, uint16_t offset) { return Sm70TexRef{false, index, offset}; }
};
// TEX, TLD, TLD4, TXD: dst0 and dst1 take up to four components (dst1 none: RZ); the sources are packed register vectors (src1 may be zero);
// channel_mask selects the components written (1-15); fault is a predicate written when the texel was not resident (PT: none).
struct Sm70Tex {
  Sm70Pred guard; Sm70TexRef tex; Sm70Dst dst0, dst1; uint8_t fault = kSm70True; Sm70Src src0 = Sm70Src::zero(), src1 = Sm70Src::zero();
  Sm70TexDim dim = Sm70TexDim::D2; uint8_t channel_mask = 0xf; bool scalar = false; Sm70LodMode lod = Sm70LodMode::Auto;
  Sm70DerivMode deriv = Sm70DerivMode::Auto; Sm70TexOffset offset = Sm70TexOffset::None; bool z_cmpr = false, nodep = false;
  Sm70Eviction eviction = Sm70Eviction::Normal;
};
struct Sm70Tld {
  Sm70Pred guard; Sm70TexRef tex; Sm70Dst dst0, dst1; uint8_t fault = kSm70True; Sm70Src src0 = Sm70Src::zero(), src1 = Sm70Src::zero();
  Sm70TexDim dim = Sm70TexDim::D2; uint8_t channel_mask = 0xf; bool scalar = false; Sm70LodMode lod = Sm70LodMode::Zero;
  Sm70TexOffset offset = Sm70TexOffset::None; bool multisample = false, nodep = false; Sm70Eviction eviction = Sm70Eviction::Normal;
};
// TLD4 (gather): component selects the channel gathered (0-3).
struct Sm70Tld4 {
  Sm70Pred guard; Sm70TexRef tex; Sm70Dst dst0, dst1; uint8_t fault = kSm70True; Sm70Src src0 = Sm70Src::zero(), src1 = Sm70Src::zero();
  Sm70TexDim dim = Sm70TexDim::D2; uint8_t channel_mask = 0xf; bool scalar = false; Sm70TexOffset offset = Sm70TexOffset::None;
  bool z_cmpr = false, nodep = false; uint8_t component = 0; Sm70Eviction eviction = Sm70Eviction::Normal;
};
struct Sm70Tmml {
  Sm70Pred guard; Sm70TexRef tex; Sm70Dst dst0, dst1; Sm70Src src0 = Sm70Src::zero(), src1 = Sm70Src::zero();
  Sm70TexDim dim = Sm70TexDim::D2; uint8_t channel_mask = 0x3; Sm70DerivMode deriv = Sm70DerivMode::Auto; bool nodep = false;
};
struct Sm70Txd {
  Sm70Pred guard; Sm70TexRef tex; Sm70Dst dst0, dst1; uint8_t fault = kSm70True; Sm70Src src0 = Sm70Src::zero(), src1 = Sm70Src::zero();
  Sm70TexDim dim = Sm70TexDim::D2; uint8_t channel_mask = 0xf; Sm70TexOffset offset = Sm70TexOffset::None; bool nodep = false;
  Sm70Eviction eviction = Sm70Eviction::Normal;
};
struct Sm70Txq {
  Sm70Pred guard; Sm70TexRef tex; Sm70Dst dst0, dst1; Sm70Src src = Sm70Src::zero(); Sm70TexQuery query = Sm70TexQuery::Dimension;
  uint8_t channel_mask = 0xf; bool nodep = false;
};

enum class Sm70ImageDim : uint8_t { D1 = 0, D1Buffer = 1, D1Array = 2, D2 = 3, D2Array = 4, D3 = 5 };
// A surface access is formatted (channel_mask 0x1, 0x3 or 0xf: R, RG, RGBA) or binary (a memory type of 8 to 128 bits).
struct Sm70ImageAccess {
  bool formatted = true;
  uint8_t channel_mask = 0xf;
  Sm70MemType type = Sm70MemType::B32;
};
// SULD / SUST / SUATOM: the image handle is a GPR, coordinates a packed register vector.
struct Sm70SuLd {
  Sm70Pred guard; Sm70Dst dst; uint8_t fault = kSm70True; Sm70Src coord, handle; Sm70ImageDim dim = Sm70ImageDim::D2; Sm70ImageAccess access;
  Sm70MemOrder order = Sm70MemOrder::Weak; Sm70MemScope scope = Sm70MemScope::Cta; Sm70Eviction eviction = Sm70Eviction::Normal;
};
struct Sm70SuSt {
  Sm70Pred guard; Sm70Src coord, data, handle; Sm70ImageDim dim = Sm70ImageDim::D2; Sm70ImageAccess access;
  Sm70MemOrder order = Sm70MemOrder::Weak; Sm70MemScope scope = Sm70MemScope::Cta; Sm70Eviction eviction = Sm70Eviction::Normal;
};
// SUATOM: with dst none the reduction form (SURED); CmpExch takes the compare value and the new value packed in data (data, data + 1) and
// needs a destination.
struct Sm70SuAtom {
  Sm70Pred guard; Sm70Dst dst; uint8_t fault = kSm70True; Sm70Src coord, data, handle; Sm70ImageDim dim = Sm70ImageDim::D2;
  Sm70AtomOp op = Sm70AtomOp::Add; Sm70AtomType type = Sm70AtomType::U32; Sm70MemOrder order = Sm70MemOrder::Strong;
  Sm70MemScope scope = Sm70MemScope::Gpu; Sm70Eviction eviction = Sm70Eviction::Normal;
};

// --- ray tracing and matrix operations (E7b) -------------------------------------------------------------------------------------------------
struct Sm70TtuOpen { Sm70Pred guard; bool dual = false; };
// TTUST: stores src0 (71:64) and src1 (39:32) at a 16-bit offset of the ray-tracing unit's state.
struct Sm70TtuSt { Sm70Pred guard; Sm70Src src0, src1; uint16_t offset = 0; };
// TTULD: loads from a 16-bit offset into dst0 (and dst1); close ends the query.
struct Sm70TtuLd { Sm70Pred guard; Sm70Dst dst0, dst1; uint16_t offset = 0; bool close = false; };
struct Sm70TtuGo { Sm70Pred guard; };
struct Sm70TtuMacroFuse { Sm70Pred guard; uint8_t imm = 0; };   // 5 bits
// HMMA (SM 7.5 and later): dst = src0 x src1 + src2 on F16 matrices with an F16 or F32 accumulator. The M16N8K4 shape needs SM 8.0.
enum class Sm70HmmaSize : uint8_t { M16N8K8, M16N8K16, M16N8K4 };
enum class Sm70MmaFloat : uint8_t { F16, F32, BF16, TF32 };
struct Sm70Hmma { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1, src2; Sm70HmmaSize size = Sm70HmmaSize::M16N8K8; Sm70MmaFloat dst_type = Sm70MmaFloat::F32, src_type = Sm70MmaFloat::F16; };
// IMMA (SM 7.5 and later): integer matrices of 4- or 8-bit elements, signed or not, with a 32-bit accumulator. Only M8N8K16 on SM 7.x.
enum class Sm70ImmaSize : uint8_t { M8N8K16, M8N8K32, M16N8K16, M16N8K32, M16N8K64 };
struct Sm70ImmaType { uint8_t bits = 8; bool is_signed = true; };
struct Sm70Imma { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1, src2; Sm70ImmaSize size = Sm70ImmaSize::M8N8K16; Sm70ImmaType a, b; bool saturate = false; };

class Sm70Encoder {
 public:
  explicit Sm70Encoder(const Generation& generation) : generation_(generation) {}
  // False for a generation before SM 7.0: every encode then returns WrongGeneration.
  bool valid() const { return generation_.encoder == Encoder::Sm70; }
  const Generation& generation() const { return generation_; }

  [[nodiscard]] Sm70Status encode(const Sm70FAdd& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70FFma& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70FMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70FMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70FSet& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70FSetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70MuFu& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70DAdd& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70DFma& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70DMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70DSetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70HAdd2& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70HFma2& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70HMul2& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70HSet2& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70HSetP2& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70HMnMx2& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70BMsk& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70BRev& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Flo& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70PopC& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70IAbs& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70IAdd3& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70IDp4& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70IMad& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70IMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70ISetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Lea& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Lop3& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70PLop3& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Shf& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Sgxt& op, InstructionBits* out) const;

  [[nodiscard]] Sm70Status encode(const Sm70F2F& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70F2FP& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70F2I& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70I2F& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70FRnd& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Mov& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Prmt& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Sel& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Shfl& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70R2UR& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Redux& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Vote& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Match& op, InstructionBits* out) const;

  [[nodiscard]] Sm70Status encode(const Sm70Bra& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70BSsy& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70BSync& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Break& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70BClear& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70BMov& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70WarpSync& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Exit& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Kill& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Nop& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Bar& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Out& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Nanosleep& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70CS2R& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70S2R& op, InstructionBits* out) const;

  [[nodiscard]] Sm70Status encode(const Sm70Ld& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70St& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Atom& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Ldc& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Ldcg& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Cctl& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70MemBar& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70AL2P& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70ALd& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70ASt& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Ipa& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Isberd& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Isbewr& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70LdTram& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70PixLd& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Ldsm& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Movm& op, InstructionBits* out) const;

  [[nodiscard]] Sm70Status encode(const Sm70Tex& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Tld& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Tld4& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Tmml& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Txd& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Txq& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70SuLd& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70SuSt& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70SuAtom& op, InstructionBits* out) const;

  [[nodiscard]] Sm70Status encode(const Sm70TtuOpen& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70TtuSt& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70TtuLd& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70TtuGo& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70TtuMacroFuse& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Hmma& op, InstructionBits* out) const;
  [[nodiscard]] Sm70Status encode(const Sm70Imma& op, InstructionBits* out) const;

 private:
  Generation generation_;
};

}  // namespace hardware::nv_isa
