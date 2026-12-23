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

// Internal to the SM 3.2 encoder: one 64-bit instruction being written, the operand checks, and the ALU operand forms of ShaderIsa.md 6.3
// (register 30:23, 19-bit immediate 41:23 with its sign at 59, constant buffer 41:23, source 2 49:42, operand order 63:62). The first
// failure is kept and nothing reaches the caller's instruction unless every field was written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Table.hpp"

namespace hardware::nv_isa::sm32_writer {

inline constexpr uint32_t kGuard = 18, kGuardNot = 21;   // 5.2
inline constexpr uint32_t kOpcode = 52, kOpcodeBits = 12, kForm = 0, kFormBits = 2, kOrder = 62;
inline constexpr uint32_t kDst = 2, kSrc0 = 10, kSrc1 = 23, kSrc2 = 42;
inline constexpr uint32_t kImm = 23, kImmBits = 19, kImmSign = 59, kLimm = 23;
inline constexpr uint32_t kCbOffset = 23, kCbOffsetBits = 14, kCbIndex = 37, kCbIndexBits = 5;
inline constexpr uint8_t kRz = 255;
// The form selector of the ALU forms (6.3, codegen Form_21): 1 for the immediate form, 2 for the register and constant-buffer forms; and
// the operand order of the latter.
inline constexpr uint32_t kFormImm = 1, kFormReg = 2;
inline constexpr uint32_t kOrderRcr = 1, kOrderRrc = 2, kOrderRrr = 3;

class Writer {
 public:
  Writer(const Generation& generation, Sm70Pred guard) : files_(register_files(generation)), bits_(64) {
    if (generation.encoder != Encoder::Sm32) [[unlikely]] {
      fail(Sm70Status::WrongGeneration);
      return;
    }
    pred_src(BitRange{kGuard, 3}, BitRange{kGuardNot, 1}, guard);
  }

  bool good() const { return status_ == Sm70Status::Ok; }
  void fail(Sm70Status status) {
    if (status_ == Sm70Status::Ok) status_ = status;
  }
  bool require(bool condition, Sm70Status otherwise = Sm70Status::BadOperand) {
    if (!condition) [[unlikely]] fail(otherwise);
    return good();
  }

  void at(uint32_t lo, uint32_t width, uint64_t value) {
    if (!opcode_written_ && lo + width > kOpcode) high_written_ = true;
    if (!bits_.set(lo, width, value)) [[unlikely]] fail(Sm70Status::OutOfRange);
  }
  void field(BitRange range, uint64_t value) { at(range.lo, range.width, value); }
  void flag(BitRange range, bool value) { at(range.lo, range.width, value ? 1 : 0); }
  // A two's-complement value that must fit the field.
  void signed_field(BitRange range, int64_t value) {
    if (!opcode_written_ && range.lo + range.width > kOpcode) high_written_ = true;
    if (!bits_.set_signed(range.lo, range.width, value)) [[unlikely]] fail(Sm70Status::OutOfRange);
  }
  // The opcode (63:52) and the form selector (1:0), written before any field in 63:52: NAK writes the opcode first and lets later fields
  // override its bits (the 32-bit immediate at 54:23, the comparison at 54:51, flags at 52-60).
  void opcode(uint32_t value, uint32_t form) {
    if (opcode_written_ || high_written_ || value > 0xfff || form > 3) [[unlikely]] return fail(Sm70Status::OutOfRange);
    at(kOpcode, kOpcodeBits, value);
    at(kForm, kFormBits, form);
    opcode_written_ = true;
  }
  // A modifier the form may not have: refused when set and the row is missing, written (when set) otherwise.
  void modifier(BitRange range, bool value) {
    if (!value) return;
    if (range.width == 0) [[unlikely]] return fail(Sm70Status::BadModifier);
    at(range.lo, range.width, 1);
  }

