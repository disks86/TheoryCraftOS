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

// A model of the PowerVR Rogue PDS for the host tests: it runs a program's code against its data segment the way
// docs/Hardware/Imagination/PowerVrRogue.md section 11 describes the PDS (constants and buffer contents copied into the USC's common and unified
// stores, then a USC task started by DOUTU). The bit positions are typed here from the packing table of PowerVrRogue.PdsIsa.md, not taken from
// the generated header, so the model checks the encoder independently.
//
// Modelled: DOUT (DOUTD DMA, DOUTW 64-bit writes with the lower / upper / both halves, DOUTU, DOUTI: its source word recorded for a TSP
// model, ISSUE bit 63 counted as the last-issue flag), DDMAD (address = src2 + src0 * src1, any byte
// address: the dwords it fetches are the bytes from that address on), ADD32,
// ADD64, LIMM, IDIV, HALT, NOP, WDF, and the END flag. Anything else stops the run as an unknown instruction.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>

namespace fakepvr {

class FakePds {
 public:
  enum class Result { Halted, Ended, Unknown, BadOperand, BadMemory, StepLimit, DivideByZero };

  std::vector<uint32_t> constants = std::vector<uint32_t>(128, 0);
  std::vector<uint32_t> temps = std::vector<uint32_t>(32, 0);
  std::vector<uint32_t> ptemps = std::vector<uint32_t>(32, 0);
  std::vector<uint32_t> unified = std::vector<uint32_t>(8192, 0xCDCDCDCD);
  std::vector<uint32_t> common = std::vector<uint32_t>(8192, 0xCDCDCDCD);
  std::map<uint64_t, uint32_t> memory;   // GPU memory, dword-addressed by byte address
  bool dout_ext = false;

  // What the program did.
  std::vector<uint64_t> doutu;           // DOUTU source words in order
  std::vector<uint64_t> douti;           // DOUTI source words in order
  bool doutu_end = false;                // the last DOUTU carried END
  uint32_t last_issue_count = 0;         // DOUTD / DOUTW / DDMAD words with their last-issue flag
  bool last_issue_on_final = false;      // the final data write carried the flag
  uint32_t data_writes = 0;
  uint32_t steps = 0;

  Result run(const uint32_t* code, uint32_t words, uint32_t step_limit = 1000) {
    uint32_t pc = 0;
    while (pc < words) {
      if (++steps > step_limit) return Result::StepLimit;
      const uint32_t w = code[pc++];
      const uint32_t opc = w >> 28;
      if (opc == 0xF) {   // DOUT
        uint32_t c0, c1;
        if (dout_ext) {
          c0 = bits(w, 9, 3);
          c1 = bits(w, 17, 10);
        } else {
          c0 = bits(w, 14, 8);
          c1 = bits(w, 23, 16);
        }
        uint64_t s0;
        uint32_t s1;
        if (!read64(c0, &s0) || !read32(c1, &s1)) return Result::BadOperand;
        const uint32_t dst = bits(w, 2, 0);
        const bool end = bits(w, 26, 26) != 0;
        if (dst == 0) {   // DOUTD
          const uint64_t base = s0 & ((uint64_t{1} << 40) - 1);
          const uint32_t ao = bits(s1, 25, 13), count = bits(s1, 11, 0);
          std::vector<uint32_t>& store = bits(s1, 28, 28) ? common : unified;
          for (uint32_t k = 0; k < count; ++k) {
            auto it = memory.find(base + 4ull * k);
            if (it == memory.end() || ao + k >= store.size()) return Result::BadMemory;
            store[ao + k] = it->second;
          }
          note_write(s1 >> 31);
        } else if (dst == 1) {   // DOUTW
          const uint32_t ao = bits(s1, 25, 13), part = bits(s1, 2, 0);
          std::vector<uint32_t>& store = bits(s1, 28, 28) ? common : unified;
          if (ao + 1 >= store.size()) return Result::BadMemory;
          if (part == 0) store[ao] = uint32_t(s0);
          else if (part == 1) store[ao] = uint32_t(s0 >> 32);
          else if (part == 2) { store[ao] = uint32_t(s0); store[ao + 1] = uint32_t(s0 >> 32); }
          else return Result::Unknown;
          note_write(s1 >> 31);
        } else if (dst == 2) {   // DOUTU
          doutu.push_back(s0);
          doutu_end = end;
        } else if (dst == 4) {   // DOUTI
          douti.push_back(s0);
          note_write(static_cast<uint32_t>(s0 >> 63));
        } else {
          return Result::Unknown;
        }
        if (end) return Result::Ended;
        continue;
      }
      if (opc == 0xE) {   // DDMAD
        uint32_t s0, s1;
        uint64_t s2, s3;
        if (!read32(bits(w, 25, 18), &s0) || !temp32(bits(w, 17, 13), &s1) || !read64(bits(w, 12, 6), &s2) || bits(w, 5, 0) > 0x3F) {
          return Result::BadOperand;
        }
        const uint32_t ci = bits(w, 5, 0) * 2;
        s3 = constants[ci] | (uint64_t{constants[ci + 1]} << 32);
        const uint64_t base = s2 + uint64_t{s0} * s1;
        const uint32_t ao = bits32(s3, 25, 13), count = bits32(s3, 11, 0);
        std::vector<uint32_t>& store = bits32(s3, 28, 28) ? common : unified;
        // A byte-addressed DMA of `count` dwords: the bytes base .. base + 4 * count - 1, little-endian, from the dword-keyed memory.
        for (uint32_t k = 0; k < count; ++k) {
          uint32_t value = 0;
          if (!read_bytes(base + 4ull * k, &value) || ao + k >= store.size()) return Result::BadMemory;
          store[ao + k] = value;
        }
        note_write(bits32(s3, 31, 31));
        if (bits(w, 26, 26)) return Result::Ended;
        continue;
      }
      if (opc == 0x9) {   // ADD32: 24 sna, 21:14 src0, 13:6 src1, 5:0 dst (regs32tp)
        uint32_t a, b;
        if (!read32(bits(w, 21, 14), &a) || !read32(bits(w, 13, 6), &b)) return Result::BadOperand;
        if (!write32tp(bits(w, 5, 0), bits(w, 24, 24) ? a - b : a + b)) return Result::BadOperand;
        continue;
      }
      if (opc == 0x8) {   // ADD64: 24 sna, 18:12 src0, 11:5 src1, 4:0 dst (regs64tp)
        uint64_t a, b;
        if (!read64(bits(w, 18, 12), &a) || !read64(bits(w, 11, 5), &b)) return Result::BadOperand;
        if (!write64tp(bits(w, 4, 0), bits(w, 24, 24) ? a - b : a + b)) return Result::BadOperand;
        continue;
      }
      if (opc == 0xD) {
        const uint32_t op = bits(w, 26, 23);
        if (op == 0x6) return Result::Halted;
        if (op == 0xF || op == 0x2) continue;   // NOP, WDF
        if (op == 0x3) {   // LIMM: 22:18 dst (temp), 17:2 imm
          const uint32_t d = bits(w, 22, 18);
          temps[d] = bits(w, 17, 2);
          continue;
        }
        if (op == 0x9) {   // IDIV: 21:14 src0, 13:6 src1, 5:0 dst
          uint32_t a, b;
          if (!read32(bits(w, 21, 14), &a) || !read32(bits(w, 13, 6), &b)) return Result::BadOperand;
          if (b == 0) return Result::DivideByZero;
          if (!write32tp(bits(w, 5, 0), a / b)) return Result::BadOperand;
          continue;
        }
        return Result::Unknown;
      }
      return Result::Unknown;
    }
    return Result::Unknown;   // ran off the end without HALT
  }

