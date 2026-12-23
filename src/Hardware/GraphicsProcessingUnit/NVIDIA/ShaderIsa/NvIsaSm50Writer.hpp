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

// Internal to the SM 5.x / 6.x encoder: one 64-bit instruction being written, the operand checks, and the B-slot operand forms of the NAK
// tables (register 27:20, 19-bit immediate 38:20 with its sign at 56, constant buffer 38:20). The first failure is kept and nothing reaches
// the caller's instruction unless every field was written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Table.hpp"

namespace hardware::nv_isa::sm50_writer {

// The positions the tables share (every row the encoder relies on is also looked up; these are the operand slots of every table).
inline constexpr uint32_t kGuard = 16, kGuardNot = 19;   // 5.2
inline constexpr uint32_t kOpcode = 48, kOpcodeBits = 16;
inline constexpr uint32_t kDst = 0, kSrc0 = 8, kSrcB = 20, kSrc2 = 39;
inline constexpr uint32_t kImm19 = 20, kImm19Bits = 19, kImmSign = 56;
inline constexpr uint32_t kCbOffset = 20, kCbOffsetBits = 14, kCbIndex = 34, kCbIndexBits = 5;
inline constexpr uint32_t kImm32 = 20;
inline constexpr uint8_t kRz = 255;

// A field that a table may or may not have: width 0 when no row matches (several matching rows still fail to compile).
consteval BitRange optional_field(const char* instruction, const char* condition, const char* field_prefix) {
  const Sm70Row* found = nullptr;
  uint32_t matches = 0;
  for (const Sm70Row& row : kSm50Rows) {
    if (sm70_detail::equal(row.instruction, instruction) && sm70_detail::equal(row.condition, condition) &&
        sm70_detail::starts_with(row.field, field_prefix)) {
      found = &row;
      ++matches;
    }
  }
  if (matches == 0) return BitRange{};
  if (matches != 1 || found->hi == 255) sm70_detail::lookup_failed();
  return BitRange{found->lo, static_cast<uint8_t>(found->hi - found->lo + 1)};
}

// The three B-slot forms of one table, with the modifier bits of the register and constant-buffer forms (width 0: the form has none).
struct Forms {
  uint32_t reg = 0, imm = 0, cbuf = 0;   // opcodes; 0: the table has no such form
  bool float_imm = false;                 // the immediate keeps float bits 31:12 (else a signed 20-bit integer)
  BitRange reg_neg, reg_abs, cb_neg, cb_abs;
};

// Builds the forms from the rows under the three conditions (nullptr: no such form), checking that each form writes its operand where the
// shared layout puts it. neg / abs: the prefixes of the modifier rows ("src1: neg", "src: integer negate"; nullptr for none).
consteval Forms forms(const char* instruction, const char* reg_condition, const char* imm_condition, const char* cb_condition,
                      const char* neg = nullptr, const char* abs = nullptr) {
  Forms f;
  if (reg_condition != nullptr) {
    f.reg = sm50_opcode(instruction, reg_condition);
    if (sm50_field_at(instruction, reg_condition, "27:20", "").lo != kSrcB) sm70_detail::lookup_failed();
    if (neg != nullptr) f.reg_neg = optional_field(instruction, reg_condition, neg);
    if (abs != nullptr) f.reg_abs = optional_field(instruction, reg_condition, abs);
  }
  if (imm_condition != nullptr) {
    f.imm = sm50_opcode(instruction, imm_condition);
    if (sm50_field_at(instruction, imm_condition, "38:20", "imm32").width != kImm19Bits) sm70_detail::lookup_failed();
    const BitRange sign = sm50_field(instruction, imm_condition, "immediate sign");
    if (sign.lo != kImmSign || sign.width != 1) sm70_detail::lookup_failed();
    f.float_imm = optional_field(instruction, imm_condition, "imm32: float immediate").width != 0;
  }
  if (cb_condition != nullptr) {
    f.cbuf = sm50_opcode(instruction, cb_condition);
    if (sm50_field_at(instruction, cb_condition, "38:20", "").width != kImm19Bits) sm70_detail::lookup_failed();
    if (neg != nullptr) f.cb_neg = optional_field(instruction, cb_condition, neg);
    if (abs != nullptr) f.cb_abs = optional_field(instruction, cb_condition, abs);
  }
  return f;
}

// A codegen (GM107) row by instruction, condition and bit column.
consteval const Sm70Row& codegen_row(const char* instruction, const char* condition, const char* bits) {
  const Sm70Row* found = nullptr;
  uint32_t matches = 0;
  for (const Sm70Row& row : kSm50CodegenRows) {
    if (sm70_detail::equal(row.instruction, instruction) && sm70_detail::equal(row.condition, condition) && sm70_detail::equal(row.bits, bits)) {
      found = &row;
      ++matches;
    }
  }
  if (matches != 1) sm70_detail::lookup_failed();
  return *found;
}
consteval BitRange codegen_field(const char* instruction, const char* condition, const char* bits) {
  const Sm70Row& row = codegen_row(instruction, condition, bits);
  if (row.hi == 255) sm70_detail::lookup_failed();
  return BitRange{row.lo, static_cast<uint8_t>(row.hi - row.lo + 1)};
}
// The value of a codegen "name = 0x.." or "1" / "7" row.
consteval uint32_t codegen_number(const char* instruction, const char* condition, const char* bits) {
  const char* text = codegen_row(instruction, condition, bits).field;
  for (const char* at = text; *at != 0; ++at) {
    if (at[0] == '=' && at[1] == ' ') return sm70_detail::number_at(at + 2);
  }
  return sm70_detail::number_at(text);
}
// The upper opcode word of a codegen row "**opcode word 1 = 0x........**": its top 16 bits are the NAK opcode position, the rest must be 0.
consteval uint32_t codegen_opcode16(const char* instruction, const char* condition = "always") {
  const char* text = codegen_row(instruction, condition, "63:32").field;
  if (!sm70_detail::starts_with(text, "**opcode word 1 = 0x")) sm70_detail::lookup_failed();
  const char* digits = text + 20;
  uint64_t value = 0;
  uint32_t count = 0;
  for (;; ++digits, ++count) {
    const char c = *digits;
    const uint32_t d = c >= '0' && c <= '9' ? static_cast<uint32_t>(c - '0') : c >= 'a' && c <= 'f' ? static_cast<uint32_t>(c - 'a' + 10) : 16u;
    if (d == 16) break;
    value = value * 16 + d;
  }
  if (count != 8 || (value & 0xffff) != 0) sm70_detail::lookup_failed();
  return static_cast<uint32_t>(value >> 16);
}

// The opcode a "**opcode match ... { Key => 0x...., ... }**" row gives `key` (Ld and St: "MemSpace::Local =>").
consteval uint32_t opcode_after(const char* instruction, const char* condition, const char* key) {
  const Sm70Row& row = sm50_row(instruction, condition, "**opcode match ");
  if (row.hi != 63 || row.lo != 48) sm70_detail::lookup_failed();
  const uint64_t key_length = sm70_detail::length(key);
  const char* found = nullptr;
  uint32_t matches = 0;
  for (const char* at = row.field; *at != 0; ++at) {
    if (sm70_detail::starts_with(at, key)) {
      found = at + key_length;
      ++matches;
    }
  }
  if (matches != 1) sm70_detail::lookup_failed();
  while (*found == ' ') ++found;
  if (found[0] != '0' || found[1] != 'x') sm70_detail::lookup_failed();
  return sm50_detail::hex16_at(found + 2);
}

// The number a row writes as its whole field text ("15", "0", "true" = 1, "false" = 0).
consteval uint32_t literal(const char* instruction, const char* condition, const char* bits) {
  for (const Sm70Row& row : kSm50Rows) {
    if (sm70_detail::equal(row.instruction, instruction) && sm70_detail::equal(row.condition, condition) && sm70_detail::equal(row.bits, bits)) {
      if (sm70_detail::equal(row.field, "true")) return 1;
      if (sm70_detail::equal(row.field, "false")) return 0;
      return sm70_detail::number_at(row.field);
    }
  }
  sm70_detail::lookup_failed();
  return 0;
}

class Writer {
 public:
  Writer(const Generation& generation, Sm70Pred guard) : generation_(generation), files_(register_files(generation)), bits_(64) {
    if (generation.encoder != Encoder::Sm50) [[unlikely]] {
      fail(Sm70Status::WrongGeneration);
      return;
    }
    pred_src(BitRange{kGuard, 3}, BitRange{kGuardNot, 1}, guard);
  }