  static bool is_reg(const Sm70Src& s) { return s.kind == Sm70Src::Kind::Gpr || s.kind == Sm70Src::Kind::Zero; }
  static bool no_modifiers(const Sm70Src& s) { return !s.neg && !s.abs && s.swizzle == Sm70Swizzle::None; }

  // A GPR source without modifiers (the caller writes them): a GPR or RZ.
  void gpr(uint32_t lo, const Sm70Src& s) {
    if (s.kind == Sm70Src::Kind::Zero) return at(lo, 8, kRz);
    if (s.kind != Sm70Src::Kind::Gpr) [[unlikely]] return fail(Sm70Status::BadOperand);
    if (s.reg >= files_.gprs) [[unlikely]] return fail(Sm70Status::BadRegister);
    at(lo, 8, s.reg);
  }
  void dst(uint32_t lo, const Sm70Dst& d) {
    if (d.none) return at(lo, 8, kRz);
    if (d.reg >= files_.gprs) [[unlikely]] return fail(Sm70Status::BadRegister);
    at(lo, 8, d.reg);
  }
  // A vector of `count` consecutive registers (64- and 128-bit values, texture results): the first aligned to the count (5.1), all inside
  // the register file. RZ stands for the whole vector.
  bool vector_ok(uint8_t reg, uint32_t count) {
    const uint32_t align = register_alignment(count);
    if (align == 0 || reg % align != 0 || reg + count > files_.gprs) [[unlikely]] {
      fail(Sm70Status::BadRegister);
      return false;
    }
    return true;
  }
  void gpr_vec(uint32_t lo, const Sm70Src& s, uint32_t count) {
    if (s.kind == Sm70Src::Kind::Gpr && !vector_ok(s.reg, count)) [[unlikely]] return;
    gpr(lo, s);
  }
  void dst_vec(uint32_t lo, const Sm70Dst& d, uint32_t count) {
    if (!d.none && !vector_ok(d.reg, count)) [[unlikely]] return;
    dst(lo, d);
  }
  void pred_src(BitRange index, BitRange invert, const Sm70Pred& p) {
    if (p.index > kSm70True) [[unlikely]] return fail(Sm70Status::BadRegister);
    field(index, p.index);
    flag(invert, p.invert);
  }
  void pred_dst(BitRange range, uint8_t index) {
    if (index > kSm70True) [[unlikely]] return fail(Sm70Status::BadRegister);
    field(range, index);
  }
  // Source 0 (17:10), always a register, with the operation's neg / abs bits (width 0: not encodable).
  void src0(const Sm70Src& s, BitRange neg, BitRange abs) {
    if (s.swizzle != Sm70Swizzle::None) [[unlikely]] return fail(Sm70Status::BadModifier);
    gpr(kSrc0, s);
    modifier(neg, s.neg);
    modifier(abs, s.abs);
  }

  // A constant-buffer word at 41:23: offset / 4 in 36:23, the buffer in 41:37.
  void cbuf(const Sm70Src& s) {
    if ((s.cb_offset & 3) != 0 || s.cb_index >= (1u << kCbIndexBits)) [[unlikely]] return fail(Sm70Status::OutOfRange);
    at(kCbOffset, kCbOffsetBits, s.cb_offset >> 2);
    at(kCbIndex, kCbIndexBits, s.cb_index);
  }
  // A 19-bit immediate at 41:23 with its sign at 59: a float keeps bits 31:12, an integer must sign-extend from 20 bits.
  void imm20(const Sm70Src& s, bool float_imm) {
    if (s.neg || s.abs || s.swizzle != Sm70Swizzle::None) [[unlikely]] return fail(Sm70Status::BadModifier);
    if (float_imm ? !sm50_float_imm_fits(s.imm) : !sm50_int_imm_fits(s.imm)) [[unlikely]] return fail(Sm70Status::OutOfRange);
    at(kImm, kImmBits, float_imm ? (s.imm >> 12) & 0x7ffff : s.imm & 0x7ffff);
    at(kImmSign, 1, float_imm ? s.imm >> 31 : (s.imm >> 19) & 1);
  }

