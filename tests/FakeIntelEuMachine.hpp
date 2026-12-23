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

// A small model of an EU thread for the host tests of the Intel EU unit, written from docs/Hardware/Intel/ExecutionUnitIsa.md (sections 5,
// 6.1, 6.4, 6.5 and the integer instructions of 11.4) and not from the unit's code: the register file as bytes, regions, channel enables,
// NoMask, predication and condition modifiers, and the integer ALU instructions the unit's lowerings emit. A MUL on a part without a 32x32
// multiply reads only the low 16 bits of one source (source 0 before Gen7, source 1 from Gen7, section 16), sign-extended for a signed
// type, so a program that relies on a full dword multiply there computes the wrong product in the model as it would on the part.
#pragma once
#include <stdint.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"

namespace fake_intel_eu {

using namespace hardware::intel_eu;

struct Machine {
  explicit Machine(Generation generation, bool dword_multiply = true)
      : g(generation), reg_bytes(grf_bytes(generation)), full_multiply(dword_multiply) {
    memset(grf, 0, sizeof(grf));
  }

  Generation g;
  uint32_t reg_bytes;
  bool full_multiply;
  uint8_t grf[256 * 64];
  uint32_t flag[4] = {};
  uint32_t channel_enable = 0xFFFFFFFFu;   // the dispatch / execution mask

  uint32_t dword(uint32_t reg, uint32_t index) const {
    uint32_t v;
    memcpy(&v, &grf[reg * reg_bytes + index * 4], 4);
    return v;
  }
  void set_dword(uint32_t reg, uint32_t index, uint32_t v) { memcpy(&grf[reg * reg_bytes + index * 4], &v, 4); }

  static bool is_signed(Type t) { return t == Type::B || t == Type::W || t == Type::D || t == Type::Q; }
  static uint32_t size_of(Type t) {
    switch (t) {
      case Type::UB: case Type::B: return 1;
      case Type::UW: case Type::W: return 2;
      case Type::UD: case Type::D: return 4;
      case Type::UQ: case Type::Q: return 8;
      default: return 0;
    }
  }

  // Byte address of channel c of a direct GRF operand.
  bool source_address(const Operand& o, uint32_t c, uint32_t& at) const {
    const uint32_t size = size_of(o.type);
    if (o.file != RegFile::Grf || o.indirect || size == 0) return false;
    const uint32_t w = o.region.width ? o.region.width : 1u;
    at = o.nr * reg_bytes + o.subnr + ((c / w) * o.region.vstride + (c % w) * o.region.hstride) * size;
    return at + size <= sizeof(grf);
  }
  bool dest_address(const Operand& o, uint32_t c, uint32_t& at) const {
    const uint32_t size = size_of(o.type);
    if (o.file != RegFile::Grf || o.indirect || size == 0) return false;
    at = o.nr * reg_bytes + o.subnr + c * (o.hstride ? o.hstride : 1u) * size;
    return at + size <= sizeof(grf);
  }

  bool read(const Operand& o, uint32_t c, int64_t& v) const {
    if (o.file == RegFile::Immediate) {
      const uint32_t size = size_of(o.type);
      if (size == 0) return false;
      uint64_t raw = o.imm;
      if (size < 8) raw &= (uint64_t(1) << (size * 8)) - 1;
      v = static_cast<int64_t>(raw);
      if (is_signed(o.type) && size < 8 && (raw >> (size * 8 - 1)) & 1u) v = static_cast<int64_t>(raw | ~((uint64_t(1) << (size * 8)) - 1));
    } else {
      uint32_t at;
      if (!source_address(o, c, at)) return false;
      const uint32_t size = size_of(o.type);
      uint64_t raw = 0;
      memcpy(&raw, &grf[at], size);
      v = static_cast<int64_t>(raw);
      if (is_signed(o.type) && size < 8 && (raw >> (size * 8 - 1)) & 1u) v = static_cast<int64_t>(raw | ~((uint64_t(1) << (size * 8)) - 1));
    }
    if (o.abs && v < 0) v = -v;
    if (o.negate) v = -v;
    return true;
  }

