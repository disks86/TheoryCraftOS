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

// Filling and reading the fields of the generated layouts (IntelGen8Packets.hpp, from docs/Hardware/Intel/Gen8Broadwell.Commands.md and
// .Structures.md). Gen8Pack writes into a dword view: each set() checks that the value fits the field (an unsigned value its width, a
// signed one its two's-complement range, an address its alignment: the bits below the field's low bit belong to other fields, Commands
// companion "How to read the tables"), and the first failure is kept, so a command is built with a chain of set() calls and checked
// once. Nothing outside the view is touched. gen8_field() reads a field back (the tests and the device model use it).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Packets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen8 {

// The field at `f` (offset by `base_bit`, for an array element), or 0 when it is not inside `dwords`.
uint64_t gen8_field(ArrayView<const uint32_t> dwords, pkt::Field f, uint32_t base_bit = 0);
// The same, sign-extended from the field's width.
int64_t gen8_field_signed(ArrayView<const uint32_t> dwords, pkt::Field f, uint32_t base_bit = 0);
// An address or offset field as the address it holds (the field shifted back to its low bit).
inline uint64_t gen8_field_address(ArrayView<const uint32_t> dwords, pkt::Field f, uint32_t base_bit = 0) {
  return gen8_field(dwords, f, base_bit) << (f.bit % 32u);
}

class Gen8Pack {
 public:
  // `base_bit`: where the structure starts in `dwords` (an element of an array: Array::first_dword x 32 + n x element_bits).
  explicit Gen8Pack(ArrayView<uint32_t> dwords, uint32_t base_bit = 0) : dwords_(dwords), base_(base_bit) {}

  // An unsigned value (Uint, Bool, Enum, Mbo, the raw bits of any field).
  Gen8Pack& set(pkt::Field f, uint64_t value);
  // A signed integer in the field's two's-complement range.
  Gen8Pack& set_signed(pkt::Field f, int64_t value);
  // An address or offset aligned to the field's low bit (bits below it are other fields); 48-bit canonical addresses are kept whole
  // when the field is 64 bits wide from its dword's bit 0 upward.
  Gen8Pack& set_address(pkt::Field f, uint64_t address);
  // The bits of a 32-bit float (a Float field of 32 bits).
  Gen8Pack& set_float(pkt::Field f, float value);
  // A fixed-point value (UFixed: unsigned, SFixed: two's complement) with the field's fraction bits, rounded to nearest; out of range fails.
  Gen8Pack& set_fixed(pkt::Field f, float value);

  bool ok() const { return ok_; }

 private:
  bool place(pkt::Field f, uint64_t bits);

  ArrayView<uint32_t> dwords_;
  uint32_t base_;
  bool ok_ = true;
};

}  // namespace hardware::intel_gen8