  static uint32_t bits(uint32_t w, uint32_t high, uint32_t low) { return (w >> low) & ((high - low == 31) ? 0xFFFFFFFFu : ((1u << (high - low + 1)) - 1)); }
  static uint32_t bits32(uint64_t w, uint32_t high, uint32_t low) { return uint32_t((w >> low) & ((uint64_t{1} << (high - low + 1)) - 1)); }

 private:
  void note_write(uint32_t last) {
    ++data_writes;
    last_issue_count += last != 0;
    last_issue_on_final = last != 0;
  }
  // REGS32: CONST32 0x00..0x7F, TEMP32 0x80..0x9F, PTEMP32 0xC0..0xDF.
  bool read32(uint32_t code, uint32_t* out) const {
    if (code <= 0x7F) { *out = constants[code]; return true; }
    if (code >= 0x80 && code <= 0x9F) { *out = temps[code - 0x80]; return true; }
    if (code >= 0xC0 && code <= 0xDF) { *out = ptemps[code - 0xC0]; return true; }
    return false;
  }
  // The four bytes at any byte address, little-endian: one dword of `memory` when aligned, else the two dwords it straddles (both must exist).
  bool read_bytes(uint64_t address, uint32_t* out) const {
    const uint64_t aligned = address & ~uint64_t{3};
    const uint32_t shift = static_cast<uint32_t>(address & 3) * 8;
    auto low = memory.find(aligned);
    if (low == memory.end()) return false;
    if (shift == 0) {
      *out = low->second;
      return true;
    }
    auto high = memory.find(aligned + 4);
    if (high == memory.end()) return false;
    *out = (low->second >> shift) | (high->second << (32 - shift));
    return true;
  }
  bool temp32(uint32_t code, uint32_t* out) const {
    if (code > 0x1F) return false;
    *out = temps[code];
    return true;
  }
  // REGS64: CONST64 0x00..0x3F, TEMP64 0x40..0x4F, PTEMP64 0x60..0x6F; pairs of 32-bit registers.
  bool read64(uint32_t code, uint64_t* out) const {
    const std::vector<uint32_t>* bank = nullptr;
    uint32_t index = 0;
    if (code <= 0x3F) { bank = &constants; index = code * 2; }
    else if (code >= 0x40 && code <= 0x4F) { bank = &temps; index = (code - 0x40) * 2; }
    else if (code >= 0x60 && code <= 0x6F) { bank = &ptemps; index = (code - 0x60) * 2; }
    else return false;
    *out = (*bank)[index] | (uint64_t{(*bank)[index + 1]} << 32);
    return true;
  }
  // REGS32TP: TEMP32 0x00..0x1F, PTEMP32 0x20..0x3F.
  bool write32tp(uint32_t code, uint32_t value) {
    if (code <= 0x1F) { temps[code] = value; return true; }
    if (code <= 0x3F) { ptemps[code - 0x20] = value; return true; }
    return false;
  }
  // REGS64TP: TEMP64 0x00..0x0F, PTEMP64 0x10..0x1F.
  bool write64tp(uint32_t code, uint64_t value) {
    std::vector<uint32_t>& bank = code <= 0x0F ? temps : ptemps;
    if (code > 0x1F) return false;
    const uint32_t index = (code & 0xF) * 2;
    bank[index] = uint32_t(value);
    bank[index + 1] = uint32_t(value >> 32);
    return true;
  }
};

}  // namespace fakepvr
