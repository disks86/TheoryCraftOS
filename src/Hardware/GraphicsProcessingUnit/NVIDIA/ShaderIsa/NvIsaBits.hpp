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

// Bit fields of one NVIDIA instruction (docs/Hardware/Nvidia/ShaderIsa.md 6): 32 or 64 bits before Volta, 128 bits from Volta. Bit n of the
// instruction is bit n % 64 of 64-bit half n / 64 (equivalently bit n % 32 of 32-bit word n / 32, little-endian in memory), which is how every
// table of the document counts. A field may straddle the 64-bit boundary (the Volta source-1 field 63:32 does not, BRA's 81:34 does).
//
// Every write checks that the field lies inside the instruction and that the value fits; a failed write changes nothing and is remembered in
// ok(), so an encoder can write all fields and test once. A field written twice with overlapping bits is remembered as well (overlapped()):
// the encoders never do that on purpose, so the tests treat it as a bug.
#pragma once
#include <stdint.h>

namespace hardware::nv_isa {

class InstructionBits {
 public:
  constexpr InstructionBits() = default;
  explicit constexpr InstructionBits(uint32_t bits) : bits_(bits <= 128 ? bits : 0) {}

  constexpr uint32_t bits() const { return bits_; }
  constexpr uint64_t low() const { return word_[0]; }
  constexpr uint64_t high() const { return word_[1]; }
  constexpr uint32_t word32(uint32_t index) const { return index < 4 ? static_cast<uint32_t>(word_[index / 2] >> (32 * (index % 2))) : 0; }
  constexpr bool ok() const { return ok_; }
  constexpr bool overlapped() const { return overlapped_; }

  // The value of bits [start, start + width) (width 1-64); 0 for a field outside the instruction.
  constexpr uint64_t get(uint32_t start, uint32_t width) const {
    if (!inside(start, width)) return 0;
    uint64_t value = 0;
    for (uint32_t i = 0; i < width; ++i) value |= uint64_t{bit(start + i)} << i;
    return value;
  }
  constexpr bool get_bit(uint32_t bit_index) const { return bit_index < bits_ && bit(bit_index); }

  // Writes an unsigned value into [start, start + width). False (nothing written) when the field leaves the instruction or the value does
  // not fit.
  constexpr bool set(uint32_t start, uint32_t width, uint64_t value) {
    if (!inside(start, width) || (width < 64 && (value >> width) != 0)) [[unlikely]] return fail();
    for (uint32_t i = 0; i < width; ++i) put(start + i, ((value >> i) & 1) != 0);
    return true;
  }
  // Writes [hi:lo] as the document names it.
  constexpr bool set_range(uint32_t hi, uint32_t lo, uint64_t value) { return hi >= lo ? set(lo, hi - lo + 1, value) : fail(); }
  constexpr bool set_bit(uint32_t bit_index, bool value) { return set(bit_index, 1, value ? 1 : 0); }
  // A two's complement value that must fit `width` bits as a signed number.
  constexpr bool set_signed(uint32_t start, uint32_t width, int64_t value) {
    if (width == 0 || width > 64) [[unlikely]] return fail();
    if (width < 64) {
      const int64_t limit = int64_t{1} << (width - 1);
      if (value < -limit || value >= limit) [[unlikely]] return fail();
    }
    const uint64_t mask = width == 64 ? ~uint64_t{0} : (uint64_t{1} << width) - 1;
    return set(start, width, static_cast<uint64_t>(value) & mask);
  }
  // A value split over two fields: its low `width1` bits go to the first field, the rest to the second (bitview's split-field rule). The
  // value must fit width1 + width2 bits, unsigned.
  constexpr bool set_split(uint32_t start1, uint32_t width1, uint32_t start2, uint32_t width2, uint64_t value) {
    if (width1 == 0 || width1 >= 64 || width2 == 0 || width1 + width2 > 64) [[unlikely]] return fail();
    if (width1 + width2 < 64 && (value >> (width1 + width2)) != 0) [[unlikely]] return fail();
    if (!inside(start1, width1) || !inside(start2, width2)) [[unlikely]] return fail();
    const uint64_t low_mask = (uint64_t{1} << width1) - 1;
    return set(start1, width1, value & low_mask) && set(start2, width2, value >> width1);
  }
  // Flips a bit that is already part of a written field (codegen's post-encoding adjustments, document 6.7); it does not count as a new write.
  constexpr bool flip(uint32_t bit_index) {
    if (bit_index >= bits_) [[unlikely]] return fail();
    word_[bit_index / 64] ^= uint64_t{1} << (bit_index % 64);
    return true;
  }

 private:
  constexpr bool inside(uint32_t start, uint32_t width) const { return width >= 1 && width <= 64 && start < bits_ && width <= bits_ - start; }
  constexpr bool bit(uint32_t index) const { return ((word_[index / 64] >> (index % 64)) & 1) != 0; }
  constexpr void put(uint32_t index, bool value) {
    const uint64_t mask = uint64_t{1} << (index % 64);
    if ((written_[index / 64] & mask) != 0) overlapped_ = true;
    written_[index / 64] |= mask;
    word_[index / 64] = value ? (word_[index / 64] | mask) : (word_[index / 64] & ~mask);
  }
  constexpr bool fail() {
    ok_ = false;
    return false;
  }

  uint64_t word_[2] = {0, 0};
  uint64_t written_[2] = {0, 0};
  uint32_t bits_ = 0;
  bool ok_ = true;
  bool overlapped_ = false;
};

}  // namespace hardware::nv_isa
