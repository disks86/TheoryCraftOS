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

// Internal to the NV50 encoder (NvIsaNv50Encoder.cpp, NvIsaNv50Memory.cpp, NvIsaNv50Control.cpp): the shared field helpers of
// ShaderIsa.Nv50Tesla.md (FlagsRd, FlagsWr, setDst, setSrcFileBits, setSrc, setAReg16, setImmediate and the Form_MAD / Form_ADD / Form_MUL /
// Form_IMM layouts), written so that every bit is written once: a constant word (the opcode and the file bits) is preset first, then each set
// modifier bit and each operand field; a field that lands on a bit already written is a bug of the encoder and makes the encode fail.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Table.hpp"

namespace hardware::nv_isa::nv50_detail {

// The field positions of the shared helpers, from the document's rows.
inline constexpr uint32_t kDstBit = nv50_row("setDst (shared field helper, by value)", "destination is a GPR", "8:2").lo;
inline constexpr uint32_t kSlot0 = 9, kSlot1 = 16, kSlot2 = 46;   // setSrc: "from bit 9", "from bit 16", "from bit 46"
static_assert(nv50_row("setSrc (shared field helper)", "slot 2", "from bit 46").hi == 255);
inline constexpr uint32_t kOutputBit = nv50_bit("setDst (shared field helper)", "else if !d", "35");
inline constexpr uint32_t kLongBit = nv50_bit("Form_MAD (shared field helper)", "always", "0");
inline constexpr uint32_t kExitBit = 32, kJoinBit = 33;   // 6.1 (bits 33:32 = 3 is the immediate form)
inline constexpr uint64_t kImmediateForm = uint64_t{3} << 32;
inline constexpr uint32_t kCondBit = kNv50GuardConditionBit, kCondRegBit = kNv50GuardRegisterBit;
inline constexpr uint32_t kFlagsWriteBit = kNv50FlagsWriteBit, kFlagsRegBit = kNv50FlagsRegisterBit;
inline constexpr uint32_t kCbufBit = nv50_position("setSrcFileBits (shared field helper)", "mode is 0x08", "54+", "src1->reg.fileIndex");

inline constexpr uint32_t kDiscard = 127;

struct Writer {
  InstructionBits bits;
  explicit Writer(uint32_t size) : bits(size) {}
  // Presets every 1 bit of a constant (the opcode word, file bits); its 0 bits stay free for the fields.
  void preset(uint64_t constant) {
    while (constant != 0) {
      const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(constant));
      (void)bits.set_bit(bit, true);
      constant &= constant - 1;
    }
  }
  void flag(uint32_t bit, bool value) {
    if (value) (void)bits.set_bit(bit, true);
  }
  void field(uint32_t lo, uint32_t width, uint64_t value) { (void)bits.set(lo, width, value); }
  bool good() const { return bits.ok() && !bits.overlapped(); }
};

inline uint32_t type_bytes(Nv50Type t) {
  switch (t) {
    case Nv50Type::U8:
    case Nv50Type::S8: return 1;
    case Nv50Type::U16:
    case Nv50Type::S16:
    case Nv50Type::F16: return 2;
    case Nv50Type::U32:
    case Nv50Type::S32:
    case Nv50Type::F32: return 4;
    case Nv50Type::U64:
    case Nv50Type::S64:
    case Nv50Type::F64: return 8;
    case Nv50Type::B128: return 16;
    case Nv50Type::None: return 0;
  }
  return 0;
}
inline bool is_signed(Nv50Type t) { return t == Nv50Type::S8 || t == Nv50Type::S16 || t == Nv50Type::S32 || t == Nv50Type::S64; }
inline bool is_float(Nv50Type t) { return t == Nv50Type::F16 || t == Nv50Type::F32 || t == Nv50Type::F64; }

// The conditions of 6.1 (5 bits): FL to GE, the unordered LTU to GEU and TR, the flag tests O, C, A, S, NS, NA, NC, NO.
inline bool valid_condition(Nv50Condition c) {
  const uint32_t v = static_cast<uint32_t>(c);
  return v <= 0x6 || (v >= 0x9 && v <= 0x13) || (v >= 0x1c && v <= 0x1f);
}

// The operand plan of one long or immediate-form instruction: which source goes to which slot, and the encoding variant (setSrcFileBits).
enum class Enc : uint8_t { Short, Long, LongAlt, Imm };

class Encoding {
 public:
  Encoding(const Nv50Encoder& encoder, Nv50ProgramType type, const Generation& generation)
      : encoder_(encoder), type_(type), generation_(generation) {}

  Nv50ProgramType type() const { return type_; }
  const Generation& generation() const { return generation_; }
  const Nv50Encoder& encoder() const { return encoder_; }

  // A GPR field: `bits` wide (6 short, 7 long), `pair` 1, 2 or 4 registers (aligned), never 127 as a source of a 32-bit value.
  static Nv50Status gpr(const Nv50Operand& o, uint32_t bits, uint32_t pair = 1) {
    if (o.file != Nv50File::Gpr) [[unlikely]] return Nv50Status::BadOperand;
    if (o.reg >= (1u << bits) || (o.reg & (pair - 1)) != 0 || o.reg + pair - 1 >= (1u << bits)) [[unlikely]] return Nv50Status::BadRegister;
    if (bits == 7 && pair == 1 && o.reg == kDiscard) [[unlikely]] return Nv50Status::BadRegister;
    return Nv50Status::Ok;
  }
  static bool plain(const Nv50Operand& o) { return !o.neg && !o.abs && !o.invert; }

