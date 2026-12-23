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

// Internal to the SM 7.0+ encoder (NvIsaSm70Encoder.cpp, NvIsaSm70Memory.cpp): one instruction being written, the operand checks, and the
// operand forms of docs/Hardware/Nvidia/ShaderIsa.md 6.5. The first failure is kept and nothing reaches the caller's instruction unless every
// field was written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Table.hpp"

namespace hardware::nv_isa::sm70_writer {

// 6.5 "Common fields": the layout of the operand slots. Only these positions are written out by hand; every opcode and every other field
// comes from the NAK rows.
inline constexpr uint32_t kGuard = 12, kGuardNot = 15;
inline constexpr uint32_t kDst = 16;
inline constexpr uint32_t kSrc0Reg = 24, kSrc0Abs = 73, kSrc0Neg = 72, kSrc0Swizzle = 74;
inline constexpr uint32_t kSrc1Reg = 32, kSrc1Imm = 32, kSrc1Abs = 62, kSrc1Neg = 63, kSrc1Swizzle = 60;
inline constexpr uint32_t kCbOffset = 38, kCbOffsetBits = 16, kCbIndex = 54, kCbIndexBits = 5, kCbHandleBits = 6;
inline constexpr uint32_t kSrc2Reg = 64, kSrc2Abs = 74, kSrc2Neg = 75, kSrc2AbsFp16 = 83, kSrc2NegFp16 = 84, kSrc2Swizzle = 81;
inline constexpr uint32_t kUniformBit = 91;
inline constexpr uint32_t kForm = 9;
inline constexpr uint8_t kRz = 255;

// The type of an ALU operation's sources as far as the encoding cares: FP16 sources take swizzles (and source 2 moves its modifiers).
enum class SrcType : uint8_t { Other, F16, F16x2 };

// Which shader models run an operation on the uniform datapath (6.5): the integer and move operations from SM 7.3, F2FP from SM 8.6, the FP32
// ALU, the conversions, IABS and IMNMX from SM 12.0.
enum class UniformClass : uint8_t { Integer, F2fp, Fp32, Sm120Integer };

// Whether a source slot holds an operand (an operation's required sources must not be Unused).
inline bool present_src(const Sm70Src& s) { return s.kind != Sm70Src::Kind::Unused; }

class Writer {
 public:
  Writer(const Generation& generation, Sm70Pred guard) : generation_(generation), files_(register_files(generation)), bits_(128) {
    if (generation.encoder != Encoder::Sm70) [[unlikely]] {
      fail(Sm70Status::WrongGeneration);
      return;
    }
    pred_src(BitRange{kGuard, 3}, BitRange{kGuardNot, 1}, guard);
  }

  Sm70Status status() const { return status_; }
  bool good() const { return status_ == Sm70Status::Ok; }
  void fail(Sm70Status status) {
    if (status_ == Sm70Status::Ok) status_ = status;
  }
  // False (and BadOperand) when a condition on the operands does not hold.
  bool require(bool condition) {
    if (!condition) [[unlikely]] fail(Sm70Status::BadOperand);
    return good();
  }
  bool uniform_allowed(bool uniform, UniformClass kind) {
    if (!uniform || !good()) return good();
    const uint32_t first = kind == UniformClass::Integer ? 73 : kind == UniformClass::F2fp ? 86 : 120;
    if (!generation_.uniform_datapath || generation_.sm < first) [[unlikely]] fail(Sm70Status::WrongGeneration);
    return good();
  }

