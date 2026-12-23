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

// The SM 3.2 - 3.7 arithmetic instructions (NAK tables of docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md): every opcode, field and enumeration
// value is looked up in the generated rows at compile time.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Writer.hpp"

namespace hardware::nv_isa {

using sm32_writer::Writer;
using sm32_writer::alu_form;

namespace {

constexpr const char* kFloatCmp = "set_float_cmp_op (SM32Encoder)";
constexpr const char* kIntCmp = "set_int_cmp_op (SM32Encoder)";
constexpr const char* kPredSet = "set_pred_set_op (SM32Encoder)";
static_assert(sm32_value(kFloatCmp, "always", "op", "OrdLt") == uint32_t(Sm70FloatCmp::OrdLt) &&
              sm32_value(kFloatCmp, "always", "op", "OrdGe") == uint32_t(Sm70FloatCmp::OrdGe) &&
              sm32_value(kFloatCmp, "always", "op", "IsNum") == uint32_t(Sm70FloatCmp::IsNum) &&
              sm32_value(kFloatCmp, "always", "op", "IsNan") == uint32_t(Sm70FloatCmp::IsNan) &&
              sm32_value(kFloatCmp, "always", "op", "UnordLt") == uint32_t(Sm70FloatCmp::UnordLt) &&
              sm32_value(kFloatCmp, "always", "op", "UnordGe") == uint32_t(Sm70FloatCmp::UnordGe));
static_assert(sm32_value(kIntCmp, "always", "op", "False") == uint32_t(Sm70IntCmp::False) &&
              sm32_value(kIntCmp, "always", "op", "Lt") == uint32_t(Sm70IntCmp::Lt) &&
              sm32_value(kIntCmp, "always", "op", "Ne") == uint32_t(Sm70IntCmp::Ne) &&
              sm32_value(kIntCmp, "always", "op", "True") == uint32_t(Sm70IntCmp::True));
static_assert(sm32_value(kPredSet, "always", "op", "And") == uint32_t(Sm70PredSetOp::And) &&
              sm32_value(kPredSet, "always", "op", "Xor") == uint32_t(Sm70PredSetOp::Xor));
static_assert(sm32_value("FAdd", "otherwise", "rounding rnd_mode", "RM") == uint32_t(Sm70Rounding::Rm) &&
              sm32_value("FAdd", "otherwise", "rounding rnd_mode", "RZ") == uint32_t(Sm70Rounding::Rz));

bool valid_float_cmp(Sm70FloatCmp c) {
  const uint32_t v = static_cast<uint32_t>(c);
  return v >= 1 && v <= 0x0e;
}
bool valid_int_cmp(Sm70IntCmp c) { return static_cast<uint32_t>(c) <= 7; }
bool valid_set_op(Sm70PredSetOp op) { return static_cast<uint32_t>(op) <= 2; }
bool valid_rounding(Sm70Rounding r) { return static_cast<uint32_t>(r) <= 3; }

// A source whose modifiers the operation writes itself: the same operand without them.
Sm70Src bare(const Sm70Src& s) {
  Sm70Src b = s;
  b.neg = false;
  b.abs = false;
  return b;
}
bool is_limm_float(const Sm70Src& s) { return s.kind == Sm70Src::Kind::Imm32 && !sm50_float_imm_fits(s.imm); }
bool is_limm_int(const Sm70Src& s) { return s.kind == Sm70Src::Kind::Imm32 && !sm50_int_imm_fits(s.imm); }

constexpr const char* kFLimm = "if src1 is a 32-bit immediate that does not fit 20 bits";
constexpr const char* kILimm = "if let (limm) = src1.as_imm_not_i20()";

// The 32-bit immediate forms: opcode, form selector, destination and source 0 at the ALU positions, the value at 54:23.
void limm_form(Writer& w, uint32_t opcode, uint32_t form, BitRange value_field, const Sm70Dst& dst, const Sm70Src& src0, uint32_t value) {
  w.opcode(opcode, form);
  w.dst(sm32_writer::kDst, dst);
  w.gpr(sm32_writer::kSrc0, bare(src0));
  w.field(value_field, value);
}
consteval bool limm_layout(const char* instruction, const char* condition, const char* value) {
  return sm32_field(instruction, condition, "dst: GPR").lo == sm32_writer::kDst && sm32_field(instruction, condition, "src0: GPR").lo == sm32_writer::kSrc0 &&
         sm32_field(instruction, condition, value).lo == sm32_writer::kLimm && sm32_field(instruction, condition, value).width == 32;
}
static_assert(limm_layout("FAdd", kFLimm, "imm32") && limm_layout("FMul", kFLimm, "limm") && limm_layout("IAdd2", kILimm, "limm") &&
              limm_layout("IAdd2X", kILimm, "limm") && limm_layout("IMul", kILimm, "limm") && limm_layout("Lop2", kILimm, "limm"));

// The predicate-writing comparisons (FSETP, DSETP, ISETP): the unused second predicate at 4:2 is PT, the result at 7:5.
template <const char* kName>
void setp_common(Writer& w, uint8_t dst, const Sm70Pred& accum, Sm70PredSetOp set_op) {
  w.pred_dst(sm32_field(kName, "always", "unused"), kSm70True);
  w.pred_dst(sm32_field(kName, "always", "dst: predicate"), dst);
  w.pred_src(sm32_field(kName, "always", "accum: predicate"), sm32_field(kName, "always", "accum: invert"), accum);
  w.field(sm32_field(kName, "always", "set_pred_set_op"), static_cast<uint32_t>(set_op));
}
constexpr char kFSetPName[] = "FSetP";
constexpr char kDSetPName[] = "DSetP";
constexpr char kISetPName[] = "ISetP";

}  // namespace

Sm32Status Sm32Encoder::encode(const Sm32FAdd& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (is_limm_float(op.src1)) {
    // The 32-bit immediate form keeps source 1's negate and abs bits; it has no rounding or saturation.
    if (op.saturate || op.rnd != Sm70Rounding::Rn || op.src1.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
    if (op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
    limm_form(w, sm32_opcode("FAdd", kFLimm), sm32_form_selector("FAdd", kFLimm), sm32_field("FAdd", kFLimm, "imm32"), op.dst,
              op.src0, op.src1.imm);
    w.flag(sm32_field("FAdd", kFLimm, "src0: abs"), op.src0.abs);
    w.flag(sm32_field("FAdd", kFLimm, "src0: neg"), op.src0.neg);
    w.flag(sm32_field("FAdd", kFLimm, "src1.neg"), op.src1.neg);
    w.flag(sm32_field("FAdd", kFLimm, "src1.abs"), op.src1.abs);
    w.flag(sm32_field("FAdd", kFLimm, "ftz"), op.ftz);
    return w.finish(out);
  }
  constexpr const char* kO = "otherwise";
  w.alu(alu_form("FAdd", kO), op.src1.kind == Sm70Src::Kind::Imm32 ? op.src1 : bare(op.src1), nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.src0(bare(op.src0), BitRange{}, BitRange{});
  w.flag(sm32_field("FAdd", kO, "src0.neg"), op.src0.neg);
  w.flag(sm32_field("FAdd", kO, "src0.abs"), op.src0.abs);
  w.flag(sm32_field("FAdd", kO, "src1.neg"), op.src1.neg && op.src1.kind != Sm70Src::Kind::Imm32);
  w.flag(sm32_field("FAdd", kO, "src1.abs"), op.src1.abs && op.src1.kind != Sm70Src::Kind::Imm32);
  w.field(sm32_field("FAdd", kO, "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm32_field("FAdd", kO, "ftz"), op.ftz);
  w.flag(sm32_field("FAdd", kO, "saturate"), op.saturate);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32FFma& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src2.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  const Sm70Src src2 = bare(op.src2);
  w.alu(alu_form("FFma", kA), bare(op.src1), &src2);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, bare(op.src0));
  w.flag(sm32_field("FFma", kA, "fneg_fmul"), op.src0.neg != op.src1.neg);
  w.flag(sm32_field("FFma", kA, "src2.neg"), op.src2.neg);
  w.flag(sm32_field("FFma", kA, "saturate"), op.saturate);
  w.field(sm32_field("FFma", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm32_field("FFma", kA, "ftz"), op.ftz);
  w.flag(sm32_field("FFma", kA, "dnz"), op.dnz);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32FMul& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  const bool fneg = op.src0.neg != op.src1.neg;
  if (is_limm_float(op.src1)) {
    // The 32-bit immediate form has no product sign and no rounding mode.
    if (fneg || op.rnd != Sm70Rounding::Rn) [[unlikely]] w.fail(Sm70Status::BadModifier);
    limm_form(w, sm32_opcode("FMul", kFLimm), sm32_form_selector("FMul", kFLimm), sm32_field("FMul", kFLimm, "limm"), op.dst,
              op.src0, op.src1.imm);
    w.flag(sm32_field("FMul", kFLimm, "ftz"), op.ftz);
    w.flag(sm32_field("FMul", kFLimm, "dnz"), op.dnz);
    w.flag(sm32_field("FMul", kFLimm, "saturate"), op.saturate);
    return w.finish(out);
  }
  constexpr const char* kO = "otherwise";
  w.alu(alu_form("FMul", kO), bare(op.src1), nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, bare(op.src0));
  w.field(sm32_field("FMul", kO, "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm32_field("FMul", kO, "ftz"), op.ftz);
  w.flag(sm32_field("FMul", kO, "dnz"), op.dnz);
  w.flag(sm32_field("FMul", kO, "fneg"), fneg);
  w.flag(sm32_field("FMul", kO, "saturate"), op.saturate);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32FMnMx& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  Writer w(generation_, op.guard);
  const bool imm = op.src1.kind == Sm70Src::Kind::Imm32;
  w.alu(alu_form("FMnMx", kA), imm ? op.src1 : bare(op.src1), nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.src0(bare(op.src0), BitRange{}, BitRange{});
  w.pred_src(sm32_field("FMnMx", kA, "min: predicate"), sm32_field("FMnMx", kA, "min: invert"), op.min);
  w.flag(sm32_field("FMnMx", kA, "ftz"), op.ftz);
  w.flag(sm32_field("FMnMx", kA, "src1.neg"), op.src1.neg && !imm);
  w.flag(sm32_field("FMnMx", kA, "src0.abs"), op.src0.abs);
  w.flag(sm32_field("FMnMx", kA, "src0.neg"), op.src0.neg);
  w.flag(sm32_field("FMnMx", kA, "src1.abs"), op.src1.abs && !imm);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Rro& op, InstructionBits* out) const {
  constexpr const char* kR = "src is GPR or RZ";
  constexpr const char* kC = "src is c[] constant";
  static_assert(sm32_form_selector("Rro", kR) == sm32_form_selector("Rro", kC) && sm32_field("Rro", kR, "src").lo == sm32_writer::kSrc1 &&
                sm32_field("Rro", kC, "cb").lo == sm32_writer::kCbOffset);
  static_assert(sm32_value("Rro", "always", "op", "Exp2") == uint32_t(Sm50RroOp::Exp2));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 1, Sm70Status::OutOfRange);
  w.reg_or_cbuf(sm32_opcode("Rro", kR), sm32_opcode("Rro", kC), sm32_form_selector("Rro", kR), bare(op.src));
  w.dst(sm32_field("Rro", "always", "dst").lo, op.dst);
  w.field(sm32_field("Rro", "always", "op"), static_cast<uint32_t>(op.op));
  w.flag(sm32_field("Rro", "always", "src.neg"), op.src.neg);
  w.flag(sm32_field("Rro", "always", "src.abs"), op.src.abs);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32MuFu& op, InstructionBits* out) const {
  static_assert(sm32_value("MuFu", "always", "op", "Cos") == uint32_t(Sm70MuFuOp::Cos) &&
                sm32_value("MuFu", "always", "op", "Rcp") == uint32_t(Sm70MuFuOp::Rcp) &&
                sm32_value("MuFu", "always", "op", "Rsq64H") == uint32_t(Sm70MuFuOp::Rsq64H) &&
                sm32_not_encodable("MuFu", "always", "op", "Sqrt") && sm32_not_encodable("MuFu", "always", "op", "Tanh"));
  Writer w(generation_, op.guard);
  const uint32_t v = static_cast<uint32_t>(op.op);
  if (op.op == Sm70MuFuOp::Sqrt || op.op == Sm70MuFuOp::Tanh) [[unlikely]] w.fail(Sm70Status::WrongGeneration);
  w.require(v <= static_cast<uint32_t>(Sm70MuFuOp::Tanh), Sm70Status::OutOfRange);
  w.require(Writer::is_reg(op.src));
  w.opcode(sm32_opcode("MuFu", "always"), sm32_form_selector("MuFu", "always"));
  w.dst(sm32_field("MuFu", "always", "dst").lo, op.dst);
  w.src0(op.src, sm32_field("MuFu", "always", "src: neg"), sm32_field("MuFu", "always", "src: abs"));
  static_assert(sm32_field("MuFu", "always", "src: GPR").lo == sm32_writer::kSrc0);
  w.field(sm32_field("MuFu", "always", "op"), v);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32FSet& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  Writer w(generation_, op.guard);
  w.require(valid_float_cmp(op.cmp), Sm70Status::OutOfRange);
  const bool imm = op.src1.kind == Sm70Src::Kind::Imm32;
  w.alu(alu_form("FSet", kA), imm ? op.src1 : bare(op.src1), nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.src0(bare(op.src0), BitRange{}, BitRange{});
  w.pred_src(sm32_field("FSet", kA, "True: predicate"), sm32_field("FSet", kA, "True: invert"), op.accum);
  w.flag(sm32_field("FSet", kA, "src0.neg"), op.src0.neg);
  w.flag(sm32_field("FSet", kA, "src1.abs"), op.src1.abs && !imm);
  w.field(sm32_field("FSet", kA, "set_float_cmp_op"), static_cast<uint32_t>(op.cmp));
  w.flag(sm32_field("FSet", kA, "true"), true);   // the 1.0 / 0.0 result (BF)
  w.flag(sm32_field("FSet", kA, "src1.neg"), op.src1.neg && !imm);
  w.flag(sm32_field("FSet", kA, "src0.abs"), op.src0.abs);
  w.flag(sm32_field("FSet", kA, "ftz"), op.ftz);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32FSetP& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  Writer w(generation_, op.guard);
  w.require(valid_float_cmp(op.cmp) && valid_set_op(op.set_op), Sm70Status::OutOfRange);
  const bool imm = op.src1.kind == Sm70Src::Kind::Imm32;
  static_assert(!sm32_alu_form("FSetP", kA).has_dst);
  w.alu(alu_form("FSetP", kA), imm ? op.src1 : bare(op.src1), nullptr);
  w.src0(bare(op.src0), BitRange{}, BitRange{});
  setp_common<kFSetPName>(w, op.dst, op.accum, op.set_op);
  w.flag(sm32_field("FSetP", kA, "src1.neg"), op.src1.neg && !imm);
  w.flag(sm32_field("FSetP", kA, "src0.abs"), op.src0.abs);
  w.flag(sm32_field("FSetP", kA, "src0.neg"), op.src0.neg);
  w.flag(sm32_field("FSetP", kA, "src1.abs"), op.src1.abs && !imm);
  w.flag(sm32_field("FSetP", kA, "ftz"), op.ftz);
  w.field(sm32_field("FSetP", kA, "set_float_cmp_op"), static_cast<uint32_t>(op.cmp));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32FSwz& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  constexpr const char* kLane = "for each lane i = 0-3";
  // The lane fields are written as a formula of the lane; the formula itself is checked here (lane i at 31 + 2i).
  static_assert(sm70_detail::equal(sm32_row("FSwz", kLane, "op").bits, "32+2i:31+2i (lane 0 at 32:31, lane 3 at 38:37)"));
  static_assert(sm32_value("FSwz", kLane, "op", "SubRight") == uint32_t(Sm50SwzOp::SubRight) &&
                sm32_value("FSwz", kLane, "op", "MoveLeft") == uint32_t(Sm50SwzOp::MoveLeft));
  static_assert(sm32_value("FSwz", kA, "shuffle", "SwapVertical") == uint32_t(Sm32SwzShuffle::SwapVertical) &&
                sm32_value("FSwz", kA, "rnd_mode", "Zero") == uint32_t(Sm70Rounding::Rz));
  // Two rows read "src1": the one at 17:10 is source 0's slot (6.3).
  constexpr BitRange kSrc0Slot = sm32_field_at("FSwz", kA, "17:10", "src1");
  constexpr BitRange kSrc1Slot = sm32_field_at("FSwz", kA, "30:23", "src1");
  static_assert(kSrc0Slot.lo == sm32_writer::kSrc0 && kSrc1Slot.lo == sm32_writer::kSrc1);
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd) && static_cast<uint32_t>(op.shuffle) <= 5, Sm70Status::OutOfRange);
  w.require(Writer::no_modifiers(op.src0) && Writer::no_modifiers(op.src1), Sm70Status::BadModifier);
  for (const Sm50SwzOp lane : op.ops) w.require(static_cast<uint32_t>(lane) <= 3, Sm70Status::OutOfRange);
  w.opcode(sm32_opcode("FSwz", kA), sm32_form_selector("FSwz", kA));
  w.dst(sm32_field("FSwz", kA, "dst").lo, op.dst);
  w.gpr(kSrc0Slot.lo, op.src0);
  w.gpr(kSrc1Slot.lo, op.src1);
  w.field(sm32_field("FSwz", kA, "rnd_mode"), static_cast<uint32_t>(op.rnd));
  uint32_t lane_lo = 31;
  for (const Sm50SwzOp lane : op.ops) {
    w.at(lane_lo, 2, static_cast<uint32_t>(lane));
    lane_lo += 2;
  }
  w.field(sm32_field("FSwz", kA, "shuffle"), static_cast<uint32_t>(op.shuffle));
  w.flag(sm32_field("FSwz", kA, "set_tex_ndv"), op.non_divergent);
  w.flag(sm32_field("FSwz", kA, "ftz"), op.ftz);
  w.flag(sm32_field("FSwz", kA, "false"), false);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32DAdd& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  const bool imm = op.src1.kind == Sm70Src::Kind::Imm32;
  w.alu(alu_form("DAdd", kA), imm ? op.src1 : bare(op.src1), nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.src0(bare(op.src0), BitRange{}, BitRange{});
  w.field(sm32_field("DAdd", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm32_field("DAdd", kA, "src1.neg"), op.src1.neg && !imm);
  w.flag(sm32_field("DAdd", kA, "src0.abs"), op.src0.abs);
  w.flag(sm32_field("DAdd", kA, "src0.neg"), op.src0.neg);
  w.flag(sm32_field("DAdd", kA, "src1.abs"), op.src1.abs && !imm);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32DFma& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src2.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  const Sm70Src src2 = bare(op.src2);
  w.alu(alu_form("DFma", kA), bare(op.src1), &src2);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, bare(op.src0));
  w.flag(sm32_field("DFma", kA, "fneg_fmul"), op.src0.neg != op.src1.neg);
  w.flag(sm32_field("DFma", kA, "src2.neg"), op.src2.neg);
  w.field(sm32_field("DFma", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32DMnMx& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  Writer w(generation_, op.guard);
  const bool imm = op.src1.kind == Sm70Src::Kind::Imm32;
  w.alu(alu_form("DMnMx", kA), imm ? op.src1 : bare(op.src1), nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.src0(bare(op.src0), BitRange{}, BitRange{});
  w.pred_src(sm32_field("DMnMx", kA, "min: predicate"), sm32_field("DMnMx", kA, "min: invert"), op.min);
  w.flag(sm32_field("DMnMx", kA, "src1.neg"), op.src1.neg && !imm);
  w.flag(sm32_field("DMnMx", kA, "src0.abs"), op.src0.abs);
  w.flag(sm32_field("DMnMx", kA, "src0.neg"), op.src0.neg);
  w.flag(sm32_field("DMnMx", kA, "src1.abs"), op.src1.abs && !imm);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32DMul& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.alu(alu_form("DMul", kA), bare(op.src1), nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, bare(op.src0));
  w.field(sm32_field("DMul", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm32_field("DMul", kA, "fneg"), op.src0.neg != op.src1.neg);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32DSetP& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  Writer w(generation_, op.guard);
  w.require(valid_float_cmp(op.cmp) && valid_set_op(op.set_op), Sm70Status::OutOfRange);
  const bool imm = op.src1.kind == Sm70Src::Kind::Imm32;
  w.alu(alu_form("DSetP", kA), imm ? op.src1 : bare(op.src1), nullptr);
  w.src0(bare(op.src0), BitRange{}, BitRange{});
  setp_common<kDSetPName>(w, op.dst, op.accum, op.set_op);
  w.flag(sm32_field("DSetP", kA, "src1.neg"), op.src1.neg && !imm);
  w.flag(sm32_field("DSetP", kA, "src0.abs"), op.src0.abs);
  w.flag(sm32_field("DSetP", kA, "src0.neg"), op.src0.neg);
  w.flag(sm32_field("DSetP", kA, "src1.abs"), op.src1.abs && !imm);
  w.field(sm32_field("DSetP", kA, "set_float_cmp_op"), static_cast<uint32_t>(op.cmp));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Bfe& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(Writer::no_modifiers(op.base) && Writer::no_modifiers(op.range), Sm70Status::BadModifier);
  w.alu(alu_form("Bfe", "always"), op.range, nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, op.base);
  w.flag(sm32_field("Bfe", "always", "reverse"), op.reverse);
  w.flag(sm32_field("Bfe", "always", "signed"), op.is_signed);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Flo& op, InstructionBits* out) const {
  constexpr const char* kR = "src is GPR or RZ";
  constexpr const char* kC = "src is c[] constant";
  static_assert(sm32_field("Flo", kR, "src").lo == sm32_writer::kSrc1 && sm32_field("Flo", kC, "cb").lo == sm32_writer::kCbOffset);
  Writer w(generation_, op.guard);
  w.require(!op.src.abs, Sm70Status::BadModifier);
  w.reg_or_cbuf(sm32_opcode("Flo", kR), sm32_opcode("Flo", kC), sm32_form_selector("Flo", kR), bare(op.src));
  w.flag(sm32_field("Flo", "always", "src.not"), op.src.neg);
  w.flag(sm32_field("Flo", "always", "return_shift_amount"), op.return_shift_amount);
  w.flag(sm32_field("Flo", "always", "signed"), op.is_signed);
  w.dst(sm32_field("Flo", "always", "dst").lo, op.dst);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32IAdd2& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (op.src0.abs || op.src1.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (is_limm_int(op.src1)) {
    if (op.src1.neg) [[unlikely]] w.fail(Sm70Status::BadModifier);   // the caller negates the value
    if (op.extended) {
      limm_form(w, sm32_opcode("IAdd2X", kILimm), sm32_form_selector("IAdd2X", kILimm), sm32_field("IAdd2X", kILimm, "limm"),
                op.dst, op.src0, op.src1.imm);
      w.flag(sm32_field("IAdd2X", kILimm, "src0.not"), op.src0.neg);
      w.flag(sm32_field("IAdd2X", kILimm, "carry_out"), op.carry_out);
      w.flag(sm32_field("IAdd2X", kILimm, "true"), true);
    } else {
      limm_form(w, sm32_opcode("IAdd2", kILimm), sm32_form_selector("IAdd2", kILimm), sm32_field("IAdd2", kILimm, "limm"),
                op.dst, op.src0, op.src1.imm);
      w.flag(sm32_field("IAdd2", kILimm, "src0.neg"), op.src0.neg);
      w.flag(sm32_field("IAdd2", kILimm, "carry_out"), op.carry_out);
      w.flag(sm32_field("IAdd2", kILimm, "false"), false);
    }
    return w.finish(out);
  }
  constexpr const char* kO = "otherwise";
  static_assert(sm32_field("IAdd2", kO, "src0.neg").lo == sm32_field("IAdd2X", kO, "src0.not").lo &&
                sm32_field("IAdd2", kO, "src1.neg").lo == sm32_field("IAdd2X", kO, "src1.not").lo &&
                sm32_field("IAdd2", kO, "carry_out").lo == sm32_field("IAdd2X", kO, "carry_out").lo &&
                sm32_field("IAdd2", kO, "false").lo == sm32_field("IAdd2X", kO, "true").lo &&
                sm32_alu_form("IAdd2", kO).reg == sm32_alu_form("IAdd2X", kO).reg && sm32_alu_form("IAdd2", kO).imm == sm32_alu_form("IAdd2X", kO).imm);
  const bool imm = op.src1.kind == Sm70Src::Kind::Imm32;
  w.alu(alu_form("IAdd2", kO), imm ? op.src1 : bare(op.src1), nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, bare(op.src0));
  w.flag(sm32_field("IAdd2", kO, "src0.neg"), op.src0.neg);
  w.flag(sm32_field("IAdd2", kO, "src1.neg"), op.src1.neg && !imm);
  w.flag(sm32_field("IAdd2", kO, "carry_out"), op.carry_out);
  w.flag(sm32_field("IAdd2", kO, "false"), op.extended);   // 46: the carry input (IADD.X)
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32IMad& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  constexpr BitRange kSigned56 = sm32_field_at("IMad", kA, "56", "signed");
  constexpr BitRange kSigned51 = sm32_field_at("IMad", kA, "51", "signed");
  Writer w(generation_, op.guard);
  if (op.src0.abs || op.src1.abs || op.src2.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  const Sm70Src src2 = bare(op.src2);
  w.alu(alu_form("IMad", kA), bare(op.src1), &src2);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, bare(op.src0));
  w.flag(kSigned56, op.is_signed);
  w.flag(sm32_field("IMad", kA, "src0.neg ^ src1.neg"), op.src0.neg != op.src1.neg);
  w.flag(sm32_field("IMad", kA, "src2.neg"), op.src2.neg);
  w.flag(kSigned51, op.is_signed);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32IMul& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(Writer::no_modifiers(op.src0) && Writer::no_modifiers(op.src1), Sm70Status::BadModifier);
  if (is_limm_int(op.src1)) {
    limm_form(w, sm32_opcode("IMul", kILimm), sm32_form_selector("IMul", kILimm), sm32_field("IMul", kILimm, "limm"), op.dst,
              op.src0, op.src1.imm);
    w.flag(sm32_field("IMul", kILimm, "signed[1]"), op.src1_signed);
    w.flag(sm32_field("IMul", kILimm, "signed[0]"), op.src0_signed);
    w.flag(sm32_field("IMul", kILimm, "high"), op.high);
    return w.finish(out);
  }
  constexpr const char* kO = "otherwise";
  w.alu(alu_form("IMul", kO), op.src1, nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, op.src0);
  w.flag(sm32_field("IMul", kO, "signed[1]"), op.src1_signed);
  w.flag(sm32_field("IMul", kO, "signed[0]"), op.src0_signed);
  w.flag(sm32_field("IMul", kO, "high"), op.high);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32IMnMx& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  static_assert(sm32_value("IMnMx", kA, "cmp_type", "I32") == 1 && sm32_value("IMnMx", kA, "cmp_type", "U32") == 0);
  Writer w(generation_, op.guard);
  w.require(Writer::no_modifiers(op.src0) && Writer::no_modifiers(op.src1), Sm70Status::BadModifier);
  w.alu(alu_form("IMnMx", kA), op.src1, nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, op.src0);
  w.pred_src(sm32_field("IMnMx", kA, "min: predicate"), sm32_field("IMnMx", kA, "min: invert"), op.min);
  w.flag(sm32_field("IMnMx", kA, "cmp_type"), op.is_signed);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32ISetP& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  static_assert(sm32_value("ISetP", kA, "cmp_type", "I32") == 1);
  Writer w(generation_, op.guard);
  w.require(valid_int_cmp(op.cmp) && valid_set_op(op.set_op), Sm70Status::OutOfRange);
  w.require(Writer::no_modifiers(op.src0) && Writer::no_modifiers(op.src1), Sm70Status::BadModifier);
  w.alu(alu_form("ISetP", kA), op.src1, nullptr);
  w.gpr(sm32_writer::kSrc0, op.src0);
  setp_common<kISetPName>(w, op.dst, op.accum, op.set_op);
  w.flag(sm32_field("ISetP", kA, "ex"), op.ex);
  w.flag(sm32_field("ISetP", kA, "cmp_type"), op.is_signed);
  w.field(sm32_field("ISetP", kA, "set_int_cmp_op"), static_cast<uint32_t>(op.cmp));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Lop2& op, InstructionBits* out) const {
  static_assert(sm32_value("Lop2", kILimm, "op", "Xor") == uint32_t(Sm50LogicOp::Xor) && sm32_not_encodable("Lop2", kILimm, "op", "PassB") &&
                sm32_value("Lop2", "otherwise", "op", "PassB") == uint32_t(Sm50LogicOp::PassB) &&
                sm32_value("Lop2", "otherwise", "op", "Or") == uint32_t(Sm50LogicOp::Or));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 3, Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (is_limm_int(op.src1)) {
    if (op.op == Sm50LogicOp::PassB) [[unlikely]] w.fail(Sm70Status::BadOperand);   // "PassB = not encodable" (a MOV of the immediate)
    limm_form(w, sm32_opcode("Lop2", kILimm), sm32_form_selector("Lop2", kILimm), sm32_field("Lop2", kILimm, "limm"), op.dst,
              op.src0, op.src1.imm);
    w.field(sm32_field("Lop2", kILimm, "op"), static_cast<uint32_t>(op.op));
    w.flag(sm32_field("Lop2", kILimm, "src0.not"), op.src0.neg);
    w.flag(sm32_field("Lop2", kILimm, "src1.not"), op.src1.neg);
    return w.finish(out);
  }
  constexpr const char* kO = "otherwise";
  const bool imm = op.src1.kind == Sm70Src::Kind::Imm32;
  w.alu(alu_form("Lop2", kO), imm ? op.src1 : bare(op.src1), nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, bare(op.src0));
  w.flag(sm32_field("Lop2", kO, "src0.not"), op.src0.neg);
  w.flag(sm32_field("Lop2", kO, "src1.not"), op.src1.neg && !imm);
  w.field(sm32_field("Lop2", kO, "op"), static_cast<uint32_t>(op.op));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32PopC& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  Writer w(generation_, op.guard);
  w.require(!op.src.abs && op.src.swizzle == Sm70Swizzle::None, Sm70Status::BadModifier);
  const bool imm = op.src.kind == Sm70Src::Kind::Imm32;
  w.alu(alu_form("PopC", kA), imm ? op.src : bare(op.src), nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  // Source 0 is the mask, all ones: RZ inverted.
  w.gpr(sm32_writer::kSrc0, Sm70Src::zero());
  w.flag(sm32_field("PopC", kA, "mask.not"), true);
  w.flag(sm32_field("PopC", kA, "src.not"), op.src.neg && !imm);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Shf& op, InstructionBits* out) const {
  constexpr const char* kA = "always";
  static_assert(sm32_value("Shf", kA, "data_type", "I32") == 0 && sm32_value("Shf", kA, "data_type", "U32") == 0 &&
                sm32_value("Shf", kA, "data_type", "U64") == 2 && sm32_value("Shf", kA, "data_type", "I64") == 3);
  constexpr BitRange kType = sm32_field("Shf", kA, "data_type");
  static_assert(kType.lo == 40 && kType.width == 2);
  Writer w(generation_, op.guard);
  uint32_t type = 0;
  switch (op.type) {
    case Sm70ShfType::I32:
    case Sm70ShfType::U32: type = 0; break;
    case Sm70ShfType::U64: type = 2; break;
    case Sm70ShfType::I64: type = 3; break;
    default: w.fail(Sm70Status::OutOfRange); break;
  }
  w.require(Writer::no_modifiers(op.low) && Writer::no_modifiers(op.high) && Writer::no_modifiers(op.shift), Sm70Status::BadModifier);
  // The type at 41:40 lies inside source 1's immediate / constant-buffer field (41:23): a constant-buffer shift would lose its buffer bits,
  // and an immediate shift must leave bits 17 and 18 of the field (and its sign) clear.
  if (op.shift.kind == Sm70Src::Kind::CBuf) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if (op.shift.kind == Sm70Src::Kind::Imm32 && op.shift.imm >= (1u << 17)) [[unlikely]] w.fail(Sm70Status::OutOfRange);
  const Sm70Src high = op.high;
  constexpr Sm32AluForm kRight = alu_form("Shf", "if right");
  constexpr Sm32AluForm kLeft = alu_form("Shf", "otherwise");
  w.alu(op.right ? kRight : kLeft, op.shift, &high);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, op.low);
  w.flag(sm32_field("Shf", kA, "wrap"), op.wrap);
  w.flag(sm32_field_at("Shf", kA, "52", "false"), false);
  w.flag(sm32_field("Shf", kA, "right && dst_high"), op.right && op.dst_high);
  w.flag(sm32_field_at("Shf", kA, "50", "false"), false);
  w.field(kType, type);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Shl& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(Writer::no_modifiers(op.src) && Writer::no_modifiers(op.shift), Sm70Status::BadModifier);
  w.alu(alu_form("Shl", "always"), op.shift, nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, op.src);
  w.flag(sm32_field("Shl", "always", "wrap"), op.wrap);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Shr& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(Writer::no_modifiers(op.src) && Writer::no_modifiers(op.shift), Sm70Status::BadModifier);
  w.alu(alu_form("Shr", "always"), op.shift, nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, op.src);
  w.flag(sm32_field("Shr", "always", "wrap"), op.wrap);
  w.flag(sm32_field("Shr", "always", "signed"), op.is_signed);
  return w.finish(out);
}

}  // namespace hardware::nv_isa