  // The ALU operand forms: the opcode of the form, the operand order, source 1 and source 2 (none: nullptr). Modifiers of sources 1 and 2
  // are the caller's flags (an immediate takes none: the caller folds them into the value).
  void alu(const Sm32AluForm& f, const Sm70Src& src1, const Sm70Src* src2) {
    if (!good()) return;
    if ((src2 != nullptr) != f.has_src2) [[unlikely]] return fail(Sm70Status::BadOperand);
    if (src1.swizzle != Sm70Swizzle::None || (src2 != nullptr && src2->swizzle != Sm70Swizzle::None)) [[unlikely]] {
      return fail(Sm70Status::BadModifier);
    }
    const bool src2_cb = src2 != nullptr && src2->kind == Sm70Src::Kind::CBuf;
    if (src2 != nullptr && !src2_cb && !is_reg(*src2)) [[unlikely]] return fail(Sm70Status::BadOperand);
    switch (src1.kind) {
      case Sm70Src::Kind::Gpr:
      case Sm70Src::Kind::Zero:
        opcode(f.reg, kFormReg);
        if (src2_cb) {
          at(kOrder, 2, kOrderRrc);
          cbuf(*src2);
          gpr(kSrc2, src1);
          return;
        }
        at(kOrder, 2, kOrderRrr);
        gpr(kSrc1, src1);
        if (src2 != nullptr) gpr(kSrc2, *src2);
        return;
      case Sm70Src::Kind::Imm32:
        if (src2_cb) [[unlikely]] return fail(Sm70Status::BadOperand);   // no reg / imm / c[] form
        opcode(f.imm, kFormImm);
        imm20(src1, f.float_imm);
        if (src2 != nullptr) gpr(kSrc2, *src2);
        return;
      case Sm70Src::Kind::CBuf:
        if (src2_cb) [[unlikely]] return fail(Sm70Status::BadOperand);   // one constant-buffer source at most
        opcode(f.reg, kFormReg);
        at(kOrder, 2, kOrderRcr);
        cbuf(src1);
        if (src2 != nullptr) gpr(kSrc2, *src2);
        return;
      case Sm70Src::Kind::Unused:
      case Sm70Src::Kind::UGpr:
      case Sm70Src::Kind::BindlessCBuf:
        break;
    }
    fail(Sm70Status::BadOperand);
  }

  // A single-form operation with a register (30:23) or constant-buffer (41:23) source: the opcodes already hold the operand order.
  void reg_or_cbuf(uint32_t reg_opcode, uint32_t cb_opcode, uint32_t form, const Sm70Src& s) {
    if (!good()) return;
    if (s.swizzle != Sm70Swizzle::None) [[unlikely]] return fail(Sm70Status::BadModifier);
    if (is_reg(s)) {
      opcode(reg_opcode, form);
      gpr(kSrc1, s);
      return;
    }
    if (s.kind != Sm70Src::Kind::CBuf) [[unlikely]] return fail(Sm70Status::BadOperand);
    opcode(cb_opcode, form);
    cbuf(s);
  }

  Sm70Status status() const { return status_; }
  [[nodiscard]] Sm70Status finish(InstructionBits* out) {
    if (good() && !bits_.ok()) [[unlikely]] fail(Sm70Status::OutOfRange);
    if (good() && !opcode_written_) [[unlikely]] fail(Sm70Status::BadOperand);
    if (good()) *out = bits_;
    return status_;
  }

 private:
  RegisterFiles files_;
  InstructionBits bits_;
  bool opcode_written_ = false, high_written_ = false;
  Sm70Status status_ = Sm70Status::Ok;
};

// The register / c[] opcodes leave 63:62 to the operand order.
consteval Sm32AluForm alu_form(const char* instruction, const char* condition) {
  const Sm32AluForm f = sm32_alu_form(instruction, condition);
  if (f.reg >= 0x400 || f.imm == 0) sm70_detail::lookup_failed();
  return f;
}

}  // namespace hardware::nv_isa::sm32_writer
