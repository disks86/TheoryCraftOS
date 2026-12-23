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

// The SM 7.0+ encoder: the operand forms of docs/Hardware/Nvidia/ShaderIsa.md 6.5 and the ALU, conversion and control instructions of the NAK
// tables (ShaderIsa.Sm70Volta.md). The memory and attribute instructions are in NvIsaSm70Memory.cpp; both share NvIsaSm70Writer.hpp.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Writer.hpp"

namespace hardware::nv_isa {

using namespace sm70_writer;

const char* sm70_status_name(Sm70Status status) {
  switch (status) {
    case Sm70Status::Ok: return "ok";
    case Sm70Status::WrongGeneration: return "wrong generation";
    case Sm70Status::BadRegister: return "bad register";
    case Sm70Status::BadOperand: return "bad operand";
    case Sm70Status::BadModifier: return "bad modifier";
    case Sm70Status::OutOfRange: return "out of range";
  }
  return "?";
}

namespace {

// The 9-bit operation of an ALU row: the table's opcode with the form bits 11:9 clear (the form is chosen from the operands).
consteval uint32_t alu_op(uint32_t opcode) {
  if (opcode > 0x1ff) sm70_detail::lookup_failed();
  return opcode;
}

constexpr uint32_t rounding(Sm70Rounding r) { return static_cast<uint32_t>(r); }

inline bool present(const Sm70Src& s) { return present_src(s); }

// FP sizes: 16, 32, 64 bits; the field value is log2(bits / 8).
bool float_size_code(uint8_t bits, uint32_t* out) {
  if (bits != 16 && bits != 32 && bits != 64) [[unlikely]] return false;
  *out = bits == 16 ? 1 : bits == 32 ? 2 : 3;
  return true;
}
bool int_size_code(uint8_t bits, uint32_t* out) {
  if (bits != 8 && bits != 16 && bits != 32 && bits != 64) [[unlikely]] return false;
  *out = bits == 8 ? 0 : bits == 16 ? 1 : bits == 32 ? 2 : 3;
  return true;
}

}  // namespace

// --- arithmetic ----------------------------------------------------------------------------------------------------------------------------------

Sm70Status Sm70Encoder::encode(const Sm70FAdd& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("FAdd", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("FAdd", "if is_uniform()"));
  static_assert(sm70_opcode("FAdd", "else if src_is_zero_or_gpr(src1)") == kOp);
  constexpr BitRange kSat = sm70_field("FAdd", "always", "saturate");
  constexpr BitRange kRnd = sm70_field("FAdd", "always", "rounding");
  constexpr BitRange kFtz = sm70_field("FAdd", "always", "ftz");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Fp32) || !w.require(present(op.src0) && present(op.src1))) return w.status();
  if (op.uniform) {
    w.alu(kUOp, true, &op.dst, op.src0, Sm70Src::zero(), op.src1);
  } else if (op.src1.is_register()) {
    w.alu(kOp, false, &op.dst, op.src0, op.src1, Sm70Src::unused());
  } else {
    w.alu(kOp, false, &op.dst, op.src0, Sm70Src::zero(), op.src1);
  }
  w.flag(kSat, op.saturate);
  w.field(kRnd, rounding(op.rnd));
  w.flag(kFtz, op.ftz);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70FFma& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("FFma", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("FFma", "if is_uniform()"));
  constexpr BitRange kDnz = sm70_field("FFma", "always", "dnz");
  constexpr BitRange kSat = sm70_field("FFma", "always", "saturate");
  constexpr BitRange kRnd = sm70_field("FFma", "always", "rounding");
  constexpr BitRange kFtz = sm70_field("FFma", "always", "ftz");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Fp32) || !w.require(present(op.src0) && present(op.src1) && present(op.src2))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.src0, op.src1, op.src2);
  w.flag(kDnz, op.dnz);
  w.flag(kSat, op.saturate);
  w.field(kRnd, rounding(op.rnd));
  w.flag(kFtz, op.ftz);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70FMul& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("FMul", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("FMul", "if is_uniform()"));
  constexpr BitRange kDnz = sm70_field("FMul", "always", "dnz");
  constexpr BitRange kSat = sm70_field("FMul", "always", "saturate");
  constexpr BitRange kRnd = sm70_field("FMul", "always", "rounding");
  constexpr BitRange kFtz = sm70_field("FMul", "always", "ftz");
  constexpr BitRange kFixed = sm70_field("FMul", "always", "0x4");   // 86:84 = 4 (codegen: the PDIV field, no post-divide)
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Fp32) || !w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.src0, op.src1, Sm70Src::zero());
  w.flag(kDnz, op.dnz);
  w.flag(kSat, op.saturate);
  w.field(kRnd, rounding(op.rnd));
  w.flag(kFtz, op.ftz);
  w.field(kFixed, 4);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70FMnMx& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("FMnMx", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("FMnMx", "if is_uniform()"));
  constexpr BitRange kMin = sm70_field("FMnMx", "otherwise", "min: predicate");
  constexpr BitRange kMinNot = sm70_field("FMnMx", "otherwise", "min: invert");
  static_assert(sm70_field("FMnMx", "if is_uniform()", "min: uniform predicate").lo == kMin.lo);
  static_assert(sm70_field("FMnMx", "if is_uniform()", "min: invert").lo == kMinNot.lo);
  constexpr BitRange kFalse = sm70_field("FMnMx", "always", "false");
  constexpr BitRange kFtz = sm70_field("FMnMx", "always", "ftz");
  constexpr BitRange kNan = sm70_field("FMnMx", "always", "nan");
  constexpr BitRange kXorSign = sm70_field("FMnMx", "always", "xorsign");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Fp32) || !w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.src0, op.src1, Sm70Src::unused());
  w.pred_src(kMin, kMinNot, op.min);
  w.flag(kFalse, false);
  w.flag(kFtz, op.ftz);
  w.flag(kNan, op.nan);
  w.flag(kXorSign, op.xorsign);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70FSet& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("FSet", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("FSet", "if is_uniform()"));
  constexpr BitRange kAccum = sm70_field("FSet", "otherwise", "True: predicate");
  constexpr BitRange kAccumNot = sm70_field("FSet", "otherwise", "True: invert");
  static_assert(sm70_field("FSet", "if is_uniform()", "True: uniform predicate").lo == kAccum.lo);
  constexpr BitRange kCmp = sm70_field("FSet", "always", "set_float_cmp_op");
  constexpr BitRange kFtz = sm70_field("FSet", "always", "ftz");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Fp32) || !w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.src0, op.src1, Sm70Src::unused());
  w.pred_src(kAccum, kAccumNot, Sm70Pred::always());
  w.field(kCmp, static_cast<uint32_t>(op.cmp));
  w.flag(kFtz, op.ftz);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70FSetP& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("FSetP", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("FSetP", "if is_uniform()"));
  constexpr BitRange kDst = sm70_field("FSetP", "otherwise", "dst: predicate dst");
  constexpr BitRange kUnused = sm70_field("FSetP", "otherwise", "unused: predicate dst");
  constexpr BitRange kAccum = sm70_field("FSetP", "otherwise", "accum: predicate");
  constexpr BitRange kAccumNot = sm70_field("FSetP", "otherwise", "accum: invert");
  static_assert(sm70_field("FSetP", "if is_uniform()", "dst: uniform predicate dst").lo == kDst.lo);
  static_assert(sm70_field("FSetP", "if is_uniform()", "unused: uniform predicate dst").lo == kUnused.lo);
  static_assert(sm70_field("FSetP", "if is_uniform()", "accum: uniform predicate").lo == kAccum.lo);
  constexpr BitRange kSetOp = sm70_field("FSetP", "always", "set_pred_set_op");
  constexpr BitRange kCmp = sm70_field("FSetP", "always", "set_float_cmp_op");
  constexpr BitRange kFtz = sm70_field("FSetP", "always", "ftz");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Fp32) || !w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, nullptr, op.src0, op.src1, Sm70Src::unused());
  w.pred_dst(kDst, op.dst);
  w.pred_dst(kUnused, kSm70True);
  w.pred_src(kAccum, kAccumNot, op.accum);
  w.field(kSetOp, static_cast<uint32_t>(op.set_op));
  w.field(kCmp, static_cast<uint32_t>(op.cmp));
  w.flag(kFtz, op.ftz);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70MuFu& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("MuFu", "always"));
  constexpr BitRange kTypeSm90 = sm70_field("MuFu", "if e.sm >= 90", "op_type");
  constexpr BitRange kF16 = sm70_field("MuFu", "otherwise", "op_type == F16");
  constexpr BitRange kFunction = sm70_field("MuFu", "always", "op");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src))) return w.status();
  if (op.op == Sm70MuFuOp::Tanh && generation_.sm < 75) [[unlikely]] return Sm70Status::WrongGeneration;   // "Tanh if e.sm >= 75"
  w.alu(kOp, false, &op.dst, Sm70Src::unused(), op.src, Sm70Src::unused(), op.f16 ? SrcType::F16 : SrcType::Other);
  w.flag(generation_.sm >= 90 ? kTypeSm90 : kF16, op.f16);
  w.field(kFunction, static_cast<uint32_t>(op.op));
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70DAdd& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("DAdd", "always"));
  constexpr BitRange kRnd = sm70_field("DAdd", "always", "rounding");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(kOp, false, &op.dst, op.src0, Sm70Src::unused(), op.src1);
  w.field(kRnd, rounding(op.rnd));
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70DFma& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("DFma", "always"));
  constexpr BitRange kRnd = sm70_field("DFma", "always", "rounding");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1) && present(op.src2))) return w.status();
  w.alu(kOp, false, &op.dst, op.src0, op.src1, op.src2);
  w.field(kRnd, rounding(op.rnd));
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70DMul& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("DMul", "always"));
  constexpr BitRange kRnd = sm70_field("DMul", "always", "rounding");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(kOp, false, &op.dst, op.src0, op.src1, Sm70Src::unused());
  w.field(kRnd, rounding(op.rnd));
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70DSetP& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("DSetP", "if src_is_zero_or_gpr(src1)"));
  static_assert(sm70_opcode("DSetP", "otherwise") == kOp);
  constexpr BitRange kSetOp = sm70_field("DSetP", "always", "set_pred_set_op");
  constexpr BitRange kCmp = sm70_field("DSetP", "always", "set_float_cmp_op");
  constexpr BitRange kDst = sm70_field("DSetP", "always", "dst: predicate dst");
  constexpr BitRange kUnused = sm70_field("DSetP", "always", "unused: predicate dst");
  constexpr BitRange kAccum = sm70_field("DSetP", "always", "accum: predicate");
  constexpr BitRange kAccumNot = sm70_field("DSetP", "always", "accum: invert");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1))) return w.status();
  if (op.src1.is_register()) {
    w.alu(kOp, false, nullptr, op.src0, op.src1, Sm70Src::unused());
  } else {
    w.alu(kOp, false, nullptr, op.src0, Sm70Src::unused(), op.src1);
  }
  w.field(kSetOp, static_cast<uint32_t>(op.set_op));
  w.field(kCmp, static_cast<uint32_t>(op.cmp));
  w.pred_dst(kDst, op.dst);
  w.pred_dst(kUnused, kSm70True);
  w.pred_src(kAccum, kAccumNot, op.accum);
  return w.finish(out);
}

