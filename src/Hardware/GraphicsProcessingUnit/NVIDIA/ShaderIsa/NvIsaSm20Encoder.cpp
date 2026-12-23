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

// The SM 2.x / 3.0 arithmetic instructions (NAK tables of docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md): every unit, opcode, field and
// enumeration value is looked up in the generated rows at compile time.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Writer.hpp"

namespace hardware::nv_isa {

using sm20_writer::Writer;
using sm20_writer::is_limm_float;
using sm20_writer::is_limm_int;

namespace {

constexpr const char* kA = "always";
constexpr const char* kO = "otherwise";
constexpr const char* kFLimm = "if src1 is a 32-bit immediate that does not fit 20 bits";
constexpr const char* kILimm = "if let (imm32) = src1.as_imm_not_i20()";

constexpr const char* kFloatCmp = "set_float_cmp_op (SM20Encoder)";
constexpr const char* kIntCmp = "set_int_cmp_op (SM20Encoder)";
constexpr const char* kPredSet = "set_pred_set_op (SM20Encoder)";
static_assert(sm20_value(kFloatCmp, kA, "op", "OrdLt") == uint32_t(Sm70FloatCmp::OrdLt) &&
              sm20_value(kFloatCmp, kA, "op", "OrdEq") == uint32_t(Sm70FloatCmp::OrdEq) &&
              sm20_value(kFloatCmp, kA, "op", "OrdGe") == uint32_t(Sm70FloatCmp::OrdGe) &&
              sm20_value(kFloatCmp, kA, "op", "IsNum") == uint32_t(Sm70FloatCmp::IsNum) &&
              sm20_value(kFloatCmp, kA, "op", "IsNan") == uint32_t(Sm70FloatCmp::IsNan) &&
              sm20_value(kFloatCmp, kA, "op", "UnordLt") == uint32_t(Sm70FloatCmp::UnordLt) &&
              sm20_value(kFloatCmp, kA, "op", "UnordGe") == uint32_t(Sm70FloatCmp::UnordGe));
static_assert(sm20_value(kIntCmp, kA, "op", "False") == uint32_t(Sm70IntCmp::False) && sm20_value(kIntCmp, kA, "op", "Lt") == uint32_t(Sm70IntCmp::Lt) &&
              sm20_value(kIntCmp, kA, "op", "Eq") == uint32_t(Sm70IntCmp::Eq) && sm20_value(kIntCmp, kA, "op", "Le") == uint32_t(Sm70IntCmp::Le) &&
              sm20_value(kIntCmp, kA, "op", "Gt") == uint32_t(Sm70IntCmp::Gt) && sm20_value(kIntCmp, kA, "op", "Ne") == uint32_t(Sm70IntCmp::Ne) &&
              sm20_value(kIntCmp, kA, "op", "Ge") == uint32_t(Sm70IntCmp::Ge) && sm20_value(kIntCmp, kA, "op", "True") == uint32_t(Sm70IntCmp::True));
static_assert(sm20_value(kPredSet, kA, "op", "And") == uint32_t(Sm70PredSetOp::And) && sm20_value(kPredSet, kA, "op", "Or") == uint32_t(Sm70PredSetOp::Or) &&
              sm20_value(kPredSet, kA, "op", "Xor") == uint32_t(Sm70PredSetOp::Xor));
static_assert(sm20_value("FAdd", kO, "rounding rnd_mode", "RN") == uint32_t(Sm70Rounding::Rn) &&
              sm20_value("FAdd", kO, "rounding rnd_mode", "RM") == uint32_t(Sm70Rounding::Rm) &&
              sm20_value("FAdd", kO, "rounding rnd_mode", "RP") == uint32_t(Sm70Rounding::Rp) &&
              sm20_value("FAdd", kO, "rounding rnd_mode", "RZ") == uint32_t(Sm70Rounding::Rz));

bool valid_float_cmp(Sm70FloatCmp c) {
  const uint32_t v = static_cast<uint32_t>(c);
  return v >= 1 && v <= 0x0e;
}
bool valid_int_cmp(Sm70IntCmp c) { return static_cast<uint32_t>(c) <= 7; }
bool valid_set_op(Sm70PredSetOp op) { return static_cast<uint32_t>(op) <= 2; }
bool valid_rounding(Sm70Rounding r) { return static_cast<uint32_t>(r) <= 3; }

Sm70Src bare(const Sm70Src& s) { return Writer::bare(s); }

// The float negate and abs bits of the two-source operations (9 src0.neg, 8 src1.neg, 7 src0.abs, 6 src1.abs, the "always" rows); a table
// without an abs row cannot take abs.
template <const char* kName>
void float_modifiers(Writer& w, const Sm70Src& src0, const Sm70Src& src1) {
  w.flag(sm20_field(kName, kA, "src0.neg"), src0.neg);
  w.flag(sm20_field(kName, kA, "src1.neg"), src1.neg);
  w.flag(sm20_field(kName, kA, "src0.abs"), src0.abs);
  w.flag(sm20_field(kName, kA, "src1.abs"), src1.abs);
}
constexpr char kFAdd[] = "FAdd";
constexpr char kFMnMx[] = "FMnMx";
constexpr char kFSet[] = "FSet";
constexpr char kFSetP[] = "FSetP";
constexpr char kDAdd[] = "DAdd";
constexpr char kDMnMx[] = "DMnMx";
constexpr char kDSetP[] = "DSetP";
static_assert(sm20_field("FAdd", kA, "src0.neg").lo == 9 && sm20_field("FAdd", kA, "src1.neg").lo == 8 && sm20_field("FAdd", kA, "src0.abs").lo == 7 &&
              sm20_field("FAdd", kA, "src1.abs").lo == 6);

// The predicate-writing comparisons (FSETP, DSETP, ISETP): the unused second predicate at 16:14 is PT, the result at 19:17.
template <const char* kName>
void setp_common(Writer& w, uint8_t dst, const Sm70Pred& accum, Sm70PredSetOp set_op) {
  w.pred_dst(sm20_field(kName, kA, "unused"), kSm70True);
  w.pred_dst(sm20_field(kName, kA, "dst: predicate"), dst);
  w.pred_src(sm20_field(kName, kA, "accum: predicate"), sm20_field(kName, kA, "accum: invert"), accum);
  w.field(sm20_field(kName, kA, "set_pred_set_op"), static_cast<uint32_t>(set_op));
}
constexpr char kISetP[] = "ISetP";

// The 64-bit operands of the double operations take aligned register pairs (5.1); RZ, immediates and constants need no check.
void pair(Writer& w, const Sm70Src& s) {
  if (s.kind == Sm70Src::Kind::Gpr) w.vector_ok(s.reg, 2);
}
void pair(Writer& w, const Sm70Dst& d) {
  if (!d.none) w.vector_ok(d.reg, 2);
}

}  // namespace

Sm20Status Sm20Encoder::encode(const Sm20FAdd& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (is_limm_float(op.src1)) {
    // The 32-bit immediate form has no rounding or saturation (those rows are "otherwise"); the negate, abs and FTZ bits stay.
    if (op.saturate || op.rnd != Sm70Rounding::Rn) [[unlikely]] w.fail(Sm70Status::BadModifier);
    const Sm70Src src0 = bare(op.src0);
    w.form_imm32(sm20_form("FAdd", kFLimm), op.dst, &src0, op.src1.imm);
  } else {
    w.form_a(sm20_form("FAdd", kO), &op.dst, bare(op.src0), bare(op.src1), nullptr);
    w.flag(sm20_field("FAdd", kO, "saturate"), op.saturate);
    w.field(sm20_field("FAdd", kO, "rounding"), static_cast<uint32_t>(op.rnd));
  }
  w.flag(sm20_field("FAdd", kA, "ftz"), op.ftz);
  float_modifiers<kFAdd>(w, op.src0, op.src1);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20FFma& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src2.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (is_limm_float(op.src1)) {
    // The 32-bit immediate form reads its addend from the destination register (NAK requires src2 == dst) and has no rounding; NAK keeps
    // saturation out of it as well.
    if (op.saturate || op.rnd != Sm70Rounding::Rn) [[unlikely]] w.fail(Sm70Status::BadModifier);
    if (op.dst.none || op.src2.kind != Sm70Src::Kind::Gpr || op.src2.reg != op.dst.reg || op.src2.swizzle != Sm70Swizzle::None) [[unlikely]] {
      w.fail(Sm70Status::BadOperand);
    }
    const Sm70Src src0 = bare(op.src0);
    w.form_imm32(sm20_form("FFma", kFLimm), op.dst, &src0, op.src1.imm);
  } else {
    const Sm70Src src2 = bare(op.src2);
    w.form_a(sm20_form("FFma", kO), &op.dst, bare(op.src0), bare(op.src1), &src2);
    w.field(sm20_field("FFma", kO, "rounding"), static_cast<uint32_t>(op.rnd));
  }
  w.flag(sm20_field("FFma", kA, "saturate"), op.saturate);
  w.flag(sm20_field("FFma", kA, "ftz"), op.ftz);
  w.flag(sm20_field("FFma", kA, "dnz"), op.dnz);
  w.flag(sm20_field("FFma", kA, "src2.neg"), op.src2.neg);
  w.flag(sm20_field("FFma", kA, "neg0 ^ neg1"), op.src0.neg != op.src1.neg);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20FMul& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  const bool fneg = op.src0.neg != op.src1.neg;
  if (is_limm_float(op.src1)) {
    // Bit 57 (the product sign of the other form) is the immediate's top bit here: the caller folds the sign into the value.
    if (fneg || op.rnd != Sm70Rounding::Rn) [[unlikely]] w.fail(Sm70Status::BadModifier);
    const Sm70Src src0 = bare(op.src0);
    w.form_imm32(sm20_form("FMul", kFLimm), op.dst, &src0, op.src1.imm);
  } else {
    w.form_a(sm20_form("FMul", kO), &op.dst, bare(op.src0), bare(op.src1), nullptr);
    w.field(sm20_field("FMul", kO, "rounding"), static_cast<uint32_t>(op.rnd));
    w.flag(sm20_field("FMul", kO, "neg0 ^ neg1"), fneg);
  }
  w.flag(sm20_field("FMul", kA, "saturate"), op.saturate);
  w.flag(sm20_field("FMul", kA, "ftz"), op.ftz);
  w.flag(sm20_field("FMul", kA, "dnz"), op.dnz);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20FMnMx& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.form_a(sm20_form("FMnMx", kA), &op.dst, bare(op.src0), bare(op.src1), nullptr);
  float_modifiers<kFMnMx>(w, op.src0, op.src1);
  w.flag(sm20_field("FMnMx", kA, "ftz"), op.ftz);
  w.pred_src(sm20_field("FMnMx", kA, "min: predicate"), sm20_field("FMnMx", kA, "min: invert"), op.min);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Rro& op, InstructionBits* out) const {
  static_assert(sm20_value("Rro", kA, "op", "SinCos") == uint32_t(Sm50RroOp::SinCos) && sm20_value("Rro", kA, "op", "Exp2") == uint32_t(Sm50RroOp::Exp2));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 1, Sm70Status::OutOfRange);
  w.form_b(sm20_form("Rro", kA), op.dst, bare(op.src));
  w.field(sm20_field("Rro", kA, "op"), static_cast<uint32_t>(op.op));
  w.flag(sm20_field("Rro", kA, "src.abs"), op.src.abs);
  w.flag(sm20_field("Rro", kA, "src.neg"), op.src.neg);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20MuFu& op, InstructionBits* out) const {
  static_assert(sm20_value("MuFu", kA, "op", "Cos") == uint32_t(Sm70MuFuOp::Cos) && sm20_value("MuFu", kA, "op", "Sin") == uint32_t(Sm70MuFuOp::Sin) &&
                sm20_value("MuFu", kA, "op", "Exp2") == uint32_t(Sm70MuFuOp::Exp2) && sm20_value("MuFu", kA, "op", "Log2") == uint32_t(Sm70MuFuOp::Log2) &&
                sm20_value("MuFu", kA, "op", "Rcp") == uint32_t(Sm70MuFuOp::Rcp) && sm20_value("MuFu", kA, "op", "Rsq") == uint32_t(Sm70MuFuOp::Rsq) &&
                sm20_value("MuFu", kA, "op", "Rcp64H") == uint32_t(Sm70MuFuOp::Rcp64H) &&
                sm20_value("MuFu", kA, "op", "Rsq64H") == uint32_t(Sm70MuFuOp::Rsq64H));
  Writer w(generation_, op.guard);
  const uint32_t v = static_cast<uint32_t>(op.op);
  // The table lists Cos to Rsq64H and marks every other operation not encodable (Sqrt, Tanh).
  if (op.op == Sm70MuFuOp::Sqrt || op.op == Sm70MuFuOp::Tanh) [[unlikely]] w.fail(Sm70Status::WrongGeneration);
  w.require(v <= static_cast<uint32_t>(Sm70MuFuOp::Rsq64H), Sm70Status::OutOfRange);
  w.require(Writer::is_reg(op.src));
  w.opcode(sm20_unit("MuFu", kA), sm20_opcode("MuFu", kA));
  w.dst(sm20_field("MuFu", kA, "dst").lo, op.dst);
  w.gpr(sm20_field("MuFu", kA, "src: GPR").lo, bare(op.src));
  w.flag(sm20_field("MuFu", kA, "false"), false);
  w.flag(sm20_field("MuFu", kA, "src.abs"), op.src.abs);
  w.flag(sm20_field("MuFu", kA, "src.neg"), op.src.neg);
  w.field(sm20_field("MuFu", kA, "op"), v);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20FSet& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_float_cmp(op.cmp), Sm70Status::OutOfRange);
  w.form_a(sm20_form("FSet", kA), &op.dst, bare(op.src0), bare(op.src1), nullptr);
  w.flag(sm20_field("FSet", kA, "true"), true);   // the 1.0 / 0.0 result (BF)
  float_modifiers<kFSet>(w, op.src0, op.src1);
  w.pred_src(sm20_field("FSet", kA, "True: predicate"), sm20_field("FSet", kA, "True: invert"), op.accum);
  w.field(sm20_field("FSet", kA, "set_float_cmp_op"), static_cast<uint32_t>(op.cmp));
  w.flag(sm20_field("FSet", kA, "ftz"), op.ftz);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20FSetP& op, InstructionBits* out) const {
  static_assert(!sm20_form("FSetP", kA).has_dst);
  Writer w(generation_, op.guard);
  w.require(valid_float_cmp(op.cmp) && valid_set_op(op.set_op), Sm70Status::OutOfRange);
  w.form_a(sm20_form("FSetP", kA), nullptr, bare(op.src0), bare(op.src1), nullptr);
  float_modifiers<kFSetP>(w, op.src0, op.src1);
  setp_common<kFSetP>(w, op.dst, op.accum, op.set_op);
  w.field(sm20_field("FSetP", kA, "set_float_cmp_op"), static_cast<uint32_t>(op.cmp));
  w.flag(sm20_field("FSetP", kA, "ftz"), op.ftz);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20FSwz& op, InstructionBits* out) const {
  static_assert(sm20_value("FSwz", kA, "shuffle", "Quad0") == uint32_t(Sm32SwzShuffle::Quad0) &&
                sm20_value("FSwz", kA, "shuffle", "Quad3") == uint32_t(Sm32SwzShuffle::Quad3) &&
                sm20_value("FSwz", kA, "shuffle", "SwapHorizontal") == uint32_t(Sm32SwzShuffle::SwapHorizontal) &&
                sm20_value("FSwz", kA, "shuffle", "SwapVertical") == uint32_t(Sm32SwzShuffle::SwapVertical));
  constexpr const char* kLane = "for each lane i = 0-3";
  static_assert(sm20_value("FSwz", kLane, "op", "Add") == uint32_t(Sm50SwzOp::Add) && sm20_value("FSwz", kLane, "op", "SubLeft") == uint32_t(Sm50SwzOp::SubLeft) &&
                sm20_value("FSwz", kLane, "op", "SubRight") == uint32_t(Sm50SwzOp::SubRight) &&
                sm20_value("FSwz", kLane, "op", "MoveLeft") == uint32_t(Sm50SwzOp::MoveLeft));
  // The per-lane operation field is written as a formula of the lane: lane i at 33+2i:32+2i.
  static_assert(sm70_detail::starts_with(sm20_row("FSwz", kLane, "op").bits, "33+2i:32+2i"));
  constexpr uint32_t kLaneOps = 32;
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd) && static_cast<uint32_t>(op.shuffle) <= 5, Sm70Status::OutOfRange);
  for (const Sm50SwzOp lane_op : op.ops) w.require(static_cast<uint32_t>(lane_op) <= 3, Sm70Status::OutOfRange);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.require(Writer::is_reg(op.src0) && Writer::is_reg(op.src1));
  w.opcode(sm20_unit("FSwz", kA), sm20_opcode("FSwz", kA));
  w.dst(sm20_field("FSwz", kA, "dst").lo, op.dst);
  w.gpr(sm20_field("FSwz", kA, "src0").lo, op.src0);
  w.gpr(sm20_field("FSwz", kA, "src1").lo, op.src1);
  w.flag(sm20_field("FSwz", kA, "ftz"), op.ftz);
  w.field(sm20_field("FSwz", kA, "shuffle"), static_cast<uint32_t>(op.shuffle));
  w.flag(sm20_field("FSwz", kA, "set_tex_ndv"), op.non_divergent);
  for (uint32_t lane = 0; lane < 4; ++lane) w.at(kLaneOps + 2 * lane, 2, static_cast<uint32_t>(op.ops[lane]));
  w.field(sm20_field("FSwz", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20DAdd& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  pair(w, op.dst);
  pair(w, op.src0);
  pair(w, op.src1);
  w.form_a(sm20_form("DAdd", kA), &op.dst, bare(op.src0), bare(op.src1), nullptr);
  float_modifiers<kDAdd>(w, op.src0, op.src1);
  w.field(sm20_field("DAdd", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20DFma& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src2.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  pair(w, op.dst);
  pair(w, op.src0);
  pair(w, op.src1);
  pair(w, op.src2);
  const Sm70Src src2 = bare(op.src2);
  w.form_a(sm20_form("DFma", kA), &op.dst, bare(op.src0), bare(op.src1), &src2);
  w.flag(sm20_field("DFma", kA, "src2.neg"), op.src2.neg);
  w.flag(sm20_field("DFma", kA, "neg0 ^ neg1"), op.src0.neg != op.src1.neg);
  w.field(sm20_field("DFma", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20DMnMx& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  pair(w, op.dst);
  pair(w, op.src0);
  pair(w, op.src1);
  w.form_a(sm20_form("DMnMx", kA), &op.dst, bare(op.src0), bare(op.src1), nullptr);
  float_modifiers<kDMnMx>(w, op.src0, op.src1);
  w.pred_src(sm20_field("DMnMx", kA, "min: predicate"), sm20_field("DMnMx", kA, "min: invert"), op.min);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20DMul& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  pair(w, op.dst);
  pair(w, op.src0);
  pair(w, op.src1);
  w.form_a(sm20_form("DMul", kA), &op.dst, bare(op.src0), bare(op.src1), nullptr);
  w.flag(sm20_field("DMul", kA, "neg0 ^ neg1"), op.src0.neg != op.src1.neg);
  w.field(sm20_field("DMul", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20DSetP& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_float_cmp(op.cmp) && valid_set_op(op.set_op), Sm70Status::OutOfRange);
  pair(w, op.src0);
  pair(w, op.src1);
  w.form_a(sm20_form("DSetP", kA), nullptr, bare(op.src0), bare(op.src1), nullptr);
  float_modifiers<kDSetP>(w, op.src0, op.src1);
  setp_common<kDSetP>(w, op.dst, op.accum, op.set_op);
  w.field(sm20_field("DSetP", kA, "set_float_cmp_op"), static_cast<uint32_t>(op.cmp));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Bfe& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.base) || !Writer::no_modifiers(op.range)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.form_a(sm20_form("Bfe", kA), &op.dst, op.base, op.range, nullptr);
  w.flag(sm20_field("Bfe", kA, "signed"), op.is_signed);
  w.flag(sm20_field("Bfe", kA, "reverse"), op.reverse);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Flo& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (op.src.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.form_b(sm20_form("Flo", kA), op.dst, bare(op.src));
  w.flag(sm20_field("Flo", kA, "signed"), op.is_signed);
  w.flag(sm20_field("Flo", kA, "return_shift_amount"), op.return_shift_amount);
  w.flag(sm20_field("Flo", kA, "src.not"), op.src.neg);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20IAdd2& op, InstructionBits* out) const {
  // IADD and IADD.X share the forms and the bit positions; .X reads the carry flag (bit 6) and its source flags mean bitwise not.
  static_assert(sm20_form("IAdd2", kO).opcode == sm20_form("IAdd2X", kO).opcode && sm20_form("IAdd2", kILimm).opcode == sm20_form("IAdd2X", kILimm).opcode &&
                sm20_field("IAdd2", kA, "src0.neg").lo == sm20_field("IAdd2X", kA, "src0.not").lo &&
                sm20_field("IAdd2", kA, "src1.neg").lo == sm20_field("IAdd2X", kA, "src1.not").lo &&
                sm20_field("IAdd2", kO, "set_carry_out").lo == sm20_field("IAdd2X", kO, "set_carry_out").lo &&
                sm20_field("IAdd2", kILimm, "set_carry_out").lo == sm20_field("IAdd2X", kILimm, "set_carry_out").lo);
  Writer w(generation_, op.guard);
  if (op.src0.abs || op.src1.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (is_limm_int(op.src1)) {
    const Sm70Src src0 = bare(op.src0);
    w.form_imm32(sm20_form("IAdd2", kILimm), op.dst, &src0, op.src1.imm);
    // The carry-out flag is bit 58, the lowest opcode bit, written after the opcode as NAK does.
    w.flag(sm20_field("IAdd2", kILimm, "set_carry_out"), op.carry_out);
  } else {
    w.form_a(sm20_form("IAdd2", kO), &op.dst, bare(op.src0), bare(op.src1), nullptr);
    w.flag(sm20_field("IAdd2", kO, "set_carry_out"), op.carry_out);
  }
  w.flag(sm20_field("IAdd2", kA, "false"), false);
  if (op.extended) w.flag(sm20_field("IAdd2X", kA, "set_carry_in"), true);
  w.flag(sm20_field("IAdd2", kA, "src0.neg"), op.src0.neg);
  w.flag(sm20_field("IAdd2", kA, "src1.neg"), op.src1.neg);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20IMad& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (op.src0.abs || op.src1.abs || op.src2.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  const Sm70Src src2 = bare(op.src2);
  w.form_a(sm20_form("IMad", kA), &op.dst, bare(op.src0), bare(op.src1), &src2);
  static_assert(sm70_detail::equal(sm20_row_at("IMad", kA, "5").field, "signed") && sm70_detail::equal(sm20_row_at("IMad", kA, "7").field, "signed"));
  w.flag(sm20_field_at("IMad", kA, "5", "signed"), op.is_signed);
  w.flag(sm20_field_at("IMad", kA, "7", "signed"), op.is_signed);
  w.flag(sm20_field("IMad", kA, "neg_c"), op.src2.neg);
  w.flag(sm20_field("IMad", kA, "neg_ab"), op.src0.neg != op.src1.neg);
  w.flag(sm20_field("IMad", kA, "false"), false);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20IMul& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (is_limm_int(op.src1)) {
    w.form_imm32(sm20_form("IMul", kILimm), op.dst, &op.src0, op.src1.imm);
  } else {
    w.form_a(sm20_form("IMul", kO), &op.dst, op.src0, op.src1, nullptr);
  }
  w.flag(sm20_field("IMul", kA, "signed[0]"), op.src0_signed);
  w.flag(sm20_field("IMul", kA, "high"), op.high);
  w.flag(sm20_field("IMul", kA, "signed[1]"), op.src1_signed);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20IMnMx& op, InstructionBits* out) const {
  static_assert(sm20_value("IMnMx", kA, "cmp_type", "U32") == 0 && sm20_value("IMnMx", kA, "cmp_type", "I32") == 1);
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.form_a(sm20_form("IMnMx", kA), &op.dst, op.src0, op.src1, nullptr);
  w.flag(sm20_field("IMnMx", kA, "cmp_type"), op.is_signed);
  w.pred_src(sm20_field("IMnMx", kA, "min: predicate"), sm20_field("IMnMx", kA, "min: invert"), op.min);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20ISetP& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_int_cmp(op.cmp) && valid_set_op(op.set_op), Sm70Status::OutOfRange);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.form_a(sm20_form("ISetP", kA), nullptr, op.src0, op.src1, nullptr);
  w.flag(sm20_field("ISetP", kA, "cmp_type.is_signed()"), op.is_signed);
  w.flag(sm20_field("ISetP", kA, "ex"), op.ex);
  setp_common<kISetP>(w, op.dst, op.accum, op.set_op);
  w.field(sm20_field("ISetP", kA, "set_int_cmp_op"), static_cast<uint32_t>(op.cmp));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Lop2& op, InstructionBits* out) const {
  static_assert(sm20_value("Lop2", kA, "op", "And") == uint32_t(Sm50LogicOp::And) && sm20_value("Lop2", kA, "op", "Or") == uint32_t(Sm50LogicOp::Or) &&
                sm20_value("Lop2", kA, "op", "Xor") == uint32_t(Sm50LogicOp::Xor) && sm20_value("Lop2", kA, "op", "PassB") == uint32_t(Sm50LogicOp::PassB));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 3, Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (is_limm_int(op.src1)) {
    const Sm70Src src0 = bare(op.src0);
    w.form_imm32(sm20_form("Lop2", kILimm), op.dst, &src0, op.src1.imm);
  } else {
    w.form_a(sm20_form("Lop2", kO), &op.dst, bare(op.src0), bare(op.src1), nullptr);
  }
  w.flag(sm20_field("Lop2", kA, "false"), false);
  w.field(sm20_field("Lop2", kA, "op"), static_cast<uint32_t>(op.op));
  w.flag(sm20_field("Lop2", kA, "src1.not"), op.src1.neg);
  w.flag(sm20_field("Lop2", kA, "src0.not"), op.src0.neg);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20PopC& op, InstructionBits* out) const {
  // POPC counts the bits of mask & src; NAK's mask is the inverted zero register (all ones): RZ in source 0 with its not bit.
  static_assert(sm70_detail::equal(sm20_row("PopC", kA, "where mask").field, "where mask = from(0).bnot()"));
  Writer w(generation_, op.guard);
  if (op.src.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.form_a(sm20_form("PopC", kA), &op.dst, Sm70Src::zero(), bare(op.src), nullptr);
  w.flag(sm20_field("PopC", kA, "src.not"), op.src.neg);
  w.flag(sm20_field("PopC", kA, "mask.not"), true);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Shl& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.src) || !Writer::no_modifiers(op.shift)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.form_a(sm20_form("Shl", kA), &op.dst, op.src, op.shift, nullptr);
  w.flag(sm20_field("Shl", kA, "wrap"), op.wrap);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Shr& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.src) || !Writer::no_modifiers(op.shift)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.form_a(sm20_form("Shr", kA), &op.dst, op.src, op.shift, nullptr);
  w.flag(sm20_field("Shr", kA, "signed"), op.is_signed);
  w.flag(sm20_field("Shr", kA, "wrap"), op.wrap);
  return w.finish(out);
}

}  // namespace hardware::nv_isa
