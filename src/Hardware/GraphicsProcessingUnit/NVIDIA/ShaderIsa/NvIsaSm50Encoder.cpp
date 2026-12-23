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

// The SM 5.x / 6.x arithmetic, conversion and move instructions (NAK tables of docs/Hardware/Nvidia/ShaderIsa.Sm50Maxwell.md): every opcode,
// field and enumeration value is looked up in the generated rows at compile time.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Writer.hpp"

namespace hardware::nv_isa {

using sm50_writer::Forms;
using sm50_writer::Writer;
using sm50_writer::forms;

namespace {

// --- shared enumerations, checked against the helper tables ---------------------------------------------------------------------------------

constexpr const char* kFloatCmp = "set_float_cmp_op (SM50Encoder)";
constexpr const char* kIntCmp = "set_int_cmp_op (SM50Encoder)";
constexpr const char* kPredSet = "set_pred_set_op (SM50Encoder)";
static_assert(sm50_value(kFloatCmp, "always", "op", "OrdLt") == uint32_t(Sm70FloatCmp::OrdLt) &&
              sm50_value(kFloatCmp, "always", "op", "OrdGe") == uint32_t(Sm70FloatCmp::OrdGe) &&
              sm50_value(kFloatCmp, "always", "op", "IsNum") == uint32_t(Sm70FloatCmp::IsNum) &&
              sm50_value(kFloatCmp, "always", "op", "IsNan") == uint32_t(Sm70FloatCmp::IsNan) &&
              sm50_value(kFloatCmp, "always", "op", "UnordLt") == uint32_t(Sm70FloatCmp::UnordLt) &&
              sm50_value(kFloatCmp, "always", "op", "UnordGe") == uint32_t(Sm70FloatCmp::UnordGe));
static_assert(sm50_value(kIntCmp, "always", "op", "False") == uint32_t(Sm70IntCmp::False) &&
              sm50_value(kIntCmp, "always", "op", "Lt") == uint32_t(Sm70IntCmp::Lt) &&
              sm50_value(kIntCmp, "always", "op", "Ne") == uint32_t(Sm70IntCmp::Ne) &&
              sm50_value(kIntCmp, "always", "op", "True") == uint32_t(Sm70IntCmp::True));
static_assert(sm50_value(kPredSet, "always", "op", "And") == uint32_t(Sm70PredSetOp::And) &&
              sm50_value(kPredSet, "always", "op", "Xor") == uint32_t(Sm70PredSetOp::Xor));
static_assert(sm50_value("FAdd", "otherwise", "rounding rnd_mode", "RM") == uint32_t(Sm70Rounding::Rm) &&
              sm50_value("FAdd", "otherwise", "rounding rnd_mode", "RZ") == uint32_t(Sm70Rounding::Rz));

bool valid_float_cmp(Sm70FloatCmp c) {
  const uint32_t v = static_cast<uint32_t>(c);
  return v >= 1 && v <= 0x0e;
}
bool valid_set_op(Sm70PredSetOp op) { return static_cast<uint32_t>(op) <= 2; }
bool valid_rounding(Sm70Rounding r) { return static_cast<uint32_t>(r) <= 3; }

// Shared checks of the comparison and predicate operations: the enumerations in range.
void check_cmp(Writer& w, Sm70FloatCmp cmp, Sm70PredSetOp set_op) {
  w.require(valid_float_cmp(cmp) && valid_set_op(set_op), Sm70Status::OutOfRange);
}

// A source whose modifiers are written by the operation itself (FFMA's product sign, FLO's not): the same operand without them.
Sm70Src bare(const Sm70Src& s) {
  Sm70Src b = s;
  b.neg = false;
  b.abs = false;
  return b;
}

// --- FADD --------------------------------------------------------------------------------------------------------------------------------------

constexpr const char* kFAddI32 = "if src1 is a 32-bit immediate that does not fit 20 bits";
constexpr Forms kFAddForms = forms("FAdd", "otherwise; src1 is GPR or RZ", "otherwise; src1 is immediate", "otherwise; src1 is c[] constant",
                                   "src1: neg", "src1: abs");

// --- FFMA / DFMA / IMAD: the two families of three-source forms -----------------------------------------------------------------------

constexpr const char* kSrc2RegSrc1Reg = "src2 is GPR or RZ; src1 is GPR or RZ";
constexpr const char* kSrc2RegSrc1Imm = "src2 is GPR or RZ; src1 is immediate";
constexpr const char* kSrc2RegSrc1Cb = "src2 is GPR or RZ; src1 is c[] constant";
constexpr const char* kSrc2Reg = "src2 is GPR or RZ";
constexpr const char* kSrc2Cb = "src2 is c[] constant";

struct ThreeSource {
  Forms src1;         // source 2 a register (at 46:39)
  uint32_t src2_cb;   // source 2 a constant buffer, source 1 then a register at 46:39
};
consteval ThreeSource three_source(const char* instruction) {
  ThreeSource t{forms(instruction, kSrc2RegSrc1Reg, kSrc2RegSrc1Imm, kSrc2RegSrc1Cb), sm50_opcode(instruction, kSrc2Cb)};
  if (sm50_field(instruction, kSrc2Reg, "src2: GPR").lo != sm50_writer::kSrc2 ||
      sm50_field(instruction, kSrc2Cb, "src1: GPR").lo != sm50_writer::kSrc2) {
    sm70_detail::lookup_failed();
  }
  return t;
}

// Writes source 1 and source 2 of a three-source operation (their modifiers are the operation's: the caller writes them).
void three_sources(Writer& w, const ThreeSource& t, const Sm70Src& src1, const Sm70Src& src2) {
  if (Writer::is_reg(src2)) {
    w.b_slot(t.src1, bare(src1));
    w.gpr(sm50_writer::kSrc2, src2);
    return;
  }
  if (src2.kind != Sm70Src::Kind::CBuf || !Writer::is_reg(src1)) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  w.opcode(t.src2_cb);
  w.cbuf(src2);
  w.gpr(sm50_writer::kSrc2, src1);
}

constexpr ThreeSource kFFma = three_source("FFma");
constexpr ThreeSource kDFma = three_source("DFma");
constexpr ThreeSource kIMad = three_source("IMad");

// --- the forms of the two-source operations ----------------------------------------------------------------------------------------------

constexpr Forms kFMnMxForms = forms("FMnMx", "src1 is GPR or RZ", "src1 is immediate", "src1 is c[] constant", "src1: neg", "src1: abs");
constexpr Forms kFMulForms = forms("FMul", "otherwise; src1 is GPR or RZ", "otherwise; src1 is immediate", "otherwise; src1 is c[] constant");
constexpr const char* kFMulI32 = "if src1 is a 32-bit immediate that does not fit 20 bits";
constexpr Forms kRroForms = forms("Rro", "src is GPR or RZ", "src is immediate", "src is c[] constant", "src: neg", "src: abs");
constexpr Forms kFSetForms = forms("FSet", "src1 is GPR or RZ", "src1 is immediate", "src1 is c[] constant", "src1: neg", "src1: abs");
constexpr Forms kFSetPForms = forms("FSetP", "src1 is GPR or RZ", "src1 is immediate", "src1 is c[] constant", "src1: neg", "src1: abs");
constexpr Forms kDAddForms = forms("DAdd", "src1 is GPR or RZ", "src1 is immediate", "src1 is c[] constant", "src1: neg", "src1: abs");
constexpr Forms kDMnMxForms = forms("DMnMx", "src1 is GPR or RZ", "src1 is immediate", "src1 is c[] constant", "src1: neg", "src1: abs");
constexpr Forms kDMulForms = forms("DMul", "src1 is GPR or RZ", "src1 is immediate", "src1 is c[] constant");
constexpr Forms kDSetPForms = forms("DSetP", "src1 is GPR or RZ", "src1 is immediate", "src1 is c[] constant", "src1: neg", "src1: abs");
constexpr Forms kBfeForms = forms("Bfe", "range is GPR or RZ", "range is immediate", "range is c[] constant");
constexpr Forms kFloForms = forms("Flo", "src is GPR or RZ", "src is immediate", "src is c[] constant");
constexpr const char* kIAddI32 = "if let (imm32) = src1.as_imm_not_i20()";
constexpr Forms kIAdd2Forms = forms("IAdd2", "otherwise; src1 is GPR or RZ", "otherwise; src1 is immediate", "otherwise; src1 is c[] constant",
                                    "src1: integer negate");
constexpr Forms kIAdd2XForms = forms("IAdd2X", "otherwise; src1 is GPR or RZ", "otherwise; src1 is immediate", "otherwise; src1 is c[] constant",
                                     "src1: bitwise not");
constexpr const char* kIMulI32 = "if let (i) = src1.as_imm_not_i20()";
constexpr Forms kIMulForms = forms("IMul", "otherwise; src1 is GPR or RZ", "otherwise; src1 is immediate", "otherwise; src1 is c[] constant");
constexpr Forms kIMnMxForms = forms("IMnMx", "src1 is GPR or RZ", "src1 is immediate", "src1 is c[] constant");
constexpr Forms kISetPForms = forms("ISetP", "src1 is GPR or RZ", "src1 is immediate", "src1 is c[] constant");
constexpr const char* kLopI32 = "if let (imm32) = src1.as_imm_not_i20()";
constexpr Forms kLop2Forms = forms("Lop2", "otherwise; src1 is GPR or RZ", "otherwise; src1 is immediate", "otherwise; src1 is c[] constant",
                                   "src1: bitwise not");
constexpr Forms kPopCForms = forms("PopC", "src is GPR or RZ", "src is immediate", "src is c[] constant");
constexpr Forms kShlForms = forms("Shl", "shift is GPR or RZ", "shift is immediate", "shift is c[] constant");
constexpr Forms kShrForms = forms("Shr", "shift is GPR or RZ", "shift is immediate", "shift is c[] constant");

// SHF has no constant-buffer form, and its opcode row is a choice by direction ("if self.right { 0x5cf8 } else { 0x5bf8 }").
consteval Forms shf_forms(bool right) {
  Forms f;
  f.reg = sm50_opcode_choice("Shf", "shift is GPR or RZ", right ? 0 : 1);
  f.imm = sm50_opcode_choice("Shf", "shift is immediate", right ? 0 : 1);
  if (sm50_field("Shf", "shift is GPR or RZ", "shift: GPR").lo != sm50_writer::kSrcB ||
      sm50_field("Shf", "shift is immediate", "imm32").width != sm50_writer::kImm19Bits ||
      sm50_field("Shf", "shift is immediate", "immediate sign").lo != sm50_writer::kImmSign ||
      sm50_writer::optional_field("Shf", "shift is immediate", "imm32: float").width != 0) {
    sm70_detail::lookup_failed();
  }
  return f;
}
constexpr Forms kShfRight = shf_forms(true), kShfLeft = shf_forms(false);

// --- conversions and moves ---------------------------------------------------------------------------------------------------------------

constexpr Forms kF2FForms = forms("F2F", "src is GPR or RZ", "src is immediate", "src is c[] constant", "src: neg", "src: abs");
constexpr Forms kF2IForms = forms("F2I", "src is GPR or RZ", "src is immediate", "src is c[] constant", "src: neg", "src: abs");
constexpr Forms kI2FForms = forms("I2F", "src is GPR or RZ", "src is immediate", "src is c[] constant", "src: integer negate");
constexpr Forms kI2IForms = forms("I2I", "src is GPR or RZ", "src is immediate", "src is c[] constant");
constexpr Forms kMovForms = forms("Mov", "src is GPR or RZ", nullptr, "src is c[] constant");
constexpr Forms kPrmtForms = forms("Prmt", "sel is GPR or RZ", "sel is immediate", "sel is c[] constant");
constexpr Forms kSelForms = forms("Sel", "src1 is GPR or RZ", "src1 is immediate", "src1 is c[] constant");

// Size fields of the conversions: log2 of the size in bytes.
constexpr uint32_t int_size_log2(Sm50IntType t) {
  const uint32_t v = static_cast<uint32_t>(t);
  return v / 2;   // U8/S8 0, U16/S16 1, U32/S32 2, U64/S64 3
}
constexpr bool int_signed(Sm50IntType t) { return (static_cast<uint32_t>(t) & 1) != 0; }
bool valid_int_type(Sm50IntType t) { return static_cast<uint32_t>(t) <= static_cast<uint32_t>(Sm50IntType::S64); }
bool valid_float_type(Sm50FloatType t) { return static_cast<uint32_t>(t) >= 1 && static_cast<uint32_t>(t) <= 3; }

// The F16 half selection of F2F and F2I (bit 41: the upper half): only an F16 source has halves.
void f16_half(Writer& w, BitRange bit, const Sm70Src& src, Sm50FloatType src_type) {
  if (src.swizzle == Sm70Swizzle::None) return;
  if (src_type != Sm50FloatType::F16) [[unlikely]] return w.fail(Sm70Status::BadModifier);
  w.flag(bit, src.swizzle == Sm70Swizzle::H1);
}

}  // namespace

// --- arithmetic --------------------------------------------------------------------------------------------------------------------------------

Sm50Status Sm50Encoder::encode(const Sm50FAdd& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src1.kind == Sm70Src::Kind::Imm32 && !sm50_float_imm_fits(op.src1.imm)) {
    // The 32-bit immediate form: no rounding, saturation or source 1 modifiers.
    if (op.saturate || op.rnd != Sm70Rounding::Rn || !Writer::no_modifiers(op.src1)) [[unlikely]] w.fail(Sm70Status::BadModifier);
    w.opcode(sm50_opcode("FAdd", kFAddI32));
    w.dst(sm50_field("FAdd", kFAddI32, "dst: GPR").lo, op.dst);
    w.src0(op.src0, sm50_field("FAdd", kFAddI32, "src0: neg"), sm50_field("FAdd", kFAddI32, "src0: abs"));
    w.field(sm50_field("FAdd", kFAddI32, "32-bit immediate"), op.src1.imm);
    w.flag(sm50_field("FAdd", kFAddI32, "ftz"), op.ftz);
    return w.finish(out);
  }
  w.b_slot(kFAddForms, op.src1);
  w.dst(sm50_field("FAdd", "otherwise", "dst: GPR").lo, op.dst);
  w.src0(op.src0, sm50_field("FAdd", "otherwise", "src0: neg"), sm50_field("FAdd", "otherwise", "src0: abs"));
  w.field(sm50_field("FAdd", "otherwise", "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm50_field("FAdd", "otherwise", "ftz"), op.ftz);
  w.flag(sm50_field("FAdd", "otherwise", "saturate"), op.saturate);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50FFma& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src2.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  three_sources(w, kFFma, op.src1, op.src2);
  w.dst(sm50_field("FFma", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("FFma", "always", "src0: GPR").lo, bare(op.src0));
  w.flag(sm50_field("FFma", "always", "fneg_fmul"), op.src0.neg != op.src1.neg);
  w.flag(sm50_field("FFma", "always", "fneg_src2"), op.src2.neg);
  w.flag(sm50_field("FFma", "always", "saturate"), op.saturate);
  w.field(sm50_field("FFma", "always", "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm50_field("FFma", "always", "ftz"), op.ftz);
  w.flag(sm50_field("FFma", "always", "dnz"), op.dnz);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50FMul& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  const bool fneg = op.src0.neg != op.src1.neg;
  w.dst(sm50_field("FMul", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("FMul", "always", "src0: GPR").lo, bare(op.src0));
  if (op.src1.kind == Sm70Src::Kind::Imm32 && !sm50_float_imm_fits(op.src1.imm)) {
    // The 32-bit immediate form has no product sign and no rounding mode.
    if (fneg || op.rnd != Sm70Rounding::Rn) [[unlikely]] w.fail(Sm70Status::BadModifier);
    w.opcode(sm50_opcode("FMul", kFMulI32));
    w.field(sm50_field("FMul", kFMulI32, "32-bit immediate"), op.src1.imm);
    w.flag(sm50_field("FMul", kFMulI32, "ftz"), op.ftz);
    w.flag(sm50_field("FMul", kFMulI32, "dnz"), op.dnz);
    w.flag(sm50_field("FMul", kFMulI32, "saturate"), op.saturate);
    return w.finish(out);
  }
  w.b_slot(kFMulForms, bare(op.src1));
  w.field(sm50_field("FMul", "otherwise", "rounding"), static_cast<uint32_t>(op.rnd));
  w.field(sm50_field("FMul", "otherwise", "0x0"), 0);
  w.flag(sm50_field("FMul", "otherwise", "ftz"), op.ftz);
  w.flag(sm50_field("FMul", "otherwise", "dnz"), op.dnz);
  w.flag(sm50_field("FMul", "otherwise", "fneg"), fneg);
  w.flag(sm50_field("FMul", "otherwise", "saturate"), op.saturate);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50FMnMx& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.b_slot(kFMnMxForms, op.src1);
  w.src0(op.src0, sm50_field("FMnMx", "always", "src0: neg"), sm50_field("FMnMx", "always", "src0: abs"));
  w.dst(sm50_field("FMnMx", "always", "dst: GPR").lo, op.dst);
  w.pred_src(sm50_field("FMnMx", "always", "min: predicate"), sm50_field("FMnMx", "always", "min: invert"), op.min);
  w.flag(sm50_field("FMnMx", "always", "ftz"), op.ftz);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Rro& op, InstructionBits* out) const {
  static_assert(sm50_value("Rro", "always", "op", "SinCos") == uint32_t(Sm50RroOp::SinCos) &&
                sm50_value("Rro", "always", "op", "Exp2") == uint32_t(Sm50RroOp::Exp2));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 1, Sm70Status::OutOfRange);
  w.b_slot(kRroForms, op.src);
  w.dst(sm50_field("Rro", "always", "dst: GPR").lo, op.dst);
  w.field(sm50_field("Rro", "always", "op"), static_cast<uint32_t>(op.op));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50MuFu& op, InstructionBits* out) const {
  static_assert(sm50_value("MuFu", "always", "op", "Cos") == uint32_t(Sm70MuFuOp::Cos) &&
                sm50_value("MuFu", "always", "op", "Rsq64H") == uint32_t(Sm70MuFuOp::Rsq64H) &&
                sm50_value("MuFu", "always", "op", "Sqrt if e.sm.sm >= 52") == uint32_t(Sm70MuFuOp::Sqrt) &&
                sm50_not_encodable("MuFu", "always", "op", "Tanh"));
  Writer w(generation_, op.guard);
  const uint32_t v = static_cast<uint32_t>(op.op);
  if (op.op == Sm70MuFuOp::Tanh || (op.op == Sm70MuFuOp::Sqrt && generation_.sm < 52)) [[unlikely]] {
    w.fail(Sm70Status::WrongGeneration);
  }
  w.require(v <= static_cast<uint32_t>(Sm70MuFuOp::Tanh), Sm70Status::OutOfRange);
  w.opcode(sm50_opcode("MuFu", "always"));
  w.dst(sm50_field("MuFu", "always", "dst: GPR").lo, op.dst);
  w.require(Writer::is_reg(op.src));
  w.src0(op.src, sm50_field("MuFu", "always", "src: neg"), sm50_field("MuFu", "always", "src: abs"));
  w.field(sm50_field("MuFu", "always", "op"), v);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50FSet& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  check_cmp(w, op.cmp, Sm70PredSetOp::And);
  // The table puts a constant-buffer source's negate at bit 6, inside the destination register (7:0), which is written after it: the
  // negate cannot be encoded (status file, Open gaps).
  static_assert(kFSetForms.cb_neg.lo == 6);
  if (op.src1.kind == Sm70Src::Kind::CBuf && op.src1.neg) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.b_slot(kFSetForms, op.src1);
  w.src0(op.src0, sm50_field("FSet", "always", "src0: neg"), sm50_field("FSet", "always", "src0: abs"));
  w.pred_src(sm50_field("FSet", "always", "True: predicate"), sm50_field("FSet", "always", "True: invert"), op.accum);
  w.field(sm50_field("FSet", "always", "set_float_cmp_op"), static_cast<uint32_t>(op.cmp));
  w.flag(sm50_field("FSet", "always", "true"), true);
  w.flag(sm50_field("FSet", "always", "ftz"), op.ftz);
  w.dst(sm50_field("FSet", "always", "dst: GPR").lo, op.dst);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50FSetP& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  check_cmp(w, op.cmp, op.set_op);
  w.b_slot(kFSetPForms, op.src1);
  w.pred_dst(sm50_field("FSetP", "always", "dst: predicate"), op.dst);
  w.pred_dst(sm50_field("FSetP", "always", "unused: predicate"), kSm70True);
  w.src0(op.src0, sm50_field("FSetP", "always", "src0: neg"), sm50_field("FSetP", "always", "src0: abs"));
  w.pred_src(sm50_field("FSetP", "always", "accum: predicate"), sm50_field("FSetP", "always", "accum: invert"), op.accum);
  w.field(sm50_field("FSetP", "always", "set_pred_set_op"), static_cast<uint32_t>(op.set_op));
  w.flag(sm50_field("FSetP", "always", "ftz"), op.ftz);
  w.field(sm50_field("FSetP", "always", "set_float_cmp_op"), static_cast<uint32_t>(op.cmp));
  return w.finish(out);
}

namespace {
// FSWZADD's per-lane operation: the row writes lane i at "29+2i:28+2i"; the lowest bit and the stride come from that text.
consteval BitRange swz_lane0() {
  const Sm70Row& row = sm50_row("FSwzAdd", "for each lane i = 0-3", "op:");
  const char* bits = row.bits;
  if (!sm70_detail::starts_with(bits, "29+2i:28+2i")) sm70_detail::lookup_failed();
  return BitRange{static_cast<uint8_t>(sm70_detail::number_at(bits + 6)), 2};
}
constexpr BitRange kSwzLane0 = swz_lane0();
static_assert(kSwzLane0.lo == 28);
static_assert(sm50_value("FSwzAdd", "for each lane i = 0-3", "op:", "SubLeft") == uint32_t(Sm50SwzOp::SubLeft) &&
              sm50_value("FSwzAdd", "for each lane i = 0-3", "op:", "MoveLeft") == uint32_t(Sm50SwzOp::MoveLeft));
}  // namespace

Sm50Status Sm50Encoder::encode(const Sm50FSwzAdd& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.opcode(sm50_opcode("FSwzAdd", "always"));
  w.dst(sm50_field("FSwzAdd", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("FSwzAdd", "always", "src0: GPR").lo, op.src0);
  w.gpr(sm50_field("FSwzAdd", "always", "src1: GPR").lo, op.src1);
  w.field(sm50_field("FSwzAdd", "always", "rnd_mode"), static_cast<uint32_t>(op.rnd));
  for (uint32_t lane = 0; lane < 4; ++lane) {
    w.require(static_cast<uint32_t>(op.ops[lane]) <= 3, Sm70Status::OutOfRange);
    w.at(kSwzLane0.lo + 2 * lane, kSwzLane0.width, static_cast<uint32_t>(op.ops[lane]) & 3);
  }
  w.flag(sm50_field("FSwzAdd", "always", "set_tex_ndv"), op.non_divergent);
  w.flag(sm50_field("FSwzAdd", "always", "ftz"), op.ftz);
  w.flag(sm50_field("FSwzAdd", "always", "false"), false);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50DAdd& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  w.b_slot(kDAddForms, op.src1);
  w.dst(sm50_field("DAdd", "always", "dst: GPR").lo, op.dst);
  w.src0(op.src0, sm50_field("DAdd", "always", "src0: neg"), sm50_field("DAdd", "always", "src0: abs"));
  w.field(sm50_field("DAdd", "always", "rounding"), static_cast<uint32_t>(op.rnd));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50DFma& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src2.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  three_sources(w, kDFma, op.src1, op.src2);
  w.dst(sm50_field("DFma", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("DFma", "always", "src0: GPR").lo, bare(op.src0));
  w.flag(sm50_field("DFma", "always", "fneg_fmul"), op.src0.neg != op.src1.neg);
  w.flag(sm50_field("DFma", "always", "fneg_src2"), op.src2.neg);
  w.field(sm50_field("DFma", "always", "rounding"), static_cast<uint32_t>(op.rnd));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50DMnMx& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.b_slot(kDMnMxForms, op.src1);
  w.src0(op.src0, sm50_field("DMnMx", "always", "src0: neg"), sm50_field("DMnMx", "always", "src0: abs"));
  w.dst(sm50_field("DMnMx", "always", "dst: GPR").lo, op.dst);
  w.pred_src(sm50_field("DMnMx", "always", "min: predicate"), sm50_field("DMnMx", "always", "min: invert"), op.min);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50DMul& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd), Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.b_slot(kDMulForms, bare(op.src1));
  w.dst(sm50_field("DMul", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("DMul", "always", "src0: GPR").lo, bare(op.src0));
  w.field(sm50_field("DMul", "always", "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm50_field("DMul", "always", "fneg"), op.src0.neg != op.src1.neg);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50DSetP& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  check_cmp(w, op.cmp, op.set_op);
  w.b_slot(kDSetPForms, op.src1);
  w.pred_dst(sm50_field("DSetP", "always", "dst: predicate"), op.dst);
  w.pred_dst(sm50_field("DSetP", "always", "unused: predicate"), kSm70True);
  w.pred_src(sm50_field("DSetP", "always", "accum: predicate"), sm50_field("DSetP", "always", "accum: invert"), op.accum);
  w.field(sm50_field("DSetP", "always", "set_pred_set_op"), static_cast<uint32_t>(op.set_op));
  w.field(sm50_field("DSetP", "always", "set_float_cmp_op"), static_cast<uint32_t>(op.cmp));
  w.src0(op.src0, sm50_field("DSetP", "always", "src0: neg"), sm50_field("DSetP", "always", "src0: abs"));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Bfe& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  // The immediate range is written as "imm32 & 0xffff": a value with higher bits would lose them.
  if (op.range.kind == Sm70Src::Kind::Imm32 && op.range.imm > 0xffff) [[unlikely]] w.fail(Sm70Status::OutOfRange);
  w.b_slot(kBfeForms, op.range);
  if (op.is_signed) w.flag(sm50_field("Bfe", "if signed", "true"), true);
  if (op.reverse) w.flag(sm50_field("Bfe", "if reverse", "true"), true);
  w.require(Writer::no_modifiers(op.base), Sm70Status::BadModifier);
  w.gpr(sm50_field("Bfe", "always", "base").lo, op.base);
  w.dst(sm50_field("Bfe", "always", "dst: GPR").lo, op.dst);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Flo& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(!op.src.abs, Sm70Status::BadModifier);
  w.b_slot(kFloForms, bare(op.src));
  w.dst(sm50_field("Flo", "always", "dst: GPR").lo, op.dst);
  w.flag(sm50_field("Flo", "always", "src.not"), op.src.neg);
  w.flag(sm50_field("Flo", "always", "signed"), op.is_signed);
  w.flag(sm50_field("Flo", "always", "return_shift_amount"), op.return_shift_amount);
  w.flag(sm50_field("Flo", "always", "false"), false);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50IAdd2& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (op.src0.abs || op.src1.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  const bool imm32 = op.src1.kind == Sm70Src::Kind::Imm32 && !sm50_int_imm_fits(op.src1.imm);
  if (op.extended) {
    if (imm32) {
      if (op.src1.neg) [[unlikely]] w.fail(Sm70Status::BadModifier);
      w.opcode(sm50_opcode("IAdd2X", kIAddI32));
      w.dst(sm50_field("IAdd2X", kIAddI32, "dst: GPR").lo, op.dst);
      w.src0(op.src0, sm50_field("IAdd2X", kIAddI32, "src0: bitwise not"), BitRange{});
      w.field(sm50_field("IAdd2X", kIAddI32, "32-bit immediate"), op.src1.imm);
      w.flag(sm50_field("IAdd2X", kIAddI32, "carry_out"), op.carry_out);
      w.flag(sm50_field("IAdd2X", kIAddI32, "true"), true);
      return w.finish(out);
    }
    w.b_slot(kIAdd2XForms, op.src1);
    w.dst(sm50_field("IAdd2X", "otherwise", "dst: GPR").lo, op.dst);
    w.src0(op.src0, sm50_field("IAdd2X", "otherwise", "src0: bitwise not"), BitRange{});
    w.flag(sm50_field("IAdd2X", "otherwise", "true"), true);
    w.flag(sm50_field("IAdd2X", "otherwise", "carry_out"), op.carry_out);
    return w.finish(out);
  }
  if (imm32) {
    if (op.src1.neg) [[unlikely]] w.fail(Sm70Status::BadModifier);
    w.opcode(sm50_opcode("IAdd2", kIAddI32));
    w.dst(sm50_field("IAdd2", kIAddI32, "dst: GPR").lo, op.dst);
    w.src0(op.src0, sm50_field("IAdd2", kIAddI32, "src0: integer negate"), BitRange{});
    w.field(sm50_field("IAdd2", kIAddI32, "32-bit immediate"), op.src1.imm);
    w.flag(sm50_field("IAdd2", kIAddI32, "carry_out"), op.carry_out);
    w.flag(sm50_field("IAdd2", kIAddI32, "false"), false);
    return w.finish(out);
  }
  w.b_slot(kIAdd2Forms, op.src1);
  w.dst(sm50_field("IAdd2", "otherwise", "dst: GPR").lo, op.dst);
  w.src0(op.src0, sm50_field("IAdd2", "otherwise", "src0: integer negate"), BitRange{});
  w.flag(sm50_field("IAdd2", "otherwise", "false"), false);
  w.flag(sm50_field("IAdd2", "otherwise", "carry_out"), op.carry_out);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50IMad& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (op.src0.abs || op.src1.abs || op.src2.abs || op.src0.swizzle != Sm70Swizzle::None) [[unlikely]] w.fail(Sm70Status::BadModifier);
  three_sources(w, kIMad, op.src1, op.src2);
  w.dst(sm50_field("IMad", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("IMad", "always", "src0: GPR").lo, bare(op.src0));
  // The table writes `signed` twice (bits 48 and 53: both sources' signedness).
  w.flag(sm50_field_at("IMad", "always", "48", "signed"), op.is_signed);
  w.flag(sm50_field_at("IMad", "always", "53", "signed"), op.is_signed);
  w.flag(sm50_field("IMad", "always", "ineg_imul"), op.src0.neg != op.src1.neg);
  w.flag(sm50_field("IMad", "always", "ineg_src2"), op.src2.neg);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50IMul& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(Writer::no_modifiers(op.src0) && Writer::no_modifiers(op.src1), Sm70Status::BadModifier);
  w.dst(sm50_field("IMul", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("IMul", "always", "src0: GPR").lo, op.src0);
  if (op.src1.kind == Sm70Src::Kind::Imm32 && !sm50_int_imm_fits(op.src1.imm)) {
    w.opcode(sm50_opcode("IMul", kIMulI32));
    w.field(sm50_field("IMul", kIMulI32, "32-bit immediate"), op.src1.imm);
    w.flag(sm50_field("IMul", kIMulI32, "high"), op.high);
    w.flag(sm50_field("IMul", kIMulI32, "signed[0]"), op.src0_signed);
    w.flag(sm50_field("IMul", kIMulI32, "signed[1]"), op.src1_signed);
    return w.finish(out);
  }
  w.b_slot(kIMulForms, op.src1);
  w.flag(sm50_field("IMul", "otherwise", "high"), op.high);
  w.flag(sm50_field("IMul", "otherwise", "signed[0]"), op.src0_signed);
  w.flag(sm50_field("IMul", "otherwise", "signed[1]"), op.src1_signed);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50IMnMx& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(Writer::no_modifiers(op.src0), Sm70Status::BadModifier);
  w.b_slot(kIMnMxForms, op.src1);
  w.dst(sm50_field("IMnMx", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("IMnMx", "always", "src0: GPR").lo, op.src0);
  w.pred_src(sm50_field("IMnMx", "always", "min: predicate"), sm50_field("IMnMx", "always", "min: invert"), op.min);
  w.flag(sm50_field("IMnMx", "always", "false"), false);
  w.flag(sm50_field("IMnMx", "always", "cmp_type"), op.is_signed);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50ISetP& op, InstructionBits* out) const {
  static_assert(sm50_value("ISetP", "always", "cmp_type", "I32") == 1 && sm50_value("ISetP", "always", "cmp_type", "U32") == 0);
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.cmp) <= 7 && valid_set_op(op.set_op), Sm70Status::OutOfRange);
  w.require(Writer::no_modifiers(op.src0), Sm70Status::BadModifier);
  w.b_slot(kISetPForms, op.src1);
  w.pred_dst(sm50_field("ISetP", "always", "unused: predicate"), kSm70True);
  w.pred_dst(sm50_field("ISetP", "always", "dst: predicate"), op.dst);
  w.gpr(sm50_field("ISetP", "always", "src0: GPR").lo, op.src0);
  w.pred_src(sm50_field("ISetP", "always", "accum: predicate"), sm50_field("ISetP", "always", "accum: invert"), op.accum);
  w.flag(sm50_field("ISetP", "always", "ex"), op.ex);
  w.field(sm50_field("ISetP", "always", "set_pred_set_op"), static_cast<uint32_t>(op.set_op));
  w.flag(sm50_field("ISetP", "always", "cmp_type"), op.is_signed);
  w.field(sm50_field("ISetP", "always", "set_int_cmp_op"), static_cast<uint32_t>(op.cmp));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Lop2& op, InstructionBits* out) const {
  static_assert(sm50_value("Lop2", "otherwise", "op:", "And") == uint32_t(Sm50LogicOp::And) &&
                sm50_value("Lop2", "otherwise", "op:", "Xor") == uint32_t(Sm50LogicOp::Xor) &&
                sm50_value("Lop2", "otherwise", "op:", "PassB") == uint32_t(Sm50LogicOp::PassB));
  static_assert(sm50_value("Lop2", kLopI32, "op:", "Or") == uint32_t(Sm50LogicOp::Or) && sm50_not_encodable("Lop2", kLopI32, "op:", "PassB"));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 3, Sm70Status::OutOfRange);
  if (op.src0.abs || op.src1.abs) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (op.src1.kind == Sm70Src::Kind::Imm32 && !sm50_int_imm_fits(op.src1.imm)) {
    if (op.op == Sm50LogicOp::PassB) [[unlikely]] w.fail(Sm70Status::BadOperand);
    w.opcode(sm50_opcode("Lop2", kLopI32));
    w.dst(sm50_field("Lop2", kLopI32, "dst: GPR").lo, op.dst);
    w.src0(op.src0, sm50_field("Lop2", kLopI32, "src0: bitwise not"), BitRange{});
    w.field(sm50_field("Lop2", kLopI32, "32-bit immediate"), op.src1.imm);
    w.field(sm50_field("Lop2", kLopI32, "op:"), static_cast<uint32_t>(op.op) & 3);
    w.flag(sm50_field("Lop2", kLopI32, "src1.not"), op.src1.neg);
    return w.finish(out);
  }
  w.b_slot(kLop2Forms, op.src1);
  w.dst(sm50_field("Lop2", "otherwise", "dst: GPR").lo, op.dst);
  w.src0(op.src0, sm50_field("Lop2", "otherwise", "src0: bitwise not"), BitRange{});
  w.field(sm50_field("Lop2", "otherwise", "op:"), static_cast<uint32_t>(op.op));
  w.pred_dst(sm50_field("Lop2", "otherwise", "unused: predicate"), kSm70True);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50PopC& op, InstructionBits* out) const {
  // The not bit is at 40 in every form (written "src: bitwise not" for the register and constant forms, "src.not" for the immediate).
  constexpr BitRange kNot = sm50_field("PopC", "src is GPR or RZ", "src: bitwise not");
  static_assert(sm50_field("PopC", "src is immediate", "src.not").lo == kNot.lo &&
                sm50_field("PopC", "src is c[] constant", "src: bitwise not").lo == kNot.lo);
  Writer w(generation_, op.guard);
  w.require(!op.src.abs, Sm70Status::BadModifier);
  w.b_slot(kPopCForms, bare(op.src));
  w.flag(kNot, op.src.neg);
  w.dst(sm50_field("PopC", "always", "dst: GPR").lo, op.dst);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Shf& op, InstructionBits* out) const {
  static_assert(sm50_value("Shf", "always", "data_type", "I32") == 0 && sm50_value("Shf", "always", "data_type", "U32") == 0 &&
                sm50_value("Shf", "always", "data_type", "U64") == 2 && sm50_value("Shf", "always", "data_type", "I64") == 3);
  Writer w(generation_, op.guard);
  uint32_t type = 0;
  switch (op.type) {
    case Sm70ShfType::I32:
    case Sm70ShfType::U32: type = 0; break;
    case Sm70ShfType::U64: type = 2; break;
    case Sm70ShfType::I64: type = 3; break;
    default: w.fail(Sm70Status::OutOfRange); break;
  }
  w.require(Writer::no_modifiers(op.low) && Writer::no_modifiers(op.high), Sm70Status::BadModifier);
  w.b_slot(op.right ? kShfRight : kShfLeft, op.shift);
  w.field(sm50_field("Shf", "always", "data_type"), type);
  w.dst(sm50_field("Shf", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("Shf", "always", "low").lo, op.low);
  w.gpr(sm50_field("Shf", "always", "high").lo, op.high);
  w.flag(sm50_field_at("Shf", "always", "47", "false"), false);
  w.flag(sm50_field("Shf", "always", "dst_high && right"), op.dst_high && op.right);
  w.flag(sm50_field_at("Shf", "always", "49", "false"), false);
  w.flag(sm50_field("Shf", "always", "wrap"), op.wrap);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Shl& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(Writer::no_modifiers(op.src), Sm70Status::BadModifier);
  w.b_slot(kShlForms, op.shift);
  w.dst(sm50_field("Shl", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("Shl", "always", "src: GPR").lo, op.src);
  w.flag(sm50_field("Shl", "always", "wrap"), op.wrap);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Shr& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(Writer::no_modifiers(op.src), Sm70Status::BadModifier);
  w.b_slot(kShrForms, op.shift);
  w.dst(sm50_field("Shr", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("Shr", "always", "src: GPR").lo, op.src);
  w.flag(sm50_field("Shr", "always", "wrap"), op.wrap);
  w.flag(sm50_field("Shr", "always", "signed"), op.is_signed);
  return w.finish(out);
}

// --- conversions and moves ---------------------------------------------------------------------------------------------------------------

Sm50Status Sm50Encoder::encode(const Sm50F2F& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd) && valid_float_type(op.dst_type) && valid_float_type(op.src_type), Sm70Status::OutOfRange);
  f16_half(w, sm50_field("F2F", "always", "src.src_swizzle == Yy"), op.src, op.src_type);
  Sm70Src src = op.src;
  src.swizzle = Sm70Swizzle::None;
  w.b_slot(kF2FForms, src);
  w.field(sm50_field("F2F", "always", "(dst_type"), static_cast<uint32_t>(op.dst_type));
  w.field(sm50_field("F2F", "always", "(src_type"), static_cast<uint32_t>(op.src_type));
  w.field(sm50_field("F2F", "always", "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm50_field("F2F", "always", "integer_rnd"), op.integer_rnd);
  w.flag(sm50_field("F2F", "always", "ftz"), op.ftz);
  w.flag(sm50_field("F2F", "always", "false"), false);
  w.dst(sm50_field("F2F", "always", "dst: GPR").lo, op.dst);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50F2I& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd) && valid_int_type(op.dst_type) && valid_float_type(op.src_type), Sm70Status::OutOfRange);
  f16_half(w, sm50_field("F2I", "always", "src.src_swizzle == Yy"), op.src, op.src_type);
  Sm70Src src = op.src;
  src.swizzle = Sm70Swizzle::None;
  w.b_slot(kF2IForms, src);
  w.dst(sm50_field("F2I", "always", "dst: GPR").lo, op.dst);
  w.field(sm50_field("F2I", "always", "(dst_type"), int_size_log2(op.dst_type));
  w.field(sm50_field("F2I", "always", "(src_type"), static_cast<uint32_t>(op.src_type));
  w.flag(sm50_field("F2I", "always", "dst_type.is_signed()"), int_signed(op.dst_type));
  w.field(sm50_field("F2I", "always", "rounding"), static_cast<uint32_t>(op.rnd));
  w.flag(sm50_field("F2I", "always", "ftz"), op.ftz);
  w.flag(sm50_field("F2I", "always", "false"), false);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50I2F& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_rounding(op.rnd) && valid_int_type(op.src_type) && valid_float_type(op.dst_type), Sm70Status::OutOfRange);
  w.b_slot(kI2FForms, op.src);
  w.dst(sm50_field("I2F", "always", "dst: GPR").lo, op.dst);
  w.field(sm50_field("I2F", "always", "(dst_type"), static_cast<uint32_t>(op.dst_type));
  w.field(sm50_field("I2F", "always", "(src_type"), int_size_log2(op.src_type));
  w.flag(sm50_field("I2F", "always", "src_type.is_signed()"), int_signed(op.src_type));
  w.field(sm50_field("I2F", "always", "rounding"), static_cast<uint32_t>(op.rnd));
  w.field(sm50_field("I2F", "always", "0"), 0);
  w.flag(sm50_field("I2F", "always", "false"), false);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50I2I& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_int_type(op.src_type) && valid_int_type(op.dst_type), Sm70Status::OutOfRange);
  w.b_slot(kI2IForms, op.src);
  w.dst(sm50_field("I2I", "always", "dst: GPR").lo, op.dst);
  w.field(sm50_field("I2I", "always", "(dst_type"), int_size_log2(op.dst_type));
  w.field(sm50_field("I2I", "always", "(src_type"), int_size_log2(op.src_type));
  w.flag(sm50_field("I2I", "always", "dst_type.is_signed()"), int_signed(op.dst_type));
  w.flag(sm50_field("I2I", "always", "src_type.is_signed()"), int_signed(op.src_type));
  w.field(sm50_field("I2I", "always", "0"), 0);
  w.flag(sm50_field("I2I", "always", "neg"), op.neg);
  w.flag(sm50_field("I2I", "always", "false"), false);
  w.flag(sm50_field("I2I", "always", "abs"), op.abs);
  w.flag(sm50_field("I2I", "always", "saturate"), op.saturate);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Mov& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(op.quad_lanes <= 0xf, Sm70Status::OutOfRange);
  w.dst(sm50_field("Mov", "always", "dst: GPR").lo, op.dst);
  if (op.src.kind == Sm70Src::Kind::Imm32) {
    // Every immediate takes the 32-bit form, with the lane mask at 15:12.
    w.require(Writer::no_modifiers(op.src), Sm70Status::BadModifier);
    w.opcode(sm50_opcode("Mov", "src is immediate"));
    w.field(sm50_field("Mov", "src is immediate", "32-bit immediate"), op.src.imm);
    w.field(sm50_field("Mov", "src is immediate", "quad_lanes"), op.quad_lanes);
    return w.finish(out);
  }
  w.b_slot(kMovForms, op.src);
  static_assert(sm50_field("Mov", "src is GPR or RZ", "quad_lanes").lo == sm50_field("Mov", "src is c[] constant", "quad_lanes").lo);
  w.field(sm50_field("Mov", "src is GPR or RZ", "quad_lanes"), op.quad_lanes);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Prmt& op, InstructionBits* out) const {
  static_assert(sm50_value("Prmt", "always", "mode", "Index") == uint32_t(Sm50PrmtMode::Index) &&
                sm50_value("Prmt", "always", "mode", "EdgeClampRight") == uint32_t(Sm50PrmtMode::EdgeClampRight) &&
                sm50_value("Prmt", "always", "mode", "Replicate16") == uint32_t(Sm50PrmtMode::Replicate16));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.mode) <= 6, Sm70Status::OutOfRange);
  w.require(Writer::no_modifiers(op.src0) && Writer::no_modifiers(op.src1), Sm70Status::BadModifier);
  w.b_slot(kPrmtForms, op.sel);
  w.dst(sm50_field("Prmt", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("Prmt", "always", "src0: GPR").lo, op.src0);
  w.gpr(sm50_field("Prmt", "always", "src1: GPR").lo, op.src1);
  w.field(sm50_field("Prmt", "always", "mode"), static_cast<uint32_t>(op.mode));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Sel& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(Writer::no_modifiers(op.src0), Sm70Status::BadModifier);
  w.b_slot(kSelForms, op.src1);
  w.dst(sm50_field("Sel", "always", "dst: GPR").lo, op.dst);
  w.gpr(sm50_field("Sel", "always", "src0: GPR").lo, op.src0);
  w.pred_src(sm50_field("Sel", "always", "cond: predicate"), sm50_field("Sel", "always", "cond: invert"), op.cond);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Shfl& op, InstructionBits* out) const {
  static_assert(sm50_value("Shfl", "always", "op", "Up") == uint32_t(Sm50ShflOp::Up) &&
                sm50_value("Shfl", "always", "op", "Bfly") == uint32_t(Sm50ShflOp::Bfly));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.op) <= 3, Sm70Status::OutOfRange);
  w.require(Writer::no_modifiers(op.src) && Writer::no_modifiers(op.lane) && Writer::no_modifiers(op.c), Sm70Status::BadModifier);
  w.opcode(sm50_opcode("Shfl", "always"));
  w.dst(sm50_field("Shfl", "always", "dst: GPR").lo, op.dst);
  w.pred_dst(sm50_field("Shfl", "always", "in_bounds"), op.in_bounds);
  w.gpr(sm50_field("Shfl", "always", "src: GPR").lo, op.src);
  if (op.lane.kind == Sm70Src::Kind::Imm32) {
    w.flag(sm50_field("Shfl", "lane is immediate", "true"), true);
    w.field(sm50_field("Shfl", "lane is immediate", "imm32"), op.lane.imm);
  } else {
    w.flag(sm50_field("Shfl", "lane is GPR or RZ", "false"), false);
    w.gpr(sm50_field("Shfl", "lane is GPR or RZ", "lane: GPR").lo, op.lane);
  }
  if (op.c.kind == Sm70Src::Kind::Imm32) {
    w.flag(sm50_field("Shfl", "c is immediate", "true"), true);
    w.field(sm50_field("Shfl", "c is immediate", "imm32"), op.c.imm);
  } else {
    w.flag(sm50_field("Shfl", "c is GPR or RZ", "false"), false);
    w.gpr(sm50_field("Shfl", "c is GPR or RZ", "c: GPR").lo, op.c);
  }
  w.field(sm50_field("Shfl", "always", "op"), static_cast<uint32_t>(op.op));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50PSetP& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.require(valid_set_op(op.op0) && valid_set_op(op.op1), Sm70Status::OutOfRange);
  w.opcode(sm50_opcode("PSetP", "always"));
  w.pred_dst(sm50_field("PSetP", "always", "dst0"), op.dst0);
  w.pred_dst(sm50_field("PSetP", "always", "dst1"), op.dst1);
  w.pred_src(sm50_field("PSetP", "always", "src0: predicate"), sm50_field("PSetP", "always", "src0: invert"), op.src0);
  w.pred_src(sm50_field("PSetP", "always", "src1: predicate"), sm50_field("PSetP", "always", "src1: invert"), op.src1);
  w.pred_src(sm50_field("PSetP", "always", "src2: predicate"), sm50_field("PSetP", "always", "src2: invert"), op.src2);
  w.field(sm50_field("PSetP", "always", "set_pred_set_op: ops[0]"), static_cast<uint32_t>(op.op0));
  w.field(sm50_field("PSetP", "always", "set_pred_set_op: ops[1]"), static_cast<uint32_t>(op.op1));
  return w.finish(out);
}

}  // namespace hardware::nv_isa