// The FP16x2 two-source operations put a source 1 that is not a register into the source 2 slot (the HAdd2/HSet2/HSetP2 rows).
namespace {
void fp16_two_source(Writer& w, uint32_t opcode, const Sm70Dst* dst, const Sm70Src& src0, const Sm70Src& src1) {
  if (src1.is_register()) {
    w.alu(opcode, false, dst, src0, src1, Sm70Src::unused(), SrcType::F16x2);
  } else {
    w.alu(opcode, false, dst, src0, Sm70Src::unused(), src1, SrcType::F16x2);
  }
}
}  // namespace

Sm70Status Sm70Encoder::encode(const Sm70HAdd2& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("HAdd2", "if src_is_zero_or_gpr(src1)"));
  static_assert(sm70_opcode("HAdd2", "otherwise") == kOp);
  constexpr BitRange kSat = sm70_field("HAdd2", "always", "saturate");
  constexpr BitRange kF32 = sm70_field("HAdd2", "always", "f32");
  constexpr BitRange kFtz = sm70_field("HAdd2", "always", "ftz");
  constexpr BitRange kFalse = sm70_field("HAdd2", "always", "false");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1))) return w.status();
  fp16_two_source(w, kOp, &op.dst, op.src0, op.src1);
  w.flag(kSat, op.saturate);
  w.flag(kF32, op.f32);
  w.flag(kFtz, op.ftz);
  w.flag(kFalse, false);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70HFma2& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("HFma2", "always"));
  constexpr BitRange kDnz = sm70_field("HFma2", "always", "dnz");
  constexpr BitRange kSat = sm70_field("HFma2", "always", "saturate");
  constexpr BitRange kF32 = sm70_field("HFma2", "always", "f32");
  constexpr BitRange kFalse79 = sm70_field_at("HFma2", "always", "79", "false");
  constexpr BitRange kFtz = sm70_field("HFma2", "always", "ftz");
  constexpr BitRange kFalse85 = sm70_field_at("HFma2", "always", "85", "false");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1) && present(op.src2))) return w.status();
  w.alu(kOp, false, &op.dst, op.src0, op.src1, op.src2, SrcType::F16x2);
  w.flag(kDnz, op.dnz);
  w.flag(kSat, op.saturate);
  w.flag(kF32, op.f32);
  w.flag(kFalse79, false);
  w.flag(kFtz, op.ftz);
  w.flag(kFalse85, false);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70HMul2& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("HMul2", "always"));
  constexpr BitRange kDnz = sm70_field("HMul2", "always", "dnz");
  constexpr BitRange kSat = sm70_field("HMul2", "always", "saturate");
  constexpr BitRange kFalse78 = sm70_field_at("HMul2", "always", "78", "false");
  constexpr BitRange kFalse79 = sm70_field_at("HMul2", "always", "79", "false");
  constexpr BitRange kFtz = sm70_field("HMul2", "always", "ftz");
  constexpr BitRange kFalse85 = sm70_field_at("HMul2", "always", "85", "false");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(kOp, false, &op.dst, op.src0, op.src1, Sm70Src::unused(), SrcType::F16x2);
  w.flag(kDnz, op.dnz);
  w.flag(kSat, op.saturate);
  w.flag(kFalse78, false);
  w.flag(kFalse79, false);
  w.flag(kFtz, op.ftz);
  w.flag(kFalse85, false);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70HSet2& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("HSet2", "if src_is_zero_or_gpr(src1)"));
  static_assert(sm70_opcode("HSet2", "otherwise") == kOp);
  constexpr BitRange kFalse = sm70_field("HSet2", "always", "false");
  constexpr BitRange kSetOp = sm70_field("HSet2", "always", "set_pred_set_op");
  constexpr BitRange kTrue = sm70_field("HSet2", "always", "true");
  constexpr BitRange kCmp = sm70_field("HSet2", "always", "set_float_cmp_op");
  constexpr BitRange kFtz = sm70_field("HSet2", "always", "ftz");
  constexpr BitRange kAccum = sm70_field("HSet2", "always", "accum: predicate");
  constexpr BitRange kAccumNot = sm70_field("HSet2", "always", "accum: invert");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1))) return w.status();
  fp16_two_source(w, kOp, &op.dst, op.src0, op.src1);
  w.flag(kFalse, false);
  w.field(kSetOp, static_cast<uint32_t>(op.set_op));
  w.flag(kTrue, true);
  w.field(kCmp, static_cast<uint32_t>(op.cmp));
  w.flag(kFtz, op.ftz);
  w.pred_src(kAccum, kAccumNot, op.accum);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70HSetP2& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("HSetP2", "if src_is_zero_or_gpr(src1)"));
  static_assert(sm70_opcode("HSetP2", "otherwise") == kOp);
  constexpr BitRange kFalse = sm70_field("HSetP2", "always", "false");
  constexpr BitRange kSetOp = sm70_field("HSetP2", "always", "set_pred_set_op");
  constexpr BitRange kHorizontal = sm70_field("HSetP2", "always", "horizontal");
  constexpr BitRange kCmp = sm70_field("HSetP2", "always", "set_float_cmp_op");
  constexpr BitRange kFtz = sm70_field("HSetP2", "always", "ftz");
  constexpr BitRange kDst0 = sm70_field("HSetP2", "always", "dst0: predicate dst");
  constexpr BitRange kDst1 = sm70_field("HSetP2", "always", "dst1: predicate dst");
  constexpr BitRange kAccum = sm70_field("HSetP2", "always", "accum: predicate");
  constexpr BitRange kAccumNot = sm70_field("HSetP2", "always", "accum: invert");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1))) return w.status();
  fp16_two_source(w, kOp, nullptr, op.src0, op.src1);
  w.flag(kFalse, false);
  w.field(kSetOp, static_cast<uint32_t>(op.set_op));
  w.flag(kHorizontal, op.horizontal);
  w.field(kCmp, static_cast<uint32_t>(op.cmp));
  w.flag(kFtz, op.ftz);
  w.pred_dst(kDst0, op.dst0);
  w.pred_dst(kDst1, op.dst1);
  w.pred_src(kAccum, kAccumNot, op.accum);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70HMnMx2& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("HMnMx2", "always"));
  constexpr BitRange kFalse78 = sm70_field_at("HMnMx2", "always", "78", "false");
  constexpr BitRange kFtz = sm70_field("HMnMx2", "always", "ftz");
  constexpr BitRange kNan = sm70_field("HMnMx2", "always", "nan");
  constexpr BitRange kXorSign = sm70_field("HMnMx2", "always", "xorsign");
  constexpr BitRange kFalse85 = sm70_field_at("HMnMx2", "always", "85", "false");
  constexpr BitRange kMin = sm70_field("HMnMx2", "always", "min: predicate");
  constexpr BitRange kMinNot = sm70_field("HMnMx2", "always", "min: invert");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(kOp, false, &op.dst, op.src0, op.src1, Sm70Src::unused(), SrcType::F16x2);
  w.flag(kFalse78, false);
  w.flag(kFtz, op.ftz);
  w.flag(kNan, op.nan);
  w.flag(kXorSign, op.xorsign);
  w.flag(kFalse85, false);
  w.pred_src(kMin, kMinNot, op.min);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70BMsk& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("BMsk", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("BMsk", "if is_uniform()"));
  constexpr BitRange kWrap = sm70_field("BMsk", "always", "wrap");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.pos) && present(op.width))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.pos, op.width, Sm70Src::unused());
  w.flag(kWrap, op.wrap);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70BRev& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("BRev", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("BRev", "if is_uniform()"));
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.src))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, Sm70Src::unused(), op.src, Sm70Src::unused());
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Flo& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("Flo", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("Flo", "if is_uniform()"));
  constexpr BitRange kUnused = sm70_field("Flo", "always", "unused: predicate dst");
  constexpr BitRange kShift = sm70_field("Flo", "always", "return_shift_amount");
  constexpr BitRange kSigned = sm70_field("Flo", "always", "signed");
  // "63 not_mod": the bitwise not of the source is source 1's negate bit, which the operand form writes (6.5); a bitwise not of an
  // immediate is refused there (the caller folds it into the value).
  static_assert(sm70_field("Flo", "always", "not_mod").lo == 63);
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.src))) return w.status();
  if (op.src.abs) [[unlikely]] return Sm70Status::BadModifier;
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, Sm70Src::unused(), op.src, Sm70Src::unused());
  w.pred_dst(kUnused, kSm70True);
  w.flag(kShift, op.return_shift_amount);
  w.flag(kSigned, op.is_signed);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70PopC& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("PopC", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("PopC", "if is_uniform()"));
  static_assert(sm70_field("PopC", "always", "not_mod").lo == 63);   // source 1's negate bit, as for FLO
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.src))) return w.status();
  if (op.src.abs) [[unlikely]] return Sm70Status::BadModifier;
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, Sm70Src::unused(), op.src, Sm70Src::unused());
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70IAbs& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("IAbs", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("IAbs", "if is_uniform()"));
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Sm120Integer) || !w.require(present(op.src))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, Sm70Src::unused(), op.src, Sm70Src::unused());
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70IAdd3& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("IAdd3", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("IAdd3", "if is_uniform()"));
  static_assert(sm70_opcode("IAdd3X", "otherwise") == kOp && sm70_opcode("IAdd3X", "if is_uniform()") == kUOp);
  constexpr BitRange kCarry0 = sm70_field_at("IAdd3", "always", "89:87", "false: predicate");
  constexpr BitRange kCarry0Not = sm70_field_at("IAdd3", "always", "90", "false: invert");
  constexpr BitRange kCarry1 = sm70_field_at("IAdd3", "always", "79:77", "false: predicate");
  constexpr BitRange kCarry1Not = sm70_field_at("IAdd3", "always", "80", "false: invert");
  static_assert(sm70_field("IAdd3X", "otherwise", "carry[0]: predicate").lo == kCarry0.lo);
  static_assert(sm70_field("IAdd3X", "otherwise", "carry[1]: predicate").lo == kCarry1.lo);
  static_assert(sm70_field("IAdd3X", "if is_uniform()", "carry[0]: uniform predicate").lo == kCarry0.lo);
  static_assert(sm70_field("IAdd3X", "if is_uniform()", "carry[1]: uniform predicate").lo == kCarry1.lo);
  constexpr BitRange kOverflow0 = sm70_field("IAdd3", "always", "overflow[0]");
  constexpr BitRange kOverflow1 = sm70_field("IAdd3", "always", "overflow[1]");
  static_assert(sm70_field("IAdd3X", "always", "overflow[0]").lo == kOverflow0.lo);
  constexpr BitRange kX = sm70_field("IAdd3X", "always", "true");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.src0) && present(op.src1) && present(op.src2))) return w.status();
  if (op.src0.abs || op.src1.abs || op.src2.abs) [[unlikely]] return Sm70Status::BadModifier;
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.src0, op.src1, op.src2);
  // IADD3 adds the constant false twice; IADD3.X adds its two carry inputs.
  w.pred_src(kCarry0, kCarry0Not, op.extended ? op.carry0 : Sm70Pred::never());
  w.pred_src(kCarry1, kCarry1Not, op.extended ? op.carry1 : Sm70Pred::never());
  w.pred_dst(kOverflow0, op.overflow0);
  w.pred_dst(kOverflow1, op.overflow1);
  if (op.extended) w.flag(kX, true);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70IDp4& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("IDp4", "always"));
  constexpr BitRange kSigned0 = sm70_field("IDp4", "always", "src_types[0]");
  constexpr BitRange kSigned1 = sm70_field("IDp4", "always", "src_types[1]");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src0) && present(op.src1) && present(op.src2))) return w.status();
  w.alu(kOp, false, &op.dst, op.src0, op.src1, op.src2);
  w.flag(kSigned0, op.src0_signed);
  w.flag(kSigned1, op.src1_signed);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70IMad& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("IMad", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("IMad", "if is_uniform()"));
  constexpr uint32_t kWideOp = alu_op(sm70_opcode("IMad64", "otherwise"));
  constexpr uint32_t kWideUOp = alu_op(sm70_opcode("IMad64", "if is_uniform()"));
  constexpr BitRange kUnused = sm70_field("IMad", "always", "unused: predicate dst");
  constexpr BitRange kSigned = sm70_field("IMad", "always", "signed");
  static_assert(sm70_field("IMad64", "always", "signed").lo == kSigned.lo && sm70_field("IMad64", "always", "unused").lo == kUnused.lo);
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.src0) && present(op.src1) && present(op.src2))) return w.status();
  const uint32_t opcode = op.wide ? (op.uniform ? kWideUOp : kWideOp) : (op.uniform ? kUOp : kOp);
  w.alu(opcode, op.uniform, &op.dst, op.src0, op.src1, op.src2);
  w.pred_dst(kUnused, kSm70True);
  w.flag(kSigned, op.is_signed);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70IMnMx& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("IMnMx", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("IMnMx", "if is_uniform()"));
  constexpr BitRange kMin = sm70_field("IMnMx", "otherwise", "min: predicate");
  constexpr BitRange kMinNot = sm70_field("IMnMx", "otherwise", "min: invert");
  static_assert(sm70_field("IMnMx", "if is_uniform()", "min: uniform predicate").lo == kMin.lo);
  // The extra fields of the uniform form, which SM 12.x also has in the vector form.
  constexpr BitRange kFalse74 = sm70_field_at("IMnMx", "if is_uniform()", "74", "false");
  constexpr BitRange kFalsePred = sm70_field("IMnMx", "if is_uniform()", "false: uniform predicate");
  constexpr BitRange kFalseNot = sm70_field("IMnMx", "if is_uniform()", "false: invert");
  constexpr BitRange kUnused0 = sm70_field_at("IMnMx", "if is_uniform()", "83:81", "unused");
  constexpr BitRange kUnused1 = sm70_field_at("IMnMx", "if is_uniform()", "86:84", "unused");
  static_assert(sm70_field_at("IMnMx", "otherwise; if e.sm >= 120", "74", "false").lo == kFalse74.lo);
  static_assert(sm70_field("IMnMx", "otherwise; if e.sm >= 120", "false: predicate").lo == kFalsePred.lo);
  static_assert(sm70_field_at("IMnMx", "otherwise; if e.sm >= 120", "86:84", "unused").lo == kUnused1.lo);
  constexpr BitRange kSigned = sm70_field("IMnMx", "always", "cmp_type");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Sm120Integer) || !w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.src0, op.src1, Sm70Src::unused());
  w.pred_src(kMin, kMinNot, op.min);
  if (op.uniform || generation_.sm >= 120) {
    w.flag(kFalse74, false);
    w.pred_src(kFalsePred, kFalseNot, Sm70Pred::never());
    w.pred_dst(kUnused0, kSm70True);
    w.pred_dst(kUnused1, kSm70True);
  }
  w.flag(kSigned, op.is_signed);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70ISetP& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("ISetP", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("ISetP", "if is_uniform()"));
  constexpr BitRange kLow = sm70_field("ISetP", "otherwise", "low_cmp: predicate");
  constexpr BitRange kLowNot = sm70_field("ISetP", "otherwise", "low_cmp: invert");
  constexpr BitRange kAccum = sm70_field("ISetP", "otherwise", "accum: predicate");
  constexpr BitRange kAccumNot = sm70_field("ISetP", "otherwise", "accum: invert");
  static_assert(sm70_field("ISetP", "if is_uniform()", "low_cmp: uniform predicate").lo == kLow.lo);
  static_assert(sm70_field("ISetP", "if is_uniform()", "accum: uniform predicate").lo == kAccum.lo);
  constexpr BitRange kEx = sm70_field("ISetP", "always", "ex");
  constexpr BitRange kSigned = sm70_field("ISetP", "always", "cmp_type");
  constexpr BitRange kSetOp = sm70_field("ISetP", "always", "set_pred_set_op");
  constexpr BitRange kCmp = sm70_field("ISetP", "always", "set_int_cmp_op");
  constexpr BitRange kDst = sm70_field("ISetP", "always", "dst: predicate dst");
  constexpr BitRange kUnused = sm70_field("ISetP", "always", "unused: predicate dst");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, nullptr, op.src0, op.src1, Sm70Src::unused());
  w.pred_src(kLow, kLowNot, op.low_cmp);
  w.pred_src(kAccum, kAccumNot, op.accum);
  w.flag(kEx, op.ex);
  w.flag(kSigned, op.is_signed);
  w.field(kSetOp, static_cast<uint32_t>(op.set_op));
  w.field(kCmp, static_cast<uint32_t>(op.cmp));
  w.pred_dst(kDst, op.dst);
  w.pred_dst(kUnused, kSm70True);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Lea& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("Lea", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("Lea", "if is_uniform()"));
  static_assert(sm70_opcode("LeaX", "otherwise") == kOp && sm70_opcode("LeaX", "if is_uniform()") == kUOp);
  constexpr BitRange kIntermediate = sm70_field("Lea", "always", "intermediate_mod");
  static_assert(sm70_field("LeaX", "always", "intermediate_mod").lo == kIntermediate.lo);
  constexpr BitRange kShift = sm70_field("Lea", "always", "shift");
  constexpr BitRange kDstHigh = sm70_field("Lea", "always", "dst_high");
  constexpr BitRange kOverflow = sm70_field("Lea", "always", "overflow");
  constexpr BitRange kX = sm70_field("Lea", "always", "false");
  static_assert(sm70_field("LeaX", "always", "true").lo == kX.lo);
  constexpr BitRange kCarry = sm70_field("LeaX", "otherwise", "carry: predicate");
  constexpr BitRange kCarryNot = sm70_field("LeaX", "otherwise", "carry: invert");
  static_assert(sm70_field("LeaX", "if is_uniform()", "carry: uniform predicate").lo == kCarry.lo);
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.a) && present(op.b))) return w.status();
  // The table's "where c = if dst_high {" is cut short in the document; LEA.HI reads the high word of `a` as its third operand and plain LEA the
  // constant zero (NAK, status file). The source modifiers of `a` are not encodable, and only one of b and the intermediate may be modified.
  if (op.a.neg || op.a.abs || op.b.abs || (op.intermediate_mod && op.b.neg)) [[unlikely]] return Sm70Status::BadModifier;
  if (op.dst_high && !present(op.a_high)) [[unlikely]] return Sm70Status::BadOperand;
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.a, op.b, op.dst_high ? op.a_high : Sm70Src::zero());
  w.flag(kIntermediate, op.intermediate_mod);
  w.field(kShift, op.shift);
  w.flag(kDstHigh, op.dst_high);
  w.pred_dst(kOverflow, op.overflow);
  w.flag(kX, op.extended);
  if (op.extended) w.pred_src(kCarry, kCarryNot, op.carry);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Lop3& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("Lop3", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("Lop3", "if is_uniform()"));
  constexpr BitRange kPred = sm70_field("Lop3", "otherwise", "False: predicate");
  constexpr BitRange kPredNot = sm70_field("Lop3", "otherwise", "False: invert");
  static_assert(sm70_field("Lop3", "if is_uniform()", "False: uniform predicate").lo == kPred.lo);
  constexpr BitRange kLut = sm70_field("Lop3", "always", "op.lut");
  constexpr BitRange kFalse = sm70_field("Lop3", "always", "false");
  constexpr BitRange kPredDst = sm70_field("Lop3", "always", "7");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.src0) && present(op.src1) && present(op.src2))) return w.status();
  // A bitwise not belongs in the table, not on the sources (NAK folds it before encoding).
  if (op.src0.neg || op.src1.neg || op.src2.neg || op.src0.abs || op.src1.abs || op.src2.abs) [[unlikely]] return Sm70Status::BadModifier;
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.src0, op.src1, op.src2);
  w.pred_src(kPred, kPredNot, Sm70Pred::never());
  w.field(kLut, op.lut);
  w.flag(kFalse, false);
  w.field(kPredDst, kSm70True);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70PLop3& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("PLop3", "otherwise");
  constexpr uint32_t kUOp = sm70_opcode("PLop3", "if is_uniform()");
  constexpr BitRange kSrc2 = sm70_field("PLop3", "otherwise; otherwise", "src2: predicate");
  constexpr BitRange kSrc2Not = sm70_field("PLop3", "otherwise; otherwise", "src2: invert");
  constexpr const char* kUniformSrc2 = "otherwise; if src2  .as_reg() .is_some_and(|r| r.is_uniform())";
  static_assert(sm70_field("PLop3", kUniformSrc2, "src2: uniform predicate").lo == kSrc2.lo);
  constexpr BitRange kSrc2Uniform = sm70_field("PLop3", kUniformSrc2, "true");
  constexpr BitRange kSrc1 = sm70_field("PLop3", "otherwise", "src1: predicate");
  constexpr BitRange kSrc1Not = sm70_field("PLop3", "otherwise", "src1: invert");
  constexpr BitRange kSrc0 = sm70_field("PLop3", "otherwise", "src0: predicate");
  constexpr BitRange kSrc0Not = sm70_field("PLop3", "otherwise", "src0: invert");
  static_assert(sm70_field("PLop3", "if is_uniform()", "src0: uniform predicate").lo == kSrc0.lo);
  static_assert(sm70_field("PLop3", "if is_uniform()", "src1: uniform predicate").lo == kSrc1.lo);
  static_assert(sm70_field("PLop3", "if is_uniform()", "src2: uniform predicate").lo == kSrc2.lo);
  constexpr BitRange kLut1 = sm70_field("PLop3", "always", "ops[1].lut");
  constexpr BitRange kLut0Low = sm70_field("PLop3", "always", "ops[0].lut & 0x7");
  constexpr BitRange kLut0High = sm70_field("PLop3", "always", "ops[0].lut >> 3");
  constexpr BitRange kDst0 = sm70_field("PLop3", "always", "dst0");
  constexpr BitRange kDst1 = sm70_field("PLop3", "always", "dst1");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer)) return w.status();
  if (op.src2_uniform && (op.uniform || !generation_.uniform_datapath)) [[unlikely]] return op.uniform ? Sm70Status::BadOperand : Sm70Status::WrongGeneration;
  w.opcode(op.uniform ? kUOp : kOp);
  w.pred_src(kSrc0, kSrc0Not, op.src0);
  w.pred_src(kSrc1, kSrc1Not, op.src1);
  w.pred_src(kSrc2, kSrc2Not, op.src2);
  if (op.src2_uniform) w.flag(kSrc2Uniform, true);
  w.field(kLut1, op.lut1);
  w.field(kLut0Low, op.lut0 & 0x7u);
  w.field(kLut0High, static_cast<uint32_t>(op.lut0) >> 3);
  w.pred_dst(kDst0, op.dst0);
  w.pred_dst(kDst1, op.dst1);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Shf& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("Shf", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("Shf", "if is_uniform()"));
  constexpr BitRange kType = sm70_field("Shf", "always", "data_type");
  constexpr BitRange kWrap = sm70_field("Shf", "always", "wrap");
  constexpr BitRange kRight = sm70_field("Shf", "always", "right");
  constexpr BitRange kDstHigh = sm70_field("Shf", "always", "dst_high");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.low) && present(op.shift) && present(op.high))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.low, op.shift, op.high);
  w.field(kType, static_cast<uint32_t>(op.type));
  w.flag(kWrap, op.wrap);
  w.flag(kRight, op.right);
  w.flag(kDstHigh, op.dst_high);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Sgxt& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("Sgxt", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("Sgxt", "if is_uniform()"));
  constexpr BitRange kSigned = sm70_field("Sgxt", "always", "signed");
  constexpr BitRange kFalse = sm70_field("Sgxt", "always", "false");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.a) && present(op.bits))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.a, op.bits, Sm70Src::unused());
  w.flag(kSigned, op.is_signed);
  w.flag(kFalse, false);
  return w.finish(out);
}