  // --- raw fields -------------------------------------------------------------------------------------------------------------------------------
  // A field of the operation. Writing over a source modifier that is set (IMAD's signed bit 73 is source 0's abs bit, LEA's shift covers
  // source 2's negate bit 75) means the modifier cannot be encoded with this operation.
  void at(uint32_t lo, uint32_t width, uint64_t value) {
    if (width >= 1 && width <= 64 && lo < 128 && width <= 128 - lo) {
      for (uint32_t i = 0; i < width; ++i) {
        if (((modifier_bits_[(lo + i) / 64] >> ((lo + i) % 64)) & 1) != 0) [[unlikely]] return fail(Sm70Status::BadModifier);
      }
    }
    if (!bits_.set(lo, width, value)) [[unlikely]] fail(Sm70Status::OutOfRange);
  }
  void field(BitRange range, uint64_t value) { at(range.lo, range.width, value); }
  void flag(BitRange range, bool value) { at(range.lo, range.width, value ? 1 : 0); }
  void signed_field(uint32_t lo, uint32_t width, int64_t value) {
    if (!bits_.set_signed(lo, width, value)) [[unlikely]] fail(Sm70Status::OutOfRange);
  }
  // A value split over two fields (the document's "value split over two fields" rows): the low bits fill `first`, the rest `second`.
  void split(BitRange first, BitRange second, uint64_t value) {
    if (first.width == 0 || second.width == 0 || first.width + second.width > 64 ||
        (first.width + second.width < 64 && (value >> (first.width + second.width)) != 0)) [[unlikely]] {
      return fail(Sm70Status::OutOfRange);
    }
    at(first.lo, first.width, value & ((uint64_t{1} << first.width) - 1));
    at(second.lo, second.width, value >> first.width);
  }
  // A full 12-bit opcode from a table row.
  void opcode(uint32_t value) { at(0, 12, value); }

  // --- registers ---------------------------------------------------------------------------------------------------------------------------------
  uint32_t ugpr_bits() const { return generation_.wide_uniform_registers ? 8 : 6; }
  uint8_t urz() const { return files_.uniform_zero; }

  // A GPR source without modifiers: a GPR or the zero register.
  void gpr(uint32_t lo, const Sm70Src& s) {
    if (s.neg || s.abs || s.swizzle != Sm70Swizzle::None) [[unlikely]] return fail(Sm70Status::BadModifier);
    if (s.kind == Sm70Src::Kind::Zero) return at(lo, 8, kRz);
    if (s.kind != Sm70Src::Kind::Gpr) [[unlikely]] return fail(Sm70Status::BadOperand);
    if (s.reg >= files_.gprs) [[unlikely]] return fail(Sm70Status::BadRegister);
    at(lo, 8, s.reg);
  }
  // A uniform register source (URZ for zero): 6 bits below SM 10.0, 8 from.
  void ureg(uint32_t lo, const Sm70Src& s) {
    if (s.neg || s.abs || s.swizzle != Sm70Swizzle::None) [[unlikely]] return fail(Sm70Status::BadModifier);
    if (!generation_.uniform_datapath) [[unlikely]] return fail(Sm70Status::WrongGeneration);
    if (s.kind == Sm70Src::Kind::Zero) return at(lo, ugpr_bits(), urz());
    if (s.kind != Sm70Src::Kind::UGpr) [[unlikely]] return fail(Sm70Status::BadOperand);
    if (s.reg >= files_.uniform_gprs) [[unlikely]] return fail(Sm70Status::BadRegister);
    at(lo, ugpr_bits(), s.reg);
  }
  void dst(uint32_t lo, const Sm70Dst& d) {
    if (d.none) return at(lo, 8, kRz);
    if (d.reg >= files_.gprs) [[unlikely]] return fail(Sm70Status::BadRegister);
    at(lo, 8, d.reg);
  }
  void udst(uint32_t lo, const Sm70Dst& d) {
    if (!generation_.uniform_datapath) [[unlikely]] return fail(Sm70Status::WrongGeneration);
    if (d.none) return at(lo, ugpr_bits(), urz());
    if (d.reg >= files_.uniform_gprs) [[unlikely]] return fail(Sm70Status::BadRegister);
    at(lo, ugpr_bits(), d.reg);
  }
  // A predicate source: the register (PT = 7) and its invert bit.
  void pred_src(BitRange index, BitRange invert, const Sm70Pred& p) {
    if (p.index > kSm70True) [[unlikely]] return fail(Sm70Status::BadRegister);
    field(index, p.index);
    flag(invert, p.invert);
  }
  // A predicate stored as 7 - index (the "rev" fields of LD and the matrix instructions).
  void rev_pred_src(BitRange index, BitRange invert, const Sm70Pred& p) {
    if (p.index > kSm70True) [[unlikely]] return fail(Sm70Status::BadRegister);
    field(index, kSm70True - p.index);
    flag(invert, p.invert);
  }
  void pred_dst(BitRange range, uint8_t index) {
    if (index > kSm70True) [[unlikely]] return fail(Sm70Status::BadRegister);
    field(range, index);
  }
  void barrier(BitRange range, uint8_t index) {
    if (index >= files_.barriers) [[unlikely]] return fail(Sm70Status::BadRegister);
    field(range, index);
  }

