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

// Internal to the SM 2.x / 3.0 encoder: one 64-bit instruction being written, the operand checks, and the operand forms of ShaderIsa.md 6.2
// (unit 2:0, opcode 63:58, destination 19:14, source 0 25:20, source 1 31:26 with its kind at 47:46, source 2 54:49). The first failure is
// kept and nothing reaches the caller's instruction unless every field was written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Table.hpp"

namespace hardware::nv_isa::sm20_writer {

inline constexpr uint32_t kGuard = 10, kGuardNot = 13;   // 5.2
inline constexpr uint32_t kUnit = 0, kUnitBits = 3, kOpcode = 58, kOpcodeBits = 6;
inline constexpr uint32_t kDst = 14, kSrc0 = 20, kSrc1 = 26, kSrc2 = 49, kRegBits = 6;
inline constexpr uint32_t kKind = 46, kKindBits = 2;
inline constexpr uint32_t kKindReg = 0, kKindCb = 1, kKindCbSrc2 = 2, kKindImm = 3;   // 6.2: source-1 kinds
inline constexpr uint32_t kImm = 26, kImmBits = 19, kImmSign = 45, kLimm = 26, kLimmBits = 32;
inline constexpr uint32_t kCbOffset = 26, kCbOffsetBits = 16, kCbIndex = 42, kCbIndexBits = 4;
inline constexpr uint8_t kRz = 63;

// The source-1 slot of a form-A row is source 1 at 31:26 (and source 2 at 54:49); the 6.2 layout the writer assumes, checked against a row.
static_assert(sm20_field("MuFu", "always", "dst: GPR").lo == kDst && sm20_field("MuFu", "always", "src: GPR").lo == kSrc0 &&
              sm20_field("FSwz", "always", "src1: GPR").lo == kSrc1 && sm20_field("Atom", "if let CmpExch(cmp_src) = atom_op", "data: GPR").lo == kSrc2);

class Writer {
 public:
  Writer(const Generation& generation, Sm70Pred guard) : files_(register_files(generation)), bits_(64) {
    if (generation.encoder != Encoder::Sm20) [[unlikely]] {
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
  // A predicate split over two fields (9:8 and 58: the low two bits, then bit 2).
  void pred_dst2(BitRange low, BitRange high, uint8_t index) {
    if (index > kSm70True || low.width != 2 || high.width != 1) [[unlikely]] return fail(Sm70Status::BadRegister);
    field(low, index & 3);
    field(high, index >> 2);
  }
  // The unit (2:0) and opcode (63:58), written before any field in 63:58: NAK writes the opcode first and lets later fields override its
  // bits (the carry-out at 58, the 64-bit address flag at 58, the split predicates at 58).
  void opcode(Sm20Unit unit, uint32_t value) {
    if (opcode_written_ || high_written_ || value > 0x3f) [[unlikely]] return fail(Sm70Status::OutOfRange);
    at(kUnit, kUnitBits, static_cast<uint32_t>(unit));
    at(kOpcode, kOpcodeBits, value);
    opcode_written_ = true;
  }

  static bool is_reg(const Sm70Src& s) { return s.kind == Sm70Src::Kind::Gpr || s.kind == Sm70Src::Kind::Zero; }
  static bool no_modifiers(const Sm70Src& s) { return !s.neg && !s.abs && s.swizzle == Sm70Swizzle::None; }
  static Sm70Src bare(const Sm70Src& s) {
    Sm70Src b = s;
    b.neg = false;
    b.abs = false;
    return b;
  }

  // A GPR source without modifiers (the caller writes them): a GPR or RZ.
  void gpr(uint32_t lo, const Sm70Src& s) {
    if (s.swizzle != Sm70Swizzle::None) [[unlikely]] return fail(Sm70Status::BadModifier);
    if (s.kind == Sm70Src::Kind::Zero) return at(lo, kRegBits, kRz);
    if (s.kind != Sm70Src::Kind::Gpr) [[unlikely]] return fail(Sm70Status::BadOperand);
    if (s.reg >= files_.gprs) [[unlikely]] return fail(Sm70Status::BadRegister);
    at(lo, kRegBits, s.reg);
  }
  void dst(uint32_t lo, const Sm70Dst& d) {
    if (d.none) return at(lo, kRegBits, kRz);
    if (d.reg >= files_.gprs) [[unlikely]] return fail(Sm70Status::BadRegister);
    at(lo, kRegBits, d.reg);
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

  // A constant-buffer word: the 16-bit byte offset at 41:26 (a multiple of 4: an ALU operand is one 32-bit word), the buffer (0-15) at 45:42.
  void cbuf(const Sm70Src& s) {
    if ((s.cb_offset & 3) != 0 || s.cb_index >= (1u << kCbIndexBits)) [[unlikely]] return fail(Sm70Status::OutOfRange);
    at(kCbOffset, kCbOffsetBits, s.cb_offset);
    at(kCbIndex, kCbIndexBits, s.cb_index);
  }
  // A 20-bit immediate at 44:26 with its sign at 45: a float keeps bits 31:12, an integer must sign-extend from 20 bits. The value carries
  // no modifiers here (the caller writes the operation's negate and abs bits).
  void imm20(const Sm70Src& s, bool float_imm) {
    if (float_imm ? !sm50_float_imm_fits(s.imm) : !sm50_int_imm_fits(s.imm)) [[unlikely]] return fail(Sm70Status::OutOfRange);
    at(kImm, kImmBits, float_imm ? (s.imm >> 12) & 0x7ffff : s.imm & 0x7ffff);
    at(kImmSign, 1, float_imm ? s.imm >> 31 : (s.imm >> 19) & 1);
  }

  // The variable slot of forms A and B (source 1): a register (kind 0), a constant-buffer word (1) or a 20-bit immediate (3). With `src2` a
  // constant buffer (form A only) the kind is 2, the constant takes the source-1 slot and source 1 (a register) moves to 54:49. Modifiers
  // are the caller's bits; the operands here must have none except an immediate's, which the caller has already written as bits.
  void slot(const Sm20Form& f, const Sm70Src& src1, const Sm70Src* src2) {
    if (!good()) return;
    if (f.imm32) [[unlikely]] return fail(Sm70Status::BadOperand);
    if ((src2 != nullptr) != f.has_src2) [[unlikely]] return fail(Sm70Status::BadOperand);
    if (src1.swizzle != Sm70Swizzle::None || (src2 != nullptr && src2->swizzle != Sm70Swizzle::None)) [[unlikely]] {
      return fail(Sm70Status::BadModifier);
    }
    const bool src2_cb = src2 != nullptr && src2->kind == Sm70Src::Kind::CBuf;
    if (src2 != nullptr && !src2_cb && !is_reg(*src2)) [[unlikely]] return fail(Sm70Status::BadOperand);
    opcode(f.unit, f.opcode);
    switch (src1.kind) {
      case Sm70Src::Kind::Gpr:
      case Sm70Src::Kind::Zero:
        if (src2_cb) {
          at(kKind, kKindBits, kKindCbSrc2);
          cbuf(*src2);
          gpr(kSrc2, src1);
          return;
        }
        at(kKind, kKindBits, kKindReg);
        gpr(kSrc1, src1);
        if (src2 != nullptr) gpr(kSrc2, *src2);
        return;
      case Sm70Src::Kind::Imm32:
        if (src2_cb) [[unlikely]] return fail(Sm70Status::BadOperand);   // no reg / imm / c[] form
        at(kKind, kKindBits, kKindImm);
        imm20(src1, f.float_imm);
        if (src2 != nullptr) gpr(kSrc2, *src2);
        return;
      case Sm70Src::Kind::CBuf:
        if (src2_cb) [[unlikely]] return fail(Sm70Status::BadOperand);   // one constant-buffer source at most
        at(kKind, kKindBits, kKindCb);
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

  // Form A: unit and opcode, the destination (none for the "no dst" rows: the slot is left to the caller), source 0 (a register) and the
  // variable slot.
  void form_a(const Sm20Form& f, const Sm70Dst* d, const Sm70Src& src0, const Sm70Src& src1, const Sm70Src* src2) {
    if (f.form_b || f.has_dst != (d != nullptr)) [[unlikely]] return fail(Sm70Status::BadOperand);
    slot(f, src1, src2);
    if (d != nullptr) dst(kDst, *d);
    gpr(kSrc0, src0);
  }
  // Form B: the destination and one source in the source-1 slot; source 0 (25:20) is left zero, as NAK's form B leaves it.
  void form_b(const Sm20Form& f, const Sm70Dst& d, const Sm70Src& src) {
    if (!f.form_b) [[unlikely]] return fail(Sm70Status::BadOperand);
    slot(f, src, nullptr);
    dst(kDst, d);
  }
  // The 32-bit immediate forms on unit Imm32: the value at 57:26 (form A also has source 0).
  void form_imm32(const Sm20Form& f, const Sm70Dst& d, const Sm70Src* src0, uint32_t value) {
    if (!f.imm32 || f.form_b != (src0 == nullptr)) [[unlikely]] return fail(Sm70Status::BadOperand);
    opcode(f.unit, f.opcode);
    dst(kDst, d);
    if (src0 != nullptr) gpr(kSrc0, *src0);
    at(kLimm, kLimmBits, value);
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

// The 32-bit immediate form test of the NAK rows: an immediate that the 20-bit form cannot hold.
inline bool is_limm_float(const Sm70Src& s) { return s.kind == Sm70Src::Kind::Imm32 && !sm50_float_imm_fits(s.imm); }
inline bool is_limm_int(const Sm70Src& s) { return s.kind == Sm70Src::Kind::Imm32 && !sm50_int_imm_fits(s.imm); }

}  // namespace hardware::nv_isa::sm20_writer