// --- conversions and moves -------------------------------------------------------------------------------------------------------------------------

Sm70Status Sm70Encoder::encode(const Sm70F2F& op, InstructionBits* out) const {
  // The NAK row's opcode is cut short in the document ("where opcode = if ... {"); the codegen table gives both forms.
  constexpr uint32_t kOp = alu_op(sm70_codegen_opcode("F2F", "if typeSizeof(sType) != 8 && typeSizeof(dType) != 8"));
  constexpr uint32_t kWideOp = alu_op(sm70_codegen_opcode("F2F", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("F2F", "if is_uniform()"));
  constexpr BitRange kDstSize = sm70_field("F2F", "always", "(dst_type");
  constexpr BitRange kRnd = sm70_field("F2F", "always", "rounding");
  constexpr BitRange kFtz = sm70_field("F2F", "always", "ftz");
  constexpr BitRange kSrcSize = sm70_field("F2F", "always", "(src_type");
  Writer w(generation_, op.guard);
  uint32_t src_size = 0, dst_size = 0;
  if (!float_size_code(op.src_bits, &src_size) || !float_size_code(op.dst_bits, &dst_size)) [[unlikely]] return Sm70Status::OutOfRange;
  if (!w.uniform_allowed(op.uniform, UniformClass::Fp32) || !w.require(present(op.src))) return w.status();
  if (op.uniform && (op.src_bits == 64 || op.dst_bits == 64)) [[unlikely]] return Sm70Status::BadOperand;   // no FP64 on the uniform datapath
  const bool wide = op.src_bits == 64 || op.dst_bits == 64;
  w.alu(op.uniform ? kUOp : wide ? kWideOp : kOp, op.uniform, &op.dst, Sm70Src::unused(), op.src, Sm70Src::unused(),
        op.src_bits == 16 ? SrcType::F16 : SrcType::Other);
  w.field(kDstSize, dst_size);
  w.field(kRnd, rounding(op.rnd));
  w.flag(kFtz, op.ftz);
  w.field(kSrcSize, src_size);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70F2FP& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("F2FP", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("F2FP", "if is_uniform()"));
  constexpr BitRange kUDstSize = sm70_field("F2FP", "if is_uniform()", "(dst_type");
  constexpr BitRange kUSrcSize = sm70_field("F2FP", "if is_uniform()", "(src_type");
  constexpr BitRange kFalse78 = sm70_field_at("F2FP", "always", "78", "false");
  constexpr BitRange kFalse72 = sm70_field_at("F2FP", "always", "72", "false");
  constexpr BitRange kRnd = sm70_field("F2FP", "always", "rounding");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::F2fp) || !w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.src0, op.src1, Sm70Src::zero());
  if (op.uniform) {
    w.field(kUDstSize, 1);   // F16: log2(16 / 8)
    w.field(kUSrcSize, 2);   // F32
  }
  w.flag(kFalse78, false);
  w.flag(kFalse72, false);
  w.field(kRnd, rounding(op.rnd));
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70F2I& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_codegen_opcode("F2I", "if typeSizeof(sType) != 8 && typeSizeof(dType) != 8"));
  constexpr uint32_t kWideOp = alu_op(sm70_codegen_opcode("F2I", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("F2I", "if is_uniform()"));
  constexpr BitRange kSigned = sm70_field("F2I", "always", "dst_type.is_signed()");
  constexpr BitRange kDstSize = sm70_field("F2I", "always", "(dst_type");
  constexpr BitRange kFalse = sm70_field("F2I", "always", "false");
  constexpr BitRange kRnd = sm70_field("F2I", "always", "rounding");
  constexpr BitRange kFtz = sm70_field("F2I", "always", "ftz");
  constexpr BitRange kSrcSize = sm70_field("F2I", "always", "(src_type");
  Writer w(generation_, op.guard);
  uint32_t src_size = 0, dst_size = 0;
  if (!float_size_code(op.src_bits, &src_size) || !int_size_code(op.dst_bits, &dst_size)) [[unlikely]] return Sm70Status::OutOfRange;
  if (!w.uniform_allowed(op.uniform, UniformClass::Fp32) || !w.require(present(op.src))) return w.status();
  if (op.uniform && (op.src_bits == 64 || op.dst_bits == 64)) [[unlikely]] return Sm70Status::BadOperand;
  const bool wide = op.src_bits == 64 || op.dst_bits == 64;
  w.alu(op.uniform ? kUOp : wide ? kWideOp : kOp, op.uniform, &op.dst, Sm70Src::unused(), op.src, Sm70Src::unused(),
        op.src_bits == 16 ? SrcType::F16 : SrcType::Other);
  w.flag(kSigned, op.dst_signed);
  w.field(kDstSize, dst_size);
  w.flag(kFalse, false);
  w.field(kRnd, rounding(op.rnd));
  w.flag(kFtz, op.ftz);
  w.field(kSrcSize, src_size);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70I2F& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("I2F", "otherwise; if src_type.bits() <= 32 && dst_type.bits() <= 32"));
  constexpr uint32_t kWideOp = alu_op(sm70_opcode("I2F", "otherwise; otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("I2F", "if is_uniform()"));
  constexpr BitRange kZero = sm70_field("I2F", "always", "0");
  constexpr BitRange kSigned = sm70_field("I2F", "always", "src_type.is_signed()");
  constexpr BitRange kDstSize = sm70_field("I2F", "always", "(dst_type");
  constexpr BitRange kRnd = sm70_field("I2F", "always", "rounding");
  constexpr BitRange kSrcSize = sm70_field("I2F", "always", "(src_type");
  Writer w(generation_, op.guard);
  uint32_t src_size = 0, dst_size = 0;
  if (!int_size_code(op.src_bits, &src_size) || !float_size_code(op.dst_bits, &dst_size)) [[unlikely]] return Sm70Status::OutOfRange;
  if (!w.uniform_allowed(op.uniform, UniformClass::Fp32) || !w.require(present(op.src))) return w.status();
  if (op.uniform && (op.src_bits == 64 || op.dst_bits == 64)) [[unlikely]] return Sm70Status::BadOperand;
  if (op.src.abs) [[unlikely]] return Sm70Status::BadModifier;
  const bool wide = op.src_bits == 64 || op.dst_bits == 64;
  w.alu(op.uniform ? kUOp : wide ? kWideOp : kOp, op.uniform, &op.dst, Sm70Src::unused(), op.src, Sm70Src::unused());
  // 61:60 = 0 is the swizzle field of source 1, already zero; an immediate source occupies those bits as part of its value.
  if (op.src.kind != Sm70Src::Kind::Imm32) w.field(kZero, 0);
  w.flag(kSigned, op.src_signed);
  w.field(kDstSize, dst_size);
  w.field(kRnd, rounding(op.rnd));
  w.field(kSrcSize, src_size);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70FRnd& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_codegen_opcode("FRND", "if typeSizeof(sType) != 8 && typeSizeof(dType) != 8"));
  constexpr uint32_t kWideOp = alu_op(sm70_codegen_opcode("FRND", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("FRnd", "if is_uniform()"));
  constexpr BitRange kSrcSize = sm70_field("FRnd", "always", "(src_type");
  constexpr BitRange kFtz = sm70_field("FRnd", "always", "ftz");
  constexpr BitRange kRnd = sm70_field("FRnd", "always", "rounding");
  constexpr BitRange kDstSize = sm70_field("FRnd", "always", "(dst_type");
  Writer w(generation_, op.guard);
  uint32_t src_size = 0, dst_size = 0;
  if (!float_size_code(op.src_bits, &src_size) || !float_size_code(op.dst_bits, &dst_size)) [[unlikely]] return Sm70Status::OutOfRange;
  if (!w.uniform_allowed(op.uniform, UniformClass::Fp32) || !w.require(present(op.src))) return w.status();
  if (op.uniform && (op.src_bits == 64 || op.dst_bits == 64)) [[unlikely]] return Sm70Status::BadOperand;
  const bool wide = op.src_bits == 64 || op.dst_bits == 64;
  w.alu(op.uniform ? kUOp : wide ? kWideOp : kOp, op.uniform, &op.dst, Sm70Src::unused(), op.src, Sm70Src::unused(),
        op.src_bits == 16 ? SrcType::F16 : SrcType::Other);
  w.field(kSrcSize, src_size);
  w.flag(kFtz, op.ftz);
  w.field(kRnd, rounding(op.rnd));
  w.field(kDstSize, dst_size);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Mov& op, InstructionBits* out) const {
  constexpr uint32_t kUOp = sm70_opcode("Mov", "if is_uniform()");
  constexpr BitRange kUForm = sm70_field("Mov", "if is_uniform();  is register", "form");
  constexpr uint32_t kOp = alu_op(sm70_opcode("Mov", "if is_uniform(); otherwise"));
  constexpr BitRange kLanes = sm70_field("Mov", "if is_uniform(); otherwise", "quad_lanes");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.src))) return w.status();
  if (op.uniform) {
    // UMOV: opcode 0xc82 with the form replaced: 6 (a uniform register in the source 1 slot) or 4 (an immediate).
    const bool immediate = op.src.kind == Sm70Src::Kind::Imm32;
    if (!immediate && op.src.kind != Sm70Src::Kind::UGpr && op.src.kind != Sm70Src::Kind::Zero) [[unlikely]] return Sm70Status::BadOperand;
    if (op.src.neg || op.src.abs || op.src.swizzle != Sm70Swizzle::None || op.quad_lanes != 0xf) [[unlikely]] return Sm70Status::BadModifier;
    w.field(BitRange{0, kUForm.lo}, kUOp & ((1u << kUForm.lo) - 1));
    w.field(kUForm, immediate ? 4 : 6);
    w.udst(16, op.dst);
    if (immediate) {
      w.at(kSrc1Imm, 32, op.src.imm);
    } else {
      w.ureg(kSrc1Reg, op.src);
      w.at(kUniformBit, 1, 1);
    }
    return w.finish(out);
  }
  w.alu(kOp, false, &op.dst, Sm70Src::unused(), op.src, Sm70Src::unused());
  w.field(kLanes, op.quad_lanes);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Prmt& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("Prmt", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("Prmt", "if is_uniform()"));
  constexpr BitRange kMode = sm70_field("Prmt", "always", "mode");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.src0) && present(op.sel) && present(op.src1))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.src0, op.sel, op.src1);
  w.field(kMode, static_cast<uint32_t>(op.mode));
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Sel& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("Sel", "otherwise"));
  constexpr uint32_t kUOp = alu_op(sm70_opcode("Sel", "if is_uniform()"));
  constexpr BitRange kCond = sm70_field("Sel", "otherwise", "cond: predicate");
  constexpr BitRange kCondNot = sm70_field("Sel", "otherwise", "cond: invert");
  static_assert(sm70_field("Sel", "if is_uniform()", "cond: uniform predicate").lo == kCond.lo);
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer) || !w.require(present(op.src0) && present(op.src1))) return w.status();
  w.alu(op.uniform ? kUOp : kOp, op.uniform, &op.dst, op.src0, op.src1, Sm70Src::unused());
  w.pred_src(kCond, kCondNot, op.cond);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Shfl& op, InstructionBits* out) const {
  // The four forms by (lane, c): the document's condition text is garbled for the last two rows, but their fields say which is which.
  constexpr uint32_t kRegReg = sm70_opcode("Shfl", "lane is GPR or RZ");
  constexpr uint32_t kRegImm = sm70_opcode("Shfl", "lane is immediate");   // lane in a GPR, c immediate (the rows hold "lane: GPR", "imm_c")
  constexpr uint32_t kImmReg = sm70_opcode("Shfl", "is GPR or RZ");        // lane immediate, c in a GPR
  constexpr uint32_t kImmImm = sm70_opcode("Shfl", "is immediate");
  constexpr BitRange kLane = sm70_field("Shfl", "lane is GPR or RZ", "lane");
  constexpr BitRange kC = sm70_field("Shfl", "lane is GPR or RZ", "c:");
  constexpr BitRange kImmC = sm70_field("Shfl", "lane is immediate", "imm_c");
  constexpr BitRange kImmLane = sm70_field("Shfl", "is GPR or RZ", "imm_lane");
  static_assert(sm70_field("Shfl", "is immediate", "imm_c").lo == kImmC.lo && sm70_field("Shfl", "is immediate", "imm_lane").lo == kImmLane.lo);
  constexpr BitRange kDst = sm70_field("Shfl", "always", "dst");
  constexpr BitRange kInBounds = sm70_field("Shfl", "always", "in_bounds");
  constexpr BitRange kSrc = sm70_field("Shfl", "always", "src");
  constexpr BitRange kShflOp = sm70_field("Shfl", "always", "op");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src) && present(op.lane) && present(op.c))) return w.status();
  const bool lane_imm = op.lane.kind == Sm70Src::Kind::Imm32;
  const bool c_imm = op.c.kind == Sm70Src::Kind::Imm32;
  w.opcode(lane_imm ? (c_imm ? kImmImm : kImmReg) : (c_imm ? kRegImm : kRegReg));
  if (lane_imm) {
    w.field(kImmLane, op.lane.imm);
  } else {
    w.gpr(kLane.lo, op.lane);
  }
  if (c_imm) {
    w.field(kImmC, op.c.imm);
  } else {
    w.gpr(kC.lo, op.c);
  }
  w.dst(kDst.lo, op.dst);
  w.pred_dst(kInBounds, op.in_bounds);
  w.gpr(kSrc.lo, op.src);
  w.field(kShflOp, static_cast<uint32_t>(op.op));
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70R2UR& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("R2UR", "otherwise");
  constexpr uint32_t kOp100 = sm70_opcode("R2UR", "if e.sm >= 100");
  constexpr BitRange kDst = sm70_field("R2UR", "always", "dst");
  constexpr BitRange kSrc = sm70_field("R2UR", "always", "src");
  constexpr BitRange kUnused = sm70_field("R2UR", "always", "unused");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(true, UniformClass::Integer) || !w.require(present(op.src))) return w.status();
  w.opcode(generation_.sm >= 100 ? kOp100 : kOp);
  w.udst(kDst.lo, op.dst);
  w.gpr(kSrc.lo, op.src);
  w.pred_dst(kUnused, kSm70True);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Redux& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Redux", "always");
  constexpr BitRange kDst = sm70_field("Redux", "always", "dst");
  constexpr BitRange kSrc = sm70_field("Redux", "always", "src");
  constexpr BitRange kSigned = sm70_field("Redux", "always", "op: Min(cmp_type)");
  constexpr BitRange kReduxOp = sm70_field("Redux", "always", "op: And");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(true, UniformClass::Integer) || !w.require(present(op.src))) return w.status();
  // Signedness belongs to MIN and MAX only.
  if (op.is_signed && op.op != Sm70ReduxOp::Min && op.op != Sm70ReduxOp::Max) [[unlikely]] return Sm70Status::BadModifier;
  w.opcode(kOp);
  w.udst(kDst.lo, op.dst);
  w.gpr(kSrc.lo, op.src);
  w.flag(kSigned, op.is_signed);
  w.field(kReduxOp, static_cast<uint32_t>(op.op));
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Vote& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Vote", "otherwise");
  constexpr uint32_t kUOp = sm70_opcode("Vote", "if is_uniform()");
  constexpr BitRange kBallot = sm70_field("Vote", "otherwise", "ballot");
  static_assert(sm70_field("Vote", "if is_uniform()", "ballot").lo == kBallot.lo);
  constexpr BitRange kVoteOp = sm70_field("Vote", "always", "op");
  constexpr BitRange kVote = sm70_field("Vote", "always", "vote");
  constexpr BitRange kPred = sm70_field("Vote", "always", "pred: predicate");
  constexpr BitRange kPredNot = sm70_field("Vote", "always", "pred: invert");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer)) return w.status();
  w.opcode(op.uniform ? kUOp : kOp);
  if (op.uniform) {
    w.udst(kBallot.lo, op.ballot);
  } else {
    w.dst(kBallot.lo, op.ballot);
  }
  w.field(kVoteOp, static_cast<uint32_t>(op.op));
  w.pred_dst(kVote, op.vote);
  w.pred_src(kPred, kPredNot, op.pred);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Match& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Match", "always");
  constexpr BitRange kMask = sm70_field("Match", "always", "mask");
  constexpr BitRange kSrc = sm70_field("Match", "always", "src");
  constexpr BitRange kU64 = sm70_field("Match", "always", "u64");
  constexpr BitRange kAny = sm70_field("Match", "always", "op: Any");
  constexpr BitRange kPred = sm70_field("Match", "always", "pred");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.src))) return w.status();
  if (!op.all && op.pred != kSm70True) [[unlikely]] return Sm70Status::BadOperand;   // MATCH.ANY has no predicate result
  w.opcode(kOp);
  w.dst(kMask.lo, op.mask);
  w.gpr(kSrc.lo, op.src);
  w.flag(kU64, op.u64);
  w.flag(kAny, !op.all);
  w.pred_dst(kPred, op.pred);
  return w.finish(out);
}