  // --- 6.5 operand forms -------------------------------------------------------------------------------------------------------------------------
  // An ALU operation: `op` is the 9-bit operation of the table row, the form (bits 11:9) follows from where the non-register source is. A null
  // dst is the table's "dst = unused" (not encoded); an Unused source is not encoded.
  void alu(uint32_t op, bool uniform, const Sm70Dst* destination, const Sm70Src& src0, const Sm70Src& src1, const Sm70Src& src2,
           SrcType type = SrcType::Other) {
    if (!good()) return;
    if (destination != nullptr) {
      if (uniform) {
        udst(kDst, *destination);
      } else {
        dst(kDst, *destination);
      }
    }
    if (uniform) at(kUniformBit, 1, 1);   // every uniform ALU instruction sets bit 91
    if (!is_reg(src0, uniform)) [[unlikely]] return fail(Sm70Status::BadOperand);
    slot_reg(src0, uniform, kSrc0Reg, kSrc0Abs, kSrc0Neg, kSrc0Swizzle, type);
    const bool fp16 = type != SrcType::Other;
    const uint32_t src2_abs = fp16 ? kSrc2AbsFp16 : kSrc2Abs;
    const uint32_t src2_neg = fp16 ? kSrc2NegFp16 : kSrc2Neg;
    uint32_t form = 1;
    if (is_reg(src2, uniform)) {
      slot_reg(src2, uniform, kSrc2Reg, src2_abs, src2_neg, kSrc2Swizzle, type);
      if (!is_reg(src1, uniform)) {
        form = slot_wide(src1, uniform, type, /*source1=*/true);
      } else {
        slot_reg(src1, uniform, kSrc1Reg, kSrc1Abs, kSrc1Neg, kSrc1Swizzle, type);
      }
    } else {
      // Source 2 takes the 32-bit field; source 1 (a register) moves to the source 2 slot with source 2's modifier bits.
      if (!is_reg(src1, uniform)) [[unlikely]] return fail(Sm70Status::BadOperand);
      form = slot_wide(src2, uniform, type, /*source1=*/false);
      slot_reg(src1, uniform, kSrc2Reg, src2_abs, src2_neg, kSrc2Swizzle, type);
    }
    if (!good()) return;
    at(0, kForm, op);
    at(kForm, 3, form);
  }

  // The finished instruction goes to `out` only when every field was written.
  [[nodiscard]] Sm70Status finish(InstructionBits* out) {
    if (good() && !bits_.ok()) [[unlikely]] fail(Sm70Status::OutOfRange);
    if (good()) *out = bits_;
    return status_;
  }

 private:
  static bool is_reg(const Sm70Src& s, bool uniform) {
    return s.kind == Sm70Src::Kind::Unused || s.kind == Sm70Src::Kind::Zero || s.kind == (uniform ? Sm70Src::Kind::UGpr : Sm70Src::Kind::Gpr);
  }