  // The guard (FlagsRd): condition at 43:39, register at 45:44. A carry-in reads $c carry_reg with condition TR and needs an unguarded
  // instruction.
  static Nv50Status flags_rd(const Nv50Instr& i, Writer& w) {
    if (!valid_condition(i.guard.cond) || i.guard.reg > 3) [[unlikely]] return Nv50Status::BadOperand;
    uint32_t cond = static_cast<uint32_t>(i.guard.cond);
    uint32_t reg = i.guard.reg;
    if (i.carry_in) {
      if (!i.guard.is_always() || i.carry_reg > 3) [[unlikely]] return Nv50Status::BadOperand;
      cond = static_cast<uint32_t>(Nv50Condition::Tr);
      reg = i.carry_reg;
    }
    w.field(kCondBit, 5, cond);
    w.field(kCondRegBit, 2, reg);
    return Nv50Status::Ok;
  }
  static Nv50Status flags_wr(const Nv50Instr& i, Writer& w) {
    if (!i.flags_write) return Nv50Status::Ok;
    if (i.flags_reg > 3) [[unlikely]] return Nv50Status::BadRegister;
    w.flag(kFlagsWriteBit, true);
    w.field(kFlagsRegBit, 2, i.flags_reg);
    return Nv50Status::Ok;
  }
  // No guard, flags or carry: the short and immediate forms, and instructions without the fields.
  static bool unguarded(const Nv50Instr& i) { return i.guard.is_always() && !i.flags_write && !i.carry_in; }

  // setDst: a GPR (`pair` registers), an output o[] (vertex and geometry programs) or none (127 with bit 35).
  Nv50Status dst(const Nv50Operand& d, Writer& w, uint32_t bits, uint32_t pair = 1, bool output_ok = true) const {
    if (d.file == Nv50File::None) {
      if (bits != 7) [[unlikely]] return Nv50Status::BadOperand;
      w.field(kDstBit, 7, kDiscard);
      w.flag(kOutputBit, true);
      return Nv50Status::Ok;
    }
    if (d.file == Nv50File::Output) {
      if (!output_ok || bits != 7 || pair != 1 || (type_ != Nv50ProgramType::Vertex && type_ != Nv50ProgramType::Geometry)) [[unlikely]] {
        return Nv50Status::BadOperand;
      }
      if (d.index != 0 || !plain(d)) [[unlikely]] return Nv50Status::BadOperand;
      if (d.offset < 0 || (d.offset & 3) != 0 || d.offset / 4 >= static_cast<int32_t>(kDiscard)) [[unlikely]] return Nv50Status::OutOfRange;
      w.field(kDstBit, 7, static_cast<uint32_t>(d.offset) / 4);
      w.flag(kOutputBit, true);
      return Nv50Status::Ok;
    }
    if (!plain(d)) [[unlikely]] return Nv50Status::BadModifier;
    const Nv50Status s = gpr(d, bits, pair);
    if (s != Nv50Status::Ok) [[unlikely]] return s;
    w.field(kDstBit, bits, d.reg);
    return Nv50Status::Ok;
  }

  // The sources of a Form_MAD (slots 0, 1, 2), Form_ADD (Enc::LongAlt: src0 slot 0, src1 slot 2), Form_IMM (src0 slot 0 with 6 bits, src1
  // the immediate) or Form_MUL (Enc::Short: 6-bit slots 0 and 1) instruction, with setSrcFileBits, setSrc and setAReg16. `count` is the
  // number of sources; `scale1` / `scale2` the element size of a c[] source 1 / 2 (2 for a 16-bit operand, 4 for 32-bit); `pair` 2 for
  // 64-bit operands (registers only). Modifier bits are the operation's.
  [[nodiscard]] Nv50Status sources(const Nv50Instr& i, Writer& w, Enc enc, uint32_t count, uint32_t scale1, uint32_t scale2, uint32_t pair = 1) const;

 private:
  const Nv50Encoder& encoder_;
  Nv50ProgramType type_;
  const Generation& generation_;
};

// setImmediate: 33:32 = 3, value bits 5:0 at 21:16 and 31:6 at 59:34; NOT inverts it.
inline void immediate(Writer& w, const Nv50Operand& src) {
  const uint32_t u = src.invert ? ~src.imm : src.imm;
  w.field(16, 6, u & 0x3f);
  w.field(34, 26, u >> 6);
}

// Finishes an encode: a field that did not fit is OutOfRange; a bit written twice is an encoder bug (BadOperand, never seen in the tests).
[[nodiscard]] inline Nv50Status finish(const Writer& w) {
  if (!w.bits.ok()) [[unlikely]] return Nv50Status::OutOfRange;
  if (w.bits.overlapped()) [[unlikely]] return Nv50Status::BadOperand;
  return Nv50Status::Ok;
}

}  // namespace hardware::nv_isa::nv50_detail