// --- control ---------------------------------------------------------------------------------------------------------------------------------------

Sm70Status Sm70Encoder::encode(const Sm70Bra& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Bra", "otherwise");
  constexpr uint32_t kUOp = sm70_opcode("Bra", "if cond.is_upred_reg()");
  constexpr BitRange kUCond = sm70_field("Bra", "if cond.is_upred_reg()", "cond: uniform predicate");
  constexpr BitRange kUCondNot = sm70_field("Bra", "if cond.is_upred_reg()", "cond: invert");
  constexpr BitRange kUBit32 = sm70_field_at("Bra", "if cond.is_upred_reg()", "32", "true");
  constexpr BitRange kUPred = sm70_field("Bra", "if cond.is_upred_reg()", "0x7");
  constexpr BitRange kUBit91 = sm70_field_at("Bra", "if cond.is_upred_reg()", "91", "true");
  constexpr BitRange kBit32 = sm70_field("Bra", "otherwise", "false");
  constexpr BitRange kCond = sm70_field("Bra", "otherwise", "cond: predicate");
  constexpr BitRange kCondNot = sm70_field("Bra", "otherwise", "cond: invert");
  Writer w(generation_, op.guard);
  if (op.uniform_cond) {
    if (!w.uniform_allowed(true, UniformClass::Integer)) return w.status();
    w.opcode(kUOp);
    w.pred_src(kUCond, kUCondNot, op.cond);
    w.flag(kUBit32, true);
    w.field(kUPred, 7);
    w.flag(kUBit91, true);
  } else {
    w.opcode(kOp);
    w.flag(kBit32, false);
    w.pred_src(kCond, kCondNot, op.cond);
  }
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70BSsy& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("BSSy", "always");
  constexpr BitRange kBar = sm70_field("BSSy", "always", "bar_out");
  constexpr BitRange kCond = sm70_field("BSSy", "always", "cond: predicate");
  constexpr BitRange kCondNot = sm70_field("BSSy", "always", "cond: invert");
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.barrier(kBar, op.barrier);
  w.pred_src(kCond, kCondNot, op.cond);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70BSync& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("BSync", "always");
  constexpr BitRange kBar = sm70_field("BSync", "always", "bar");
  constexpr BitRange kCond = sm70_field("BSync", "always", "cond: predicate");
  constexpr BitRange kCondNot = sm70_field("BSync", "always", "cond: invert");
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.barrier(kBar, op.barrier);
  w.pred_src(kCond, kCondNot, op.cond);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Break& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Break", "always");
  constexpr BitRange kBar = sm70_field("Break", "always", "bar_out");
  constexpr BitRange kCond = sm70_field("Break", "always", "cond: predicate");
  constexpr BitRange kCondNot = sm70_field("Break", "always", "cond: invert");
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.barrier(kBar, op.barrier);
  w.pred_src(kCond, kCondNot, op.cond);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70BClear& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("BClear", "always");
  constexpr BitRange kUnused = sm70_field("BClear", "always", "unused");
  constexpr BitRange kBar = sm70_field("BClear", "always", "dst");
  constexpr BitRange kTrue = sm70_field("BClear", "always", "true");
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.dst(kUnused.lo, Sm70Dst::discard());
  w.barrier(kBar, op.barrier);
  w.flag(kTrue, true);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70BMov& op, InstructionBits* out) const {
  constexpr uint32_t kToBar = sm70_opcode("BMov", "if dst_is_bar(dst)");
  constexpr BitRange kToBarBar = sm70_field("BMov", "if dst_is_bar(dst)", "dst");
  constexpr BitRange kToBarSrc = sm70_field("BMov", "if dst_is_bar(dst)", "src");
  constexpr BitRange kToBarClear = sm70_field("BMov", "if dst_is_bar(dst)", "clear");
  constexpr uint32_t kFromBar = sm70_opcode("BMov", "otherwise");
  constexpr BitRange kFromBarDst = sm70_field("BMov", "otherwise", "dst");
  constexpr BitRange kFromBarBar = sm70_field("BMov", "otherwise", "src");
  constexpr BitRange kFromBarClear = sm70_field("BMov", "otherwise", "clear");
  Writer w(generation_, op.guard);
  if (op.to_barrier) {
    if (!w.require(present(op.src))) return w.status();
    w.opcode(kToBar);
    w.barrier(kToBarBar, op.barrier);
    w.gpr(kToBarSrc.lo, op.src);
    w.flag(kToBarClear, op.clear);
  } else {
    w.opcode(kFromBar);
    w.dst(kFromBarDst.lo, op.dst);
    w.barrier(kFromBarBar, op.barrier);
    w.flag(kFromBarClear, op.clear);
  }
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70WarpSync& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("WarpSync", "always"));
  constexpr BitRange kPred = sm70_field("WarpSync", "always", "True: predicate");
  constexpr BitRange kPredNot = sm70_field("WarpSync", "always", "True: invert");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.mask))) return w.status();
  w.alu(kOp, false, nullptr, Sm70Src::unused(), op.mask, Sm70Src::unused());
  w.pred_src(kPred, kPredNot, Sm70Pred::always());
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Exit& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Exit", "always");
  constexpr BitRange kFalse84 = sm70_field_at("Exit", "always", "84", "false");
  constexpr BitRange kFalse85 = sm70_field_at("Exit", "always", "85", "false");
  constexpr BitRange kPred = sm70_field("Exit", "always", "0x7");
  constexpr BitRange kFalse90 = sm70_field_at("Exit", "always", "90", "false");
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.flag(kFalse84, false);
  w.flag(kFalse85, false);
  w.field(kPred, 7);
  w.flag(kFalse90, false);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Kill& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Kill", "always");
  constexpr BitRange kPred = sm70_field("Kill", "always", "True: predicate");
  constexpr BitRange kPredNot = sm70_field("Kill", "always", "True: invert");
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.pred_src(kPred, kPredNot, Sm70Pred::always());
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Nop& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Nop", "always");
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Bar& op, InstructionBits* out) const {
  // NAK's table gives only BAR.SYNC 0 (0xb1d: form 5 of operation 0x11d); the codegen table gives the operand forms, the operation and the
  // reduction: form 1 with the barrier id in a GPR at 39:32, form 4 with the id immediate and the thread count in a GPR, form 5 with the
  // id immediate (57:54) and no count.
  constexpr uint32_t kNakBar = sm70_opcode("Bar", "always");
  constexpr uint32_t kBarOp = 0x11d;   // "(n << 9) | 0x11d" in each codegen form row
  static_assert(kNakBar == ((5u << 9) | kBarOp));
  constexpr BitRange kIdReg = sm70_codegen_field("BAR", "if src0.getFile() == FILE_GPR", "GPR src0");
  constexpr BitRange kCountReg = sm70_codegen_field("BAR", "otherwise; if src1.getFile() == FILE_GPR", "GPR src1");
  constexpr BitRange kId = sm70_codegen_field("BAR", "otherwise", "imm->reg.data.u32");
  constexpr BitRange kSubop = sm70_codegen_field("BAR", "always", "subop");
  constexpr BitRange kRedop = sm70_codegen_field("BAR", "always", "redop");
  constexpr BitRange kPred = sm70_codegen_field("BAR", "if srcExists(2) && (predSrc != 2)", "predicate src2");
  constexpr BitRange kPredNot = sm70_codegen_field("BAR", "if srcExists(2) && (predSrc != 2)", "src2.mod");
  Writer w(generation_, op.guard);
  uint32_t subop = 0, redop = 0;
  switch (op.op) {
    case Sm70BarOp::Sync: subop = 0; break;
    case Sm70BarOp::Arrive: subop = 1; break;
    case Sm70BarOp::RedPopc: subop = 2; redop = 0; break;
    case Sm70BarOp::RedAnd: subop = 2; redop = 1; break;
    case Sm70BarOp::RedOr: subop = 2; redop = 2; break;
  }
  const bool id_imm = op.id.kind == Sm70Src::Kind::Imm32;
  if (!id_imm && op.id.kind != Sm70Src::Kind::Gpr && op.id.kind != Sm70Src::Kind::Zero) [[unlikely]] return Sm70Status::BadOperand;
  if (!id_imm && present(op.count)) [[unlikely]] return Sm70Status::BadOperand;   // no form takes both in registers
  if (op.count.kind == Sm70Src::Kind::Imm32 || op.count.kind == Sm70Src::Kind::CBuf) [[unlikely]] return Sm70Status::BadOperand;
  if (subop == 2 && op.red_pred.index == kSm70True && op.red_pred.invert) [[unlikely]] return Sm70Status::BadOperand;
  uint32_t form = 5;
  if (!id_imm) {
    form = 1;
    w.gpr(kIdReg.lo, op.id);
  } else {
    if (present(op.count)) {
      form = 4;
      w.gpr(kCountReg.lo, op.count);
    }
    w.field(kId, op.id.imm);
  }
  w.field(BitRange{0, 9}, kBarOp);
  w.field(BitRange{9, 3}, form);
  w.field(kSubop, subop);
  w.field(kRedop, redop);
  w.pred_src(kPred, kPredNot, subop == 2 ? op.red_pred : Sm70Pred::always());
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Out& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("Out", "always"));
  static_assert(sm70_opcode("OutFinal", "always") == kOp);
  constexpr BitRange kType = sm70_field("Out", "always", "out_type");
  Writer w(generation_, op.guard);
  if (!w.require(present(op.handle))) return w.status();
  if (op.final) {
    // OUT.FINAL: dst None (RZ), source 1 the zero register, no type.
    const Sm70Dst none = Sm70Dst::discard();
    w.alu(kOp, false, &none, op.handle, Sm70Src::zero(), Sm70Src::unused());
  } else {
    if (!w.require(present(op.stream))) return w.status();
    w.alu(kOp, false, &op.dst, op.handle, op.stream, Sm70Src::unused());
    w.field(kType, static_cast<uint32_t>(op.type));
  }
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Nanosleep& op, InstructionBits* out) const {
  constexpr uint32_t kOp = alu_op(sm70_opcode("Nanosleep", "always"));
  constexpr BitRange kFalse83 = sm70_field_at("Nanosleep", "always", "83", "false");
  constexpr BitRange kFalse85 = sm70_field_at("Nanosleep", "always", "85", "false");
  constexpr BitRange kFalse86 = sm70_field_at("Nanosleep", "always", "86", "false");
  constexpr BitRange kPred = sm70_field("Nanosleep", "always", "true: predicate");
  constexpr BitRange kPredNot = sm70_field("Nanosleep", "always", "true: invert");
  // "111:106 = 0x3f" lies inside the control fields (stall 108:105, yield 109, write barrier 112:110), which the scheduler writes after the
  // instruction and which therefore replace it, as in NAK; it is not written here (status file).
  static_assert(sm70_field("Nanosleep", "always", "0x3f").lo == 106);
  Writer w(generation_, op.guard);
  if (!w.require(present(op.time))) return w.status();
  w.alu(kOp, false, nullptr, Sm70Src::unused(), op.time, Sm70Src::unused());
  w.flag(kFalse83, false);
  w.flag(kFalse85, false);
  w.flag(kFalse86, false);
  w.pred_src(kPred, kPredNot, Sm70Pred::always());
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70CS2R& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("CS2R", "always");
  constexpr BitRange kDst = sm70_field("CS2R", "always", "dst:");
  constexpr BitRange kIdx = sm70_field("CS2R", "always", "idx");
  constexpr BitRange kPair = sm70_field("CS2R", "always", "dst.as_reg()");
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.field(kIdx, op.index);
  w.flag(kPair, op.pair);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70S2R& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("S2R", "otherwise");
  constexpr uint32_t kUOp = sm70_opcode("S2R", "if is_uniform()");
  constexpr BitRange kDst = sm70_field("S2R", "otherwise", "dst");
  constexpr BitRange kIdx = sm70_field("S2R", "always", "idx");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer)) return w.status();
  w.opcode(op.uniform ? kUOp : kOp);
  if (op.uniform) {
    w.udst(kDst.lo, op.dst);
  } else {
    w.dst(kDst.lo, op.dst);
  }
  w.field(kIdx, op.index);
  return w.finish(out);
}

}  // namespace hardware::nv_isa