  // Modifier bits are written only when set (zero is the instruction's default), and remembered so that an operation field written over them
  // later is refused (at()).
  void modifier(uint32_t lo, uint32_t width, uint32_t value) {
    if (value == 0) return;
    at(lo, width, value);
    for (uint32_t i = 0; i < width; ++i) modifier_bits_[(lo + i) / 64] |= uint64_t{1} << ((lo + i) % 64);
  }
  // The swizzle value of 6.5: 0 none or .H0 of an F16 source, 1 .H1 of an F16 source, 2 .H0_H0 and 3 .H1_H1 of an F16x2 source.
  void swizzle(uint32_t lo, Sm70Swizzle which, SrcType type) {
    if (which == Sm70Swizzle::None) return;
    if (type == SrcType::Other) [[unlikely]] return fail(Sm70Status::BadModifier);
    const uint32_t base = type == SrcType::F16x2 ? 2 : 0;
    modifier(lo, 2, base + (which == Sm70Swizzle::H1 ? 1 : 0));
  }
  void modifiers(const Sm70Src& s, uint32_t abs_bit, uint32_t neg_bit, uint32_t swizzle_lo, SrcType type) {
    modifier(abs_bit, 1, s.abs ? 1 : 0);
    modifier(neg_bit, 1, s.neg ? 1 : 0);
    swizzle(swizzle_lo, s.swizzle, type);
  }
  // A register slot: GPR (or uniform GPR in a uniform operation), the zero register, or nothing.
  void slot_reg(const Sm70Src& s, bool uniform, uint32_t lo, uint32_t abs_bit, uint32_t neg_bit, uint32_t swizzle_lo, SrcType type) {
    if (s.kind == Sm70Src::Kind::Unused) {
      if (s.neg || s.abs || s.swizzle != Sm70Swizzle::None) [[unlikely]] fail(Sm70Status::BadModifier);
      return;
    }
    if (uniform) {
      if (s.kind == Sm70Src::Kind::Zero) {
        at(lo, ugpr_bits(), urz());
      } else if (s.reg >= files_.uniform_gprs) [[unlikely]] {
        return fail(Sm70Status::BadRegister);
      } else {
        at(lo, ugpr_bits(), s.reg);
      }
    } else {
      if (s.kind == Sm70Src::Kind::Zero) {
        at(lo, 8, kRz);
      } else if (s.reg >= files_.gprs) [[unlikely]] {
        return fail(Sm70Status::BadRegister);
      } else {
        at(lo, 8, s.reg);
      }
    }
    modifiers(s, abs_bit, neg_bit, swizzle_lo, type);
  }
  // The 63:32 field: a 32-bit immediate, a constant buffer, or (in a vector operation) a uniform GPR. Returns the form.
  uint32_t slot_wide(const Sm70Src& s, bool uniform, SrcType type, bool source1) {
    switch (s.kind) {
      case Sm70Src::Kind::Imm32:
        // Modifiers would overlap the value (the caller folds them into the constant).
        if (s.neg || s.abs || s.swizzle != Sm70Swizzle::None) [[unlikely]] {
          fail(Sm70Status::BadModifier);
          return 0;
        }
        at(kSrc1Imm, 32, s.imm);
        return source1 ? 4 : 2;
      case Sm70Src::Kind::CBuf:
        if (uniform) [[unlikely]] break;   // the uniform datapath takes no constant-buffer operand
        if ((s.cb_offset & 3) != 0 || s.cb_index >= (1u << kCbIndexBits)) [[unlikely]] {
          fail(Sm70Status::OutOfRange);
          return 0;
        }
        at(kCbOffset, kCbOffsetBits, s.cb_offset);
        at(kCbIndex, kCbIndexBits, s.cb_index);
        modifiers(s, kSrc1Abs, kSrc1Neg, kSrc1Swizzle, type);
        return source1 ? 5 : 3;
      case Sm70Src::Kind::BindlessCBuf:
        if (uniform) [[unlikely]] break;
        if (!generation_.uniform_datapath) [[unlikely]] {
          fail(Sm70Status::WrongGeneration);
          return 0;
        }
        // The handle is a uniform register in the low 6 bits of the constant-buffer field, on every generation (NAK asserts <= 63).
        if (s.reg >= files_.uniform_gprs || s.reg >= (1u << kCbHandleBits)) [[unlikely]] {
          fail(Sm70Status::BadRegister);
          return 0;
        }
        if ((s.cb_offset & 3) != 0) [[unlikely]] {
          fail(Sm70Status::OutOfRange);
          return 0;
        }
        at(kSrc1Reg, kCbHandleBits, s.reg);
        at(kCbOffset, kCbOffsetBits, s.cb_offset);
        at(kUniformBit, 1, 1);
        modifiers(s, kSrc1Abs, kSrc1Neg, kSrc1Swizzle, type);
        return source1 ? 5 : 3;
      case Sm70Src::Kind::UGpr:
        if (uniform) [[unlikely]] break;
        if (!generation_.uniform_datapath) [[unlikely]] {
          fail(Sm70Status::WrongGeneration);
          return 0;
        }
        if (s.reg >= files_.uniform_gprs) [[unlikely]] {
          fail(Sm70Status::BadRegister);
          return 0;
        }
        at(kSrc1Reg, ugpr_bits(), s.reg);
        at(kUniformBit, 1, 1);
        modifiers(s, kSrc1Abs, kSrc1Neg, kSrc1Swizzle, type);
        return source1 ? 6 : 7;
      case Sm70Src::Kind::Gpr:   // in a uniform operation
      case Sm70Src::Kind::Unused:
      case Sm70Src::Kind::Zero:
        break;
    }
    fail(Sm70Status::BadOperand);
    return 0;
  }