  bool write(const Operand& o, uint32_t c, int64_t v) {
    if (o.file == RegFile::Arf && (o.nr & 0xF0u) == arf::kNull) return true;
    uint32_t at;
    if (!dest_address(o, c, at)) return false;
    const uint64_t raw = static_cast<uint64_t>(v);
    memcpy(&grf[at], &raw, size_of(o.type));
    return true;
  }

  bool channel_on(const Instruction& i, uint32_t c) const {
    const uint32_t ch = c + i.channel_offset + (i.compression == 1 ? 8u : 0u);
    if (!i.no_mask && !((channel_enable >> ch) & 1u)) return false;
    if (i.pred_control == 0) return true;
    if (i.pred_control != 1) return false;   // only normal predication is modelled
    const uint32_t bit = (flag[i.flag_nr & 3u] >> (i.flag_subnr * 16 + ch)) & 1u;
    return (bit ^ (i.pred_inv ? 1u : 0u)) != 0;
  }

  static bool condition(uint8_t cmod, int64_t v) {
    switch (cmod) {
      case 1: return v == 0;
      case 2: return v != 0;
      case 3: return v > 0;
      case 4: return v >= 0;
      case 5: return v < 0;
      case 6: return v <= 0;
      default: return false;
    }
  }

  // Executes one ALU instruction; false for anything the model does not have.
  bool step(const Instruction& i) {
    if (i.op == Mnemonic::Nop || i.op == Mnemonic::Sync) return true;
    if (i.saturate || i.align16) return false;
    const uint32_t exec = i.exec_size;
    for (uint32_t c = 0; c < exec; ++c) {
      if (!channel_on(i, c)) continue;
      int64_t a = 0, b = 0, r = 0;
      bool cmp_result = false;
      const bool unary = i.op == Mnemonic::Mov || i.op == Mnemonic::Not;
      if (!read(i.src[0], c, a)) return false;
      if (!unary && !read(i.src[1], c, b)) return false;
      switch (i.op) {
        case Mnemonic::Mov: r = a; break;
        case Mnemonic::Not: r = ~a; break;
        case Mnemonic::Add: r = a + b; break;
        case Mnemonic::And: r = a & b; break;
        case Mnemonic::Or: r = a | b; break;
        case Mnemonic::Xor: r = a ^ b; break;
        case Mnemonic::Shl: r = static_cast<int64_t>(static_cast<uint64_t>(a) << (b & 31)); break;
        case Mnemonic::Shr: r = static_cast<int64_t>(static_cast<uint32_t>(a) >> (b & 31)); break;
        case Mnemonic::Mul: {
          if (!full_multiply && size_of(i.src[0].type) == 4 && size_of(i.src[1].type) == 4) {
            // Only 16 bits of one source are read (section 16).
            int64_t& narrow = g >= Generation::Gen7 ? b : a;
            const Type t = g >= Generation::Gen7 ? i.src[1].type : i.src[0].type;
            narrow = is_signed(t) ? static_cast<int16_t>(narrow & 0xFFFF) : (narrow & 0xFFFF);
          }
          r = a * b;
          break;
        }
        case Mnemonic::Cmp: cmp_result = condition(i.cond_modifier, a - b); r = cmp_result ? -1 : 0; break;
        default: return false;
      }
      if (!write(i.dst, c, r)) return false;
      if (i.cond_modifier != 0) {
        const bool f = i.op == Mnemonic::Cmp ? cmp_result : condition(i.cond_modifier, truncate(i.dst.type, r));
        const uint32_t bit = 1u << ((i.flag_subnr * 16 + c + i.channel_offset) & 31u);
        if (f) flag[i.flag_nr & 3u] |= bit;
        else flag[i.flag_nr & 3u] &= ~bit;
      }
    }
    return true;
  }

  static int64_t truncate(Type t, int64_t v) {
    const uint32_t size = size_of(t);
    if (size == 0 || size >= 8) return v;
    const uint64_t raw = static_cast<uint64_t>(v) & ((uint64_t(1) << (size * 8)) - 1);
    if (is_signed(t) && (raw >> (size * 8 - 1)) & 1u) return static_cast<int64_t>(raw | ~((uint64_t(1) << (size * 8)) - 1));
    return static_cast<int64_t>(raw);
  }
};

}  // namespace fake_intel_eu