  const Generation& generation() const { return generation_; }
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
  // A two's-complement value that must fit `width` bits.
  void signed_field(BitRange range, int64_t value) {
    if (!opcode_written_ && range.lo + range.width > kOpcode) high_written_ = true;
    if (!bits_.set_signed(range.lo, range.width, value)) [[unlikely]] fail(Sm70Status::OutOfRange);
  }
  void flag(BitRange range, bool value) { at(range.lo, range.width, value ? 1 : 0); }
  // The opcode row covers 63:48, and NAK writes it before the other fields, which may then override its bits: the 32-bit immediate forms
  // put the immediate's top bits (51:48) and their flags (56:52) inside that range, and IMUL32I's signedness bits (54, 55) clear bits the
  // row's opcode 0x1fc0 sets. The writer keeps that order: an opcode after a field in 63:48 is refused.
  void opcode(uint32_t value) {
    if (opcode_written_ || high_written_ || value > 0xffff) [[unlikely]] return fail(Sm70Status::OutOfRange);
    at(kOpcode, kOpcodeBits, value);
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
  // The first register of a value of `count` consecutive registers (5.1: aligned to 1, 2 or 4, and inside the file). RZ reads or discards
  // the whole value.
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
  // A source 0 GPR with the operation's abs / neg bits (width 0: not encodable).
  void src0(const Sm70Src& s, BitRange neg, BitRange abs) {
    if (s.swizzle != Sm70Swizzle::None) [[unlikely]] return fail(Sm70Status::BadModifier);
    gpr(kSrc0, s);
    modifier(neg, s.neg);
    modifier(abs, s.abs);
  }

  // The B slot: the opcode of the operand's form and the operand. A swizzle is never encodable here (F2F writes its own).
  void b_slot(const Forms& f, const Sm70Src& s) {
    if (!good()) return;
    if (s.swizzle != Sm70Swizzle::None) [[unlikely]] return fail(Sm70Status::BadModifier);
    switch (s.kind) {
      case Sm70Src::Kind::Gpr:
      case Sm70Src::Kind::Zero:
        if (f.reg == 0) [[unlikely]] return fail(Sm70Status::BadOperand);
        opcode(f.reg);
        gpr(kSrcB, s);
        modifier(f.reg_neg, s.neg);
        modifier(f.reg_abs, s.abs);
        return;
      case Sm70Src::Kind::Imm32:
        if (f.imm == 0) [[unlikely]] return fail(Sm70Status::BadOperand);
        if (s.neg || s.abs) [[unlikely]] return fail(Sm70Status::BadModifier);   // the caller folds them into the value
        if (f.float_imm ? !sm50_float_imm_fits(s.imm) : !sm50_int_imm_fits(s.imm)) [[unlikely]] return fail(Sm70Status::OutOfRange);
        opcode(f.imm);
        at(kImm19, kImm19Bits, f.float_imm ? (s.imm >> 12) & 0x7ffff : s.imm & 0x7ffff);
        at(kImmSign, 1, f.float_imm ? s.imm >> 31 : (s.imm >> 19) & 1);
        return;
      case Sm70Src::Kind::CBuf:
        if (f.cbuf == 0) [[unlikely]] return fail(Sm70Status::BadOperand);
        opcode(f.cbuf);
        cbuf(s);
        modifier(f.cb_neg, s.neg);
        modifier(f.cb_abs, s.abs);
        return;
      case Sm70Src::Kind::Unused:
      case Sm70Src::Kind::UGpr:
      case Sm70Src::Kind::BindlessCBuf:
        break;
    }
    fail(Sm70Status::BadOperand);
  }
  // A constant-buffer word at 38:20: offset / 4 in 13:0, the buffer in 18:14.
  void cbuf(const Sm70Src& s) {
    if ((s.cb_offset & 3) != 0 || s.cb_index >= (1u << kCbIndexBits)) [[unlikely]] return fail(Sm70Status::OutOfRange);
    at(kCbOffset, kCbOffsetBits, s.cb_offset >> 2);
    at(kCbIndex, kCbIndexBits, s.cb_index);
  }

  [[nodiscard]] Sm70Status finish(InstructionBits* out) {
    if (good() && !bits_.ok()) [[unlikely]] fail(Sm70Status::OutOfRange);
    if (good() && !opcode_written_) [[unlikely]] fail(Sm70Status::BadOperand);
    if (good()) *out = bits_;
    return status_;
  }

 private:
  Generation generation_;
  RegisterFiles files_;
  InstructionBits bits_;
  bool opcode_written_ = false, high_written_ = false;
  Sm70Status status_ = Sm70Status::Ok;
};

}  // namespace hardware::nv_isa::sm50_writer
