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

// The SM 3.2 - 3.7 conversions and moves (NAK tables F2F, F2I, I2F, I2I, Mov, Prmt, Sel, Shfl and PSetP of
// docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md). Every opcode, field and enumeration value comes from the generated rows.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Writer.hpp"

namespace hardware::nv_isa {

using sm32_writer::Writer;
using sm32_writer::alu_form;

namespace {

constexpr const char* kR = "src is GPR or RZ";
constexpr const char* kC = "src is c[] constant";
constexpr const char* kA = "always";

constexpr uint32_t int_size_log2(Sm50IntType t) { return static_cast<uint32_t>(t) / 2; }   // U8/S8 0, U16/S16 1, U32/S32 2, U64/S64 3
constexpr bool int_signed(Sm50IntType t) { return (static_cast<uint32_t>(t) & 1) != 0; }
bool valid_int_type(Sm50IntType t) { return static_cast<uint32_t>(t) <= static_cast<uint32_t>(Sm50IntType::S64); }
bool valid_float_type(Sm50FloatType t) { return static_cast<uint32_t>(t) >= 1 && static_cast<uint32_t>(t) <= 3; }
bool valid_rounding(Sm70Rounding r) { return static_cast<uint32_t>(r) <= 3; }
bool valid_set_op(Sm70PredSetOp op) { return static_cast<uint32_t>(op) <= 2; }
// The registers a value takes: two for the 64-bit types.
constexpr uint32_t float_registers(Sm50FloatType t) { return t == Sm50FloatType::F64 ? 2 : 1; }
constexpr uint32_t int_registers(Sm50IntType t) { return int_size_log2(t) == 3 ? 2 : 1; }

static_assert(sm32_value("F2F", kA, "rounding rnd_mode", "RN") == uint32_t(Sm70Rounding::Rn) &&
              sm32_value("F2F", kA, "rounding rnd_mode", "RM") == uint32_t(Sm70Rounding::Rm) &&
              sm32_value("F2F", kA, "rounding rnd_mode", "RP") == uint32_t(Sm70Rounding::Rp) &&
              sm32_value("F2F", kA, "rounding rnd_mode", "RZ") == uint32_t(Sm70Rounding::Rz));

// A conversion's source: a register (30:23) or a constant-buffer word (41:23), each with its own opcode; the type sizes at 11:10 / 13:12
// are log2 of the byte count, and the 64-bit types take aligned register pairs.
template <const char* kName>
void conversion_source(Writer& w, const Sm70Src& src, uint32_t src_registers) {
  static_assert(sm32_field(kName, kR, "src: GPR").lo == sm32_writer::kSrc1 && sm32_field(kName, kC, "cb").lo == sm32_writer::kCbOffset &&
                sm32_form_selector(kName, kR) == sm32_form_selector(kName, kC) && sm32_field(kName, kA, "dst: GPR").lo == sm32_writer::kDst);
  Sm70Src bare = src;
  bare.neg = bare.abs = false;
  bare.swizzle = Sm70Swizzle::None;
  if (src.kind == Sm70Src::Kind::Gpr && !w.vector_ok(src.reg, src_registers)) [[unlikely]] return;
  w.reg_or_cbuf(sm32_opcode(kName, kR), sm32_opcode(kName, kC), sm32_form_selector(kName, kR), bare);
}
constexpr char kF2F[] = "F2F";
constexpr char kF2I[] = "F2I";
constexpr char kI2F[] = "I2F";
constexpr char kI2I[] = "I2I";

// The F16 half of an F2F / F2I source (bit 44: the upper half): only an F16 source has halves.
void f16_half(Writer& w, BitRange bit, const Sm70Src& src, Sm50FloatType src_type) {
  if (src.swizzle == Sm70Swizzle::None) return;
  if (src_type != Sm50FloatType::F16) [[unlikely]] return w.fail(Sm70Status::BadModifier);
  w.flag(bit, src.swizzle == Sm70Swizzle::H1);
}

}  // namespace

Sm32Status Sm32Encoder::encode(const Sm32F2F& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(valid_rounding(op.rnd) && valid_float_type(op.dst_type) && valid_float_type(op.src_type), Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  conversion_source<kF2F>(w, op.src, float_registers(op.src_type));
  w.dst_vec(sm32_writer::kDst, op.dst, float_registers(op.dst_type));
  w.field(sm32_field("F2F", kA, "(dst_type"), static_cast<uint32_t>(op.dst_type));
  w.field(sm32_field("F2F", kA, "(src_type"), static_cast<uint32_t>(op.src_type));
  w.field(sm32_field("F2F", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  f16_half(w, sm32_field("F2F", kA, "src.src_swizzle == Yy"), op.src, op.src_type);
  w.flag(sm32_field("F2F", kA, "integer_rnd"), op.integer_rnd);
  w.flag(sm32_field("F2F", kA, "ftz"), op.ftz);
  w.flag(sm32_field("F2F", kA, "src.neg"), op.src.neg);
  w.flag(sm32_field_at("F2F", kA, "50", "false"), false);
  w.flag(sm32_field("F2F", kA, "src.abs"), op.src.abs);
  w.flag(sm32_field_at("F2F", kA, "53", "false"), false);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32F2I& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(valid_rounding(op.rnd) && valid_int_type(op.dst_type) && valid_float_type(op.src_type), Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  conversion_source<kF2I>(w, op.src, float_registers(op.src_type));
  w.dst_vec(sm32_writer::kDst, op.dst, int_registers(op.dst_type));
  w.field(sm32_field("F2I", kA, "(dst_type"), int_size_log2(op.dst_type));
  w.field(sm32_field("F2I", kA, "(src_type"), static_cast<uint32_t>(op.src_type));
  w.flag(sm32_field("F2I", kA, "dst_type.is_signed()"), int_signed(op.dst_type));
  w.field(sm32_field("F2I", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  f16_half(w, sm32_field("F2I", kA, "src.src_swizzle == Yy"), op.src, op.src_type);
  w.flag(sm32_field("F2I", kA, "ftz"), op.ftz);
  w.flag(sm32_field("F2I", kA, "src.neg"), op.src.neg);
  w.flag(sm32_field_at("F2I", kA, "50", "false"), false);
  w.flag(sm32_field("F2I", kA, "src.abs"), op.src.abs);
  w.flag(sm32_field_at("F2I", kA, "53", "false"), false);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32I2F& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(valid_rounding(op.rnd) && valid_int_type(op.src_type) && valid_float_type(op.dst_type), Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  // Bit 52 (abs on the float conversions) is written 0 here: an integer source has no abs; nor halves.
  if (op.src.abs || op.src.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  conversion_source<kI2F>(w, op.src, int_registers(op.src_type));
  w.dst_vec(sm32_writer::kDst, op.dst, float_registers(op.dst_type));
  w.field(sm32_field("I2F", kA, "(dst_type"), static_cast<uint32_t>(op.dst_type));
  w.field(sm32_field("I2F", kA, "(src_type"), int_size_log2(op.src_type));
  w.flag(sm32_field("I2F", kA, "src_type.is_signed()"), int_signed(op.src_type));
  w.field(sm32_field("I2F", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  w.field(sm32_field("I2F", kA, "0"), sm32_literal("I2F", kA, "45:44"));
  w.flag(sm32_field("I2F", kA, "src.neg"), op.src.neg);
  w.flag(sm32_field_at("I2F", kA, "50", "false"), false);
  w.flag(sm32_field_at("I2F", kA, "52", "false"), false);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32I2I& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(valid_int_type(op.src_type) && valid_int_type(op.dst_type), Sm70Status::OutOfRange)) return w.finish(out);
  // The negate, abs and saturation are the operation's; the source carries none.
  if (!Writer::no_modifiers(op.src)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  conversion_source<kI2I>(w, op.src, int_registers(op.src_type));
  w.dst_vec(sm32_writer::kDst, op.dst, int_registers(op.dst_type));
  w.field(sm32_field("I2I", kA, "(dst_type"), int_size_log2(op.dst_type));
  w.field(sm32_field("I2I", kA, "(src_type"), int_size_log2(op.src_type));
  w.flag(sm32_field("I2I", kA, "dst_type.is_signed()"), int_signed(op.dst_type));
  w.flag(sm32_field("I2I", kA, "src_type.is_signed()"), int_signed(op.src_type));
  w.field(sm32_field("I2I", kA, "0"), sm32_literal("I2I", kA, "45:44"));
  w.flag(sm32_field("I2I", kA, "neg"), op.neg);
  w.flag(sm32_field("I2I", kA, "false"), false);
  w.flag(sm32_field("I2I", kA, "abs"), op.abs);
  w.flag(sm32_field("I2I", kA, "saturate"), op.saturate);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Mov& op, InstructionBits* out) const {
  constexpr const char* kI = "src is immediate";
  static_assert(sm32_field("Mov", kR, "quad_lanes").lo == sm32_field("Mov", kC, "quad_lanes").lo &&
                sm32_field("Mov", kR, "src").lo == sm32_writer::kSrc1 && sm32_field("Mov", kC, "cb").lo == sm32_writer::kCbOffset &&
                sm32_field("Mov", kI, "limm").lo == sm32_writer::kLimm && sm32_field("Mov", kI, "limm").width == 32 &&
                sm32_form_selector("Mov", kR) == sm32_form_selector("Mov", kC));
  Writer w(generation_, op.guard);
  if (!w.require(op.quad_lanes <= 0xf, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(Writer::no_modifiers(op.src), Sm70Status::BadModifier)) return w.finish(out);
  if (op.src.kind == Sm70Src::Kind::Imm32) {
    // Every immediate takes the 32-bit form: the value at 54:23 overrides the low opcode bits, the lane mask moves to 17:14.
    w.opcode(sm32_opcode("Mov", kI), sm32_form_selector("Mov", kI));
    w.field(sm32_field("Mov", kI, "limm"), op.src.imm);
    w.field(sm32_field("Mov", kI, "quad_lanes"), op.quad_lanes);
  } else {
    w.reg_or_cbuf(sm32_opcode("Mov", kR), sm32_opcode("Mov", kC), sm32_form_selector("Mov", kR), op.src);
    w.field(sm32_field("Mov", kR, "quad_lanes"), op.quad_lanes);
  }
  w.dst(sm32_field("Mov", kA, "dst").lo, op.dst);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Prmt& op, InstructionBits* out) const {
  static_assert(sm32_value("Prmt", kA, "mode", "Index") == uint32_t(Sm50PrmtMode::Index) &&
                sm32_value("Prmt", kA, "mode", "Forward4Extract") == uint32_t(Sm50PrmtMode::Forward4Extract) &&
                sm32_value("Prmt", kA, "mode", "Backward4Extract") == uint32_t(Sm50PrmtMode::Backward4Extract) &&
                sm32_value("Prmt", kA, "mode", "Replicate8") == uint32_t(Sm50PrmtMode::Replicate8) &&
                sm32_value("Prmt", kA, "mode", "EdgeClampLeft") == uint32_t(Sm50PrmtMode::EdgeClampLeft) &&
                sm32_value("Prmt", kA, "mode", "EdgeClampRight") == uint32_t(Sm50PrmtMode::EdgeClampRight) &&
                sm32_value("Prmt", kA, "mode", "Replicate16") == uint32_t(Sm50PrmtMode::Replicate16));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.mode) <= 6, Sm70Status::OutOfRange);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1) || !Writer::no_modifiers(op.sel)) [[unlikely]] {
    w.fail(Sm70Status::BadModifier);
  }
  // sel takes the ALU slot; src1 is the register at 49:42 (a constant-buffer src1 would need the reg / reg / c[] order, with sel then at
  // 49:42: the ALU form handles that swap).
  w.alu(alu_form("Prmt", kA), op.sel, &op.src1);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, op.src0);
  w.field(sm32_field("Prmt", kA, "mode"), static_cast<uint32_t>(op.mode));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Sel& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.alu(alu_form("Sel", kA), op.src1, nullptr);
  w.dst(sm32_writer::kDst, op.dst);
  w.gpr(sm32_writer::kSrc0, op.src0);
  w.pred_src(sm32_field("Sel", kA, "cond: predicate"), sm32_field("Sel", kA, "cond: invert"), op.cond);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Shfl& op, InstructionBits* out) const {
  constexpr const char* kLaneR = "lane is GPR or RZ";
  constexpr const char* kLaneI = "lane is immediate";
  constexpr const char* kCR = "c is GPR or RZ";
  constexpr const char* kCI = "c is immediate";
  static_assert(sm32_value("Shfl", kA, "op", "Idx") == uint32_t(Sm50ShflOp::Idx) && sm32_value("Shfl", kA, "op", "Up") == uint32_t(Sm50ShflOp::Up) &&
                sm32_value("Shfl", kA, "op", "Down") == uint32_t(Sm50ShflOp::Down) &&
                sm32_value("Shfl", kA, "op", "Bfly") == uint32_t(Sm50ShflOp::Bfly));
  static_assert(sm32_literal("Shfl", kLaneR, "31") == 0 && sm32_literal("Shfl", kLaneI, "31") == 1 && sm32_literal("Shfl", kCR, "32") == 0 &&
                sm32_literal("Shfl", kCI, "32") == 1);
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 3, Sm70Status::OutOfRange);
  if (!Writer::no_modifiers(op.src) || !Writer::no_modifiers(op.lane) || !Writer::no_modifiers(op.c)) [[unlikely]] {
    w.fail(Sm70Status::BadModifier);
  }
  w.opcode(sm32_opcode("Shfl", kA), sm32_form_selector("Shfl", kA));
  w.dst(sm32_field("Shfl", kA, "dst").lo, op.dst);
  w.pred_dst(sm32_field("Shfl", kA, "in_bounds"), op.in_bounds);
  w.gpr(sm32_field("Shfl", kA, "src").lo, op.src);
  w.field(sm32_field("Shfl", kA, "op"), static_cast<uint32_t>(op.op));
  if (op.lane.kind == Sm70Src::Kind::Imm32) {
    w.field(sm32_field("Shfl", kLaneI, "imm32"), op.lane.imm);   // 0-31 (27:23); refused above
    w.at(31, 1, sm32_literal("Shfl", kLaneI, "31"));
  } else {
    w.gpr(sm32_field("Shfl", kLaneR, "lane").lo, op.lane);
    w.at(31, 1, sm32_literal("Shfl", kLaneR, "31"));
  }
  if (op.c.kind == Sm70Src::Kind::Imm32) {
    w.field(sm32_field("Shfl", kCI, "imm32"), op.c.imm);   // 13 bits (49:37)
    w.at(32, 1, sm32_literal("Shfl", kCI, "32"));
  } else {
    w.gpr(sm32_field("Shfl", kCR, "c").lo, op.c);
    w.at(32, 1, sm32_literal("Shfl", kCR, "32"));
  }
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32PSetP& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_set_op(op.op0) && valid_set_op(op.op1), Sm70Status::OutOfRange);
  w.opcode(sm32_opcode("PSetP", kA), sm32_form_selector("PSetP", kA));
  w.pred_dst(sm32_field("PSetP", kA, "dst0"), op.dst0);
  w.pred_dst(sm32_field("PSetP", kA, "dst1"), op.dst1);
  w.pred_src(sm32_field("PSetP", kA, "src0: predicate"), sm32_field("PSetP", kA, "src0: invert"), op.src0);
  w.pred_src(sm32_field("PSetP", kA, "src1: predicate"), sm32_field("PSetP", kA, "src1: invert"), op.src1);
  w.pred_src(sm32_field("PSetP", kA, "src2: predicate"), sm32_field("PSetP", kA, "src2: invert"), op.src2);
  w.field(sm32_field("PSetP", kA, "set_pred_set_op: ops[0]"), static_cast<uint32_t>(op.op0));
  w.field(sm32_field("PSetP", kA, "set_pred_set_op: ops[1]"), static_cast<uint32_t>(op.op1));
  return w.finish(out);
}

}  // namespace hardware::nv_isa
