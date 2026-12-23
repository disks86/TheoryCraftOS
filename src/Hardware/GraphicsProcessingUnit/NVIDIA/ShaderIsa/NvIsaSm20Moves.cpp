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

// The SM 2.x / 3.0 conversions and moves (NAK tables F2F, F2I, I2F, I2I, Mov, Prmt, Sel, Shfl and PSetP of
// docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md). Every unit, opcode, field and enumeration value comes from the generated rows.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Writer.hpp"

namespace hardware::nv_isa {

using sm20_writer::Writer;
using sm20_writer::is_limm_int;

namespace {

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

static_assert(sm20_value("F2F", kA, "rounding rnd_mode", "RN") == uint32_t(Sm70Rounding::Rn) &&
              sm20_value("F2F", kA, "rounding rnd_mode", "RM") == uint32_t(Sm70Rounding::Rm) &&
              sm20_value("F2F", kA, "rounding rnd_mode", "RP") == uint32_t(Sm70Rounding::Rp) &&
              sm20_value("F2F", kA, "rounding rnd_mode", "RZ") == uint32_t(Sm70Rounding::Rz));
// The conversions write their type sizes as log2 of the byte count at 21:20 (destination) and 24:23 (source), inside the source-0 slot
// that form B leaves free.
static_assert(sm20_field("F2F", kA, "(dst_type").lo == 20 && sm20_field("F2F", kA, "(src_type").lo == 23 && sm20_form("F2F", kA).form_b &&
              sm20_form("F2F", kA).float_imm && sm20_form("F2I", kA).float_imm && !sm20_form("I2F", kA).float_imm && !sm20_form("I2I", kA).float_imm);

// A conversion's source in the source-1 slot, without its modifiers (the operation writes them); 64-bit types take aligned pairs.
void conversion(Writer& w, const Sm20Form& f, const Sm70Dst& dst, uint32_t dst_registers, const Sm70Src& src, uint32_t src_registers) {
  if (src.kind == Sm70Src::Kind::Gpr && !w.vector_ok(src.reg, src_registers)) [[unlikely]] return;
  if (!dst.none && !w.vector_ok(dst.reg, dst_registers)) [[unlikely]] return;
  Sm70Src bare = Writer::bare(src);
  bare.swizzle = Sm70Swizzle::None;
  w.form_b(f, dst, bare);
}

// The F16 half of an F2F / F2I source (bit 56: the upper half): only an F16 register source has halves.
void f16_half(Writer& w, BitRange bit, const Sm70Src& src, Sm50FloatType src_type) {
  if (src.swizzle == Sm70Swizzle::None) return;
  if (src_type != Sm50FloatType::F16 || !Writer::is_reg(src)) [[unlikely]] return w.fail(Sm70Status::BadModifier);
  w.flag(bit, src.swizzle == Sm70Swizzle::H1);
}

}  // namespace

Sm20Status Sm20Encoder::encode(const Sm20F2F& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(valid_rounding(op.rnd) && valid_float_type(op.dst_type) && valid_float_type(op.src_type), Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  conversion(w, sm20_form("F2F", kA), op.dst, float_registers(op.dst_type), op.src, float_registers(op.src_type));
  w.flag(sm20_field("F2F", kA, "false"), false);
  w.flag(sm20_field("F2F", kA, "src.abs"), op.src.abs);
  w.flag(sm20_field("F2F", kA, "integer_rnd"), op.integer_rnd);
  w.flag(sm20_field("F2F", kA, "src.neg"), op.src.neg);
  w.field(sm20_field("F2F", kA, "(dst_type"), static_cast<uint32_t>(op.dst_type));
  w.field(sm20_field("F2F", kA, "(src_type"), static_cast<uint32_t>(op.src_type));
  w.field(sm20_field("F2F", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm20_field("F2F", kA, "ftz"), op.ftz);
  f16_half(w, sm20_field("F2F", kA, "src.src_swizzle == Yy"), op.src, op.src_type);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20F2I& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(valid_rounding(op.rnd) && valid_int_type(op.dst_type) && valid_float_type(op.src_type), Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  conversion(w, sm20_form("F2I", kA), op.dst, int_registers(op.dst_type), op.src, float_registers(op.src_type));
  w.flag(sm20_field("F2I", kA, "src.abs"), op.src.abs);
  w.flag(sm20_field("F2I", kA, "dst_type.is_signed()"), int_signed(op.dst_type));
  w.flag(sm20_field("F2I", kA, "src.neg"), op.src.neg);
  w.field(sm20_field("F2I", kA, "(dst_type"), int_size_log2(op.dst_type));
  w.field(sm20_field("F2I", kA, "(src_type"), static_cast<uint32_t>(op.src_type));
  w.field(sm20_field("F2I", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm20_field("F2I", kA, "ftz"), op.ftz);
  f16_half(w, sm20_field("F2I", kA, "src.src_swizzle == Yy"), op.src, op.src_type);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20I2F& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(valid_rounding(op.rnd) && valid_int_type(op.src_type) && valid_float_type(op.dst_type), Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  // Bits 6 and 8 (abs and negate on the other conversions) are written 0 here: I2F takes neither, nor halves.
  if (!Writer::no_modifiers(op.src)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  conversion(w, sm20_form("I2F", kA), op.dst, float_registers(op.dst_type), op.src, int_registers(op.src_type));
  w.flag(sm20_field_at("I2F", kA, "6", "false"), false);
  w.flag(sm20_field_at("I2F", kA, "8", "false"), false);
  w.flag(sm20_field("I2F", kA, "src_type.is_signed()"), int_signed(op.src_type));
  w.field(sm20_field("I2F", kA, "(dst_type"), static_cast<uint32_t>(op.dst_type));
  w.field(sm20_field("I2F", kA, "(src_type"), int_size_log2(op.src_type));
  w.field(sm20_field("I2F", kA, "rounding"), static_cast<uint32_t>(op.rnd));
  w.field(sm20_field("I2F", kA, "0"), sm20_literal("I2F", kA, "56:55"));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20I2I& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(valid_int_type(op.src_type) && valid_int_type(op.dst_type), Sm70Status::OutOfRange)) return w.finish(out);
  // The negate, abs and saturation are the operation's; the source carries none.
  if (!Writer::no_modifiers(op.src)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  conversion(w, sm20_form("I2I", kA), op.dst, int_registers(op.dst_type), op.src, int_registers(op.src_type));
  w.flag(sm20_field("I2I", kA, "saturate"), op.saturate);
  w.flag(sm20_field("I2I", kA, "abs"), op.abs);
  w.flag(sm20_field("I2I", kA, "dst_type.is_signed()"), int_signed(op.dst_type));
  w.flag(sm20_field("I2I", kA, "neg"), op.neg);
  w.flag(sm20_field("I2I", kA, "src_type.is_signed()"), int_signed(op.src_type));
  w.field(sm20_field("I2I", kA, "(dst_type"), int_size_log2(op.dst_type));
  w.field(sm20_field("I2I", kA, "(src_type"), int_size_log2(op.src_type));
  w.field(sm20_field("I2I", kA, "0"), sm20_literal("I2I", kA, "56:55"));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Mov& op, InstructionBits* out) const {
  constexpr const char* kLimm = "if let (imm32) = src.as_imm_not_i20()";
  static_assert(sm20_form("Mov", kLimm).imm32 && sm20_form("Mov", kLimm).form_b && sm20_form("Mov", "otherwise").form_b);
  Writer w(generation_, op.guard);
  if (!w.require(op.quad_lanes <= 0xf, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(Writer::no_modifiers(op.src), Sm70Status::BadModifier)) return w.finish(out);
  if (is_limm_int(op.src)) {
    w.form_imm32(sm20_form("Mov", kLimm), op.dst, nullptr, op.src.imm);
  } else {
    w.form_b(sm20_form("Mov", "otherwise"), op.dst, op.src);
  }
  w.field(sm20_field("Mov", kA, "quad_lanes"), op.quad_lanes);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Prmt& op, InstructionBits* out) const {
  static_assert(sm20_value("Prmt", kA, "mode", "Index") == uint32_t(Sm50PrmtMode::Index) &&
                sm20_value("Prmt", kA, "mode", "Forward4Extract") == uint32_t(Sm50PrmtMode::Forward4Extract) &&
                sm20_value("Prmt", kA, "mode", "Backward4Extract") == uint32_t(Sm50PrmtMode::Backward4Extract) &&
                sm20_value("Prmt", kA, "mode", "Replicate8") == uint32_t(Sm50PrmtMode::Replicate8) &&
                sm20_value("Prmt", kA, "mode", "EdgeClampLeft") == uint32_t(Sm50PrmtMode::EdgeClampLeft) &&
                sm20_value("Prmt", kA, "mode", "EdgeClampRight") == uint32_t(Sm50PrmtMode::EdgeClampRight) &&
                sm20_value("Prmt", kA, "mode", "Replicate16") == uint32_t(Sm50PrmtMode::Replicate16));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.mode) <= 6, Sm70Status::OutOfRange);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1) || !Writer::no_modifiers(op.sel)) [[unlikely]] {
    w.fail(Sm70Status::BadModifier);
  }
  // sel takes the variable slot, src1 the source-2 register (a constant-buffer src1 takes kind 2, which moves sel to 54:49).
  w.form_a(sm20_form("Prmt", kA), &op.dst, op.src0, op.sel, &op.src1);
  w.field(sm20_field("Prmt", kA, "mode"), static_cast<uint32_t>(op.mode));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Sel& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.form_a(sm20_form("Sel", kA), &op.dst, op.src0, op.src1, nullptr);
  w.pred_src(sm20_field("Sel", kA, "cond: predicate"), sm20_field("Sel", kA, "cond: invert"), op.cond);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Shfl& op, InstructionBits* out) const {
  constexpr const char* kLaneI = "if let (u) = lane.as_u32()";
  constexpr const char* kCI = "if let (u) = c.as_u32()";
  constexpr const char* kO = "otherwise";
  static_assert(sm20_value("Shfl", kA, "op", "Idx") == uint32_t(Sm50ShflOp::Idx) && sm20_value("Shfl", kA, "op", "Up") == uint32_t(Sm50ShflOp::Up) &&
                sm20_value("Shfl", kA, "op", "Down") == uint32_t(Sm50ShflOp::Down) && sm20_value("Shfl", kA, "op", "Bfly") == uint32_t(Sm50ShflOp::Bfly));
  static_assert(sm20_literal("Shfl", kLaneI, "5") == 1 && sm20_literal("Shfl", kCI, "6") == 1 && sm20_field("Shfl", kLaneI, "u").width == 6 &&
                sm20_field("Shfl", kCI, "u").width == 13);
  constexpr uint32_t kLanes = 32;
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 3, Sm70Status::OutOfRange);
  if (!Writer::no_modifiers(op.src) || !Writer::no_modifiers(op.lane) || !Writer::no_modifiers(op.c)) [[unlikely]] {
    w.fail(Sm70Status::BadModifier);
  }
  w.opcode(sm20_unit("Shfl", kA), sm20_opcode("Shfl", kA));
  w.dst(sm20_field("Shfl", kA, "dst").lo, op.dst);
  w.gpr(sm20_field("Shfl", kA, "src").lo, op.src);
  w.field(sm20_field("Shfl", kA, "op"), static_cast<uint32_t>(op.op));
  if (op.lane.kind == Sm70Src::Kind::Imm32) {
    w.require(op.lane.imm < kLanes, Sm70Status::OutOfRange);
    w.field(sm20_field("Shfl", kLaneI, "u"), op.lane.imm);
    w.flag(sm20_field_at("Shfl", kLaneI, "5", "true"), true);
  } else {
    w.gpr(sm20_field("Shfl", kO, "lane").lo, op.lane);
    w.flag(sm20_field_at("Shfl", kO, "5", "false"), false);
  }
  if (op.c.kind == Sm70Src::Kind::Imm32) {
    w.field(sm20_field("Shfl", kCI, "u"), op.c.imm);   // 13 bits (54:42): refused above
    w.flag(sm20_field_at("Shfl", kCI, "6", "true"), true);
  } else {
    w.gpr(sm20_field("Shfl", kO, "c").lo, op.c);
    w.flag(sm20_field_at("Shfl", kO, "6", "false"), false);
  }
  // The in-bounds predicate is split: its low two bits at 9:8, bit 2 at 58 (the lowest opcode bit, written after the opcode).
  w.pred_dst2(sm20_field("Shfl", kA, "in_bounds"), sm20_field2("Shfl", kA, "in_bounds"), op.in_bounds);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20PSetP& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_set_op(op.op0) && valid_set_op(op.op1), Sm70Status::OutOfRange);
  w.opcode(sm20_unit("PSetP", kA), sm20_opcode("PSetP", kA));
  w.pred_dst(sm20_field("PSetP", kA, "dst0"), op.dst0);
  w.pred_dst(sm20_field("PSetP", kA, "dst1"), op.dst1);
  w.pred_src(sm20_field("PSetP", kA, "src0: predicate"), sm20_field("PSetP", kA, "src0: invert"), op.src0);
  w.pred_src(sm20_field("PSetP", kA, "src1: predicate"), sm20_field("PSetP", kA, "src1: invert"), op.src1);
  w.pred_src(sm20_field("PSetP", kA, "src2: predicate"), sm20_field("PSetP", kA, "src2: invert"), op.src2);
  w.field(sm20_field("PSetP", kA, "set_pred_set_op: ops[0]"), static_cast<uint32_t>(op.op0));
  w.field(sm20_field("PSetP", kA, "set_pred_set_op: ops[1]"), static_cast<uint32_t>(op.op1));
  return w.finish(out);
}

}  // namespace hardware::nv_isa
