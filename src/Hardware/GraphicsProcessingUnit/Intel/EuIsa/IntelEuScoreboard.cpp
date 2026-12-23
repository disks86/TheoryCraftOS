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

// SWSB field encoding (11.9.1) and pipe inference (11.9.2). The Gen12.5 long pipe is 0x50 + d, as IGA encodes and decodes it (the document
// explains why Mesa's 0x20 + d encoder value is a latent bug).

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuScoreboard.hpp"

namespace hardware::intel_eu {

namespace {

constexpr uint16_t kXe2NoAccSbSet = 0x0F0;

// RegDist pipe selector, value + d. 0xFF: the generation has no such selector.
constexpr uint8_t kNoCode = 0xFF;
struct PipeCodes {
  uint8_t code[7];   // indexed by Pipe
};
//                                      None     All   Float  Int   Long  Math     Scalar
constexpr PipeCodes kGen12Codes{{0x00, kNoCode, kNoCode, kNoCode, kNoCode, kNoCode, kNoCode}};
constexpr PipeCodes kGen125Codes{{kNoCode, 0x08, 0x10, 0x18, 0x50, kNoCode, kNoCode}};
constexpr PipeCodes kXe2Codes{{kNoCode, 0x08, 0x10, 0x18, 0x20, 0x28, kNoCode}};
constexpr PipeCodes kXe3Codes{{kNoCode, 0x08, 0x10, 0x18, 0x20, 0x28, 0x30}};

const PipeCodes& pipe_codes(Generation g) {
  if (g == Generation::Gen12) return kGen12Codes;
  if (g == Generation::Gen12_5) return kGen125Codes;
  return g >= Generation::Xe3 ? kXe3Codes : kXe2Codes;
}

bool unordered_class(SwsbClass cls) { return cls != SwsbClass::Ordered; }

bool any_operand_type(const Instruction& inst, Generation g, bool (*pred)(Type)) {
  if (pred(inst.dst.type)) return true;
  const uint32_t n = source_count(g, inst);
  for (uint32_t i = 0; i < n && i < 3; ++i)
    if (pred(inst.src[i].type)) return true;
  return false;
}

bool is_64bit(Type t) { return type_size(t) == 8; }
bool is_df(Type t) { return t == Type::DF; }
bool is_dword_integer(Type t) { return t == Type::D || t == Type::UD; }

}  // namespace

bool is_unordered(const DeviceTraits& device, const Instruction& inst) {
  const Generation g = device.generation;
  if (is_send(inst.op) || inst.op == Mnemonic::Dpas) return true;
  if (inst.op == Mnemonic::Math && g < Generation::Xe2) return true;
  return device.float64_in_math_pipe && any_operand_type(inst, g, is_df);
}

SwsbClass swsb_class(const DeviceTraits& device, const Instruction& inst) {
  if (is_send(inst.op)) return SwsbClass::Send;
  if (inst.op == Mnemonic::Dpas) return SwsbClass::Dpas;
  return is_unordered(device, inst) ? SwsbClass::Unordered : SwsbClass::Ordered;
}

Optional<uint16_t> encode_swsb(Generation g, const Swsb& s, SwsbClass cls) {
  if (s == Swsb{}) return uint16_t(0);
  if (!has_software_scoreboard(g)) [[unlikely]]
    return {};
  const bool xe2 = g >= Generation::Xe2;
  if (s.no_acc_sb_set) {
    if (!xe2 || !(s == Swsb{0, Pipe::None, 0, SbidMode::None, true})) [[unlikely]]
      return {};
    return kXe2NoAccSbSet;
  }
  if (s.regdist > 7 || s.sbid >= sbid_count(g) || (s.mode == SbidMode::None && s.sbid != 0)) [[unlikely]]
    return {};
  // SET only on an unordered instruction; the SBID counter only on an Xe3P SEND without a RegDist.
  if (s.mode == SbidMode::Set && !unordered_class(cls)) [[unlikely]]
    return {};
  if (s.mode == SbidMode::Inc && (g < Generation::Xe3P || cls != SwsbClass::Send || s.regdist != 0 || s.pipe != Pipe::None)) [[unlikely]]
    return {};
  if (s.mode == SbidMode::None) {
    // RegDist alone.
    const uint8_t code = pipe_codes(g).code[static_cast<uint8_t>(s.pipe)];
    if (s.regdist == 0 || code == kNoCode) [[unlikely]]
      return {};
    return uint16_t(code + s.regdist);
  }
  if (s.regdist == 0) {
    // A token alone. Xe2 and later: a SEND waits for tokens only on a SYNC.nop before it (11.9.3 rule 6).
    if (s.pipe != Pipe::None) [[unlikely]]
      return {};
    if (xe2 && cls == SwsbClass::Send && (s.mode == SbidMode::Dst || s.mode == SbidMode::Src)) [[unlikely]]
      return {};
    switch (s.mode) {
      case SbidMode::Set: return uint16_t((xe2 ? 0x0C0 : 0x40) + s.sbid);
      case SbidMode::Dst: return uint16_t((xe2 ? 0x080 : 0x20) + s.sbid);
      case SbidMode::Src: return uint16_t((xe2 ? 0x0A0 : 0x30) + s.sbid);
      case SbidMode::Inc: return uint16_t(0x040 + s.sbid);
      default: return {};
    }
  }
  // Combined RegDist + token.
  if (!xe2) {
    // Gen12, Gen12.5: the pipe is implicit; SET on an unordered instruction, DST on an ordered one.
    const SbidMode mode = unordered_class(cls) ? SbidMode::Set : SbidMode::Dst;
    if (s.pipe != Pipe::None || s.mode != mode) [[unlikely]]
      return {};
    return uint16_t(0x80 | (s.regdist << 4) | s.sbid);
  }
  uint16_t mode = 0;
  if (cls == SwsbClass::Send) {
    if (s.mode != SbidMode::Set) [[unlikely]]
      return {};
    mode = s.pipe == Pipe::All ? 1 : s.pipe == Pipe::Float ? 2 : s.pipe == Pipe::Int ? 3 : 0;
  } else if (cls == SwsbClass::Dpas) {
    if (s.pipe != Pipe::None) [[unlikely]]
      return {};
    mode = s.mode == SbidMode::Set ? 1 : s.mode == SbidMode::Src ? 2 : s.mode == SbidMode::Dst ? 3 : 0;
  } else {
    if (s.mode == SbidMode::Dst && s.pipe == Pipe::None) mode = 1;
    else if (s.mode == SbidMode::Src && s.pipe == Pipe::None) mode = 2;
    else if (s.mode == SbidMode::Dst && s.pipe == Pipe::All) mode = 3;
  }
  if (mode == 0) [[unlikely]]
    return {};
  return uint16_t((mode << 8) | (s.regdist << 5) | s.sbid);
}

Optional<Swsb> decode_swsb(Generation g, uint16_t v, SwsbClass cls) {
  Swsb s;
  if (v == 0) return s;
  if (!has_software_scoreboard(g)) [[unlikely]]
    return {};
  if (g >= Generation::Xe2) {
    if (v > 0x3FF) [[unlikely]]
      return {};
    if (v == kXe2NoAccSbSet) {
      s.no_acc_sb_set = true;
      return s;
    }
    const uint16_t mode = v >> 8;
    if (mode != 0) {
      s.regdist = static_cast<uint8_t>((v >> 5) & 7u);
      s.sbid = static_cast<uint8_t>(v & 0x1Fu);
      if (cls == SwsbClass::Send) {
        s.mode = SbidMode::Set;
        s.pipe = mode == 1 ? Pipe::All : mode == 2 ? Pipe::Float : Pipe::Int;
      } else if (cls == SwsbClass::Dpas) {
        s.mode = mode == 1 ? SbidMode::Set : mode == 2 ? SbidMode::Src : SbidMode::Dst;
      } else {
        s.mode = mode == 2 ? SbidMode::Src : SbidMode::Dst;
        s.pipe = mode == 3 ? Pipe::All : Pipe::None;
      }
    } else if (v >= 0x80) {
      const uint16_t kind = v & 0xE0u;
      s.sbid = static_cast<uint8_t>(v & 0x1Fu);
      s.mode = kind == 0x80 ? SbidMode::Dst : kind == 0xA0 ? SbidMode::Src : kind == 0xC0 ? SbidMode::Set : SbidMode::None;
      if (s.mode == SbidMode::None) [[unlikely]]
        return {};
    } else if (v >= 0x40) {
      if (v >= 0x60) [[unlikely]]
        return {};
      s.mode = SbidMode::Inc;
      s.sbid = static_cast<uint8_t>(v & 0x1Fu);
    } else {
      s.regdist = static_cast<uint8_t>(v & 7u);
      const uint8_t code = static_cast<uint8_t>(v & 0x38u);
      const PipeCodes& codes = pipe_codes(g);
      s.pipe = Pipe::None;
      bool found = false;
      for (uint8_t p = 1; p < 7 && !found; ++p) {
        if (codes.code[p] == code) {
          s.pipe = static_cast<Pipe>(p);
          found = true;
        }
      }
      if (!found) [[unlikely]]
        return {};
    }
  } else {
    if (v > 0xFF) [[unlikely]]
      return {};
    if (v & 0x80) {
      s.regdist = static_cast<uint8_t>((v >> 4) & 7u);
      s.sbid = static_cast<uint8_t>(v & 0xFu);
      s.mode = unordered_class(cls) ? SbidMode::Set : SbidMode::Dst;
    } else if ((v & 0x70) == 0x20 || (v & 0x70) == 0x30 || (v & 0x70) == 0x40) {
      s.sbid = static_cast<uint8_t>(v & 0xFu);
      s.mode = (v & 0x70) == 0x20 ? SbidMode::Dst : (v & 0x70) == 0x30 ? SbidMode::Src : SbidMode::Set;
    } else {
      s.regdist = static_cast<uint8_t>(v & 7u);
      const uint8_t code = static_cast<uint8_t>(v & 0x78u);
      const PipeCodes& codes = pipe_codes(g);
      bool found = false;
      for (uint8_t p = 0; p < 7 && !found; ++p) {
        if (codes.code[p] == code) {
          s.pipe = static_cast<Pipe>(p);
          found = true;
        }
      }
      if (!found) [[unlikely]]
        return {};
    }
  }
  // Only values the encoder produces are valid: this refuses a zero distance, a token beyond the count and the class mismatches.
  const Optional<uint16_t> again = encode_swsb(g, s, cls);
  if (!again.has_value() || again.value() != v) [[unlikely]]
    return {};
  return s;
}

Pipe execution_pipe(const DeviceTraits& device, const Instruction& inst) {
  const Generation g = device.generation;
  if (!has_software_scoreboard(g) || is_unordered(device, inst)) return Pipe::None;   // rule 1
  if (g == Generation::Gen12) return Pipe::All;                                        // one in-order pipe
  if (inst.op == Mnemonic::Math && g >= Generation::Xe2) return Pipe::Math;            // rule 2
  const Operand& d = inst.dst;
  const Operand& s0 = inst.src[0];
  // Rule 3: a MOV of an immediate into s0 with execution size 1.
  if (g >= Generation::Xe3 && inst.op == Mnemonic::Mov && inst.exec_size == 1 && d.file == RegFile::Arf && d.nr == arf::kScalar &&
      s0.file == RegFile::Immediate)
    return Pipe::Scalar;
  // Rule 4: a MOV with a register-indirect source.
  if (inst.op == Mnemonic::Mov && s0.indirect && s0.file != RegFile::Immediate) return Pipe::Int;
  // Rule 5: Xe3P converting MOV or SRND into a float of 32 bits or less.
  if (g >= Generation::Xe3P && type_is_float(d.type) && type_size(d.type) <= 4 &&
      ((inst.op == Mnemonic::Mov && s0.type != d.type) || inst.op == Mnemonic::Srnd))
    return Pipe::Int;
  if (g >= Generation::Xe2) {
    if (d.type == Type::DF) return Pipe::Long;   // rule 6
  } else {
    // Rule 7: any 64-bit destination or execution type, or a dword-by-dword integer MUL or MAD.
    if (any_operand_type(inst, g, is_64bit)) return Pipe::Long;
    if (inst.op == Mnemonic::Mul && is_dword_integer(s0.type) && is_dword_integer(inst.src[1].type)) return Pipe::Long;
    if (inst.op == Mnemonic::Mad && is_dword_integer(inst.src[1].type) && is_dword_integer(inst.src[2].type)) return Pipe::Long;
  }
  return type_is_float(d.type) ? Pipe::Float : Pipe::Int;   // rules 8 and 9
}

Pipe combined_inferred_pipe(const DeviceTraits& device, const Instruction& inst) {
  const Generation g = device.generation;
  if (is_send(inst.op)) return Pipe::None;
  const uint32_t n = source_count(g, inst);
  bool any64 = false, any_int = false;
  for (uint32_t i = 0; i < n && i < 3; ++i) {
    any64 |= type_size(inst.src[i].type) == 8;
    any_int |= !type_is_float(inst.src[i].type);
  }
  return any64 ? Pipe::Long : any_int ? Pipe::Int : Pipe::Float;
}

}  // namespace hardware::intel_eu