  Generation generation_;
  RegisterFiles files_;
  InstructionBits bits_;
  uint64_t modifier_bits_[2] = {0, 0};
  Sm70Status status_ = Sm70Status::Ok;
};

inline constexpr const char* kMemOrder = "set_mem_order (SM70Encoder)";
inline constexpr BitRange kScopeSm70 = sm70_field(kMemOrder, "sm < 80", "scope");
inline constexpr BitRange kOrderSm70 = sm70_field(kMemOrder, "sm < 80", "order");
inline constexpr BitRange kCombinedSm80 = sm70_field(kMemOrder, "sm >= 80", "combined");

// 6.5 / set_mem_order: below SM 8.0 the scope (CTA 0, GPU 2, System 3) and the order (Constant 0, Weak 1, Strong 2) are separate; a constant
// access uses system scope and a weak one CTA scope. From SM 8.0 one combined value. Used by the memory and the surface instructions.
inline void mem_order(Writer& w, const Generation& g, Sm70MemOrder order, Sm70MemScope scope) {
  if (g.ampere_memory_order) {
    constexpr uint32_t kWeak = sm70_value(kMemOrder, "sm >= 80", "combined", "Weak");
    constexpr uint32_t kConstant = sm70_value(kMemOrder, "sm >= 80", "combined", "Constant");
    constexpr uint32_t kStrongCta = sm70_value(kMemOrder, "sm >= 80", "combined", "Strong CTA");
    constexpr uint32_t kStrongGpu = sm70_value(kMemOrder, "sm >= 80", "combined", "Strong GPU");
    constexpr uint32_t kStrongSystem = sm70_value(kMemOrder, "sm >= 80", "combined", "Strong System");
    uint32_t value = kWeak;
    if (order == Sm70MemOrder::Constant) value = kConstant;
    if (order == Sm70MemOrder::Strong) value = scope == Sm70MemScope::Cta ? kStrongCta : scope == Sm70MemScope::Gpu ? kStrongGpu : kStrongSystem;
    w.field(kCombinedSm80, value);
    return;
  }
  constexpr uint32_t kCta = sm70_value(kMemOrder, "sm < 80", "scope", "CTA");
  constexpr uint32_t kGpu = sm70_value(kMemOrder, "sm < 80", "scope", "GPU");
  constexpr uint32_t kSystem = sm70_value(kMemOrder, "sm < 80", "scope", "System");
  constexpr uint32_t kConstant = sm70_value(kMemOrder, "sm < 80", "order", "Constant");
  constexpr uint32_t kWeak = sm70_value(kMemOrder, "sm < 80", "order", "Weak");
  constexpr uint32_t kStrong = sm70_value(kMemOrder, "sm < 80", "order", "Strong");
  const Sm70MemScope effective = order == Sm70MemOrder::Constant ? Sm70MemScope::System : order == Sm70MemOrder::Weak ? Sm70MemScope::Cta : scope;
  w.field(kScopeSm70, effective == Sm70MemScope::Cta ? kCta : effective == Sm70MemScope::Gpu ? kGpu : kSystem);
  w.field(kOrderSm70, order == Sm70MemOrder::Constant ? kConstant : order == Sm70MemOrder::Weak ? kWeak : kStrong);
}

}  // namespace hardware::nv_isa::sm70_writer
