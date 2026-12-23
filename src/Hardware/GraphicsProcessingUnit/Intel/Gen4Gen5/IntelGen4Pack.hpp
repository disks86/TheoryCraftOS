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

// Packing values into the fields of the generated IntelGen4Commands.hpp, for one generation.
//
// A Packer writes into a dword view and remembers the first failure, so an encoder sets every field and checks ok() once:
//  - set(field, value): the value must fit the field's width; a field the generation lacks accepts only 0 (nothing is written);
//  - address(field, address): an "address" or "offset" field, whose low bits belong to other fields: the address must be aligned to the
//    field's shift and fit above it; it is ORed in as is;
//  - raw(dword, value): a whole dword (floats as bit patterns, embedded structures).
// Nothing is written outside the view.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Commands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen4 {

// Index of a generation in the generated per-generation arrays.
enum class GenIndex : uint8_t { Gen4 = 0, G4x = 1, Ironlake = 2 };
inline constexpr uint32_t gen_slot(GenIndex g) { return static_cast<uint32_t>(g); }

inline constexpr bool field_present(const GenField& f, GenIndex g) { return f.at[gen_slot(g)].bits != 0; }

class Packer {
 public:
  Packer(ArrayView<uint32_t> dwords, GenIndex gen) : dwords_(dwords), gen_(gen) {}

  Packer& set(const GenField& f, uint64_t value) {
    const FieldAt& at = f.at[gen_slot(gen_)];
    if (at.bits == 0) {
      if (value != 0) [[unlikely]] failed_ = true;
      return *this;
    }
    if (at.bits < 64 && (value >> at.bits) != 0) [[unlikely]] {
      failed_ = true;
      return *this;
    }
    place(at, value);
    return *this;
  }
  // A signed field (two's complement in the field's width).
  Packer& set_signed(const GenField& f, int64_t value) {
    const FieldAt& at = f.at[gen_slot(gen_)];
    if (at.bits == 0 || at.bits >= 64) [[unlikely]] {
      failed_ |= value != 0 || at.bits >= 64;
      return *this;
    }
    const int64_t low = -(int64_t{1} << (at.bits - 1));
    const int64_t high = (int64_t{1} << (at.bits - 1)) - 1;
    if (value < low || value > high) [[unlikely]] {
      failed_ = true;
      return *this;
    }
    place(at, static_cast<uint64_t>(value) & ((uint64_t{1} << at.bits) - 1));
    return *this;
  }
  Packer& flag(const GenField& f, bool value) { return set(f, value ? 1 : 0); }
  Packer& address(const GenField& f, uint64_t address) {
    const FieldAt& at = f.at[gen_slot(gen_)];
    if (at.bits == 0) {
      if (address != 0) [[unlikely]] failed_ = true;
      return *this;
    }
    const uint32_t top = at.shift + at.bits;
    const uint64_t low_mask = (uint64_t{1} << at.shift) - 1;
    if ((address & low_mask) != 0 || (top < 64 && (address >> top) != 0) || at.bits > 32) [[unlikely]] {
      failed_ = true;
      return *this;
    }
    if (!dwords_.in_range(at.dword)) [[unlikely]] {
      failed_ = true;
      return *this;
    }
    dwords_[at.dword] |= static_cast<uint32_t>(address);
    return *this;
  }
  Packer& raw(uint32_t dword, uint32_t value) {
    if (!dwords_.in_range(dword)) [[unlikely]] {
      failed_ = true;
      return *this;
    }
    dwords_[dword] = value;
    return *this;
  }
  Packer& fail() {
    failed_ = true;
    return *this;
  }

  [[nodiscard]] bool ok() const { return !failed_; }
  GenIndex gen() const { return gen_; }

 private:
  void place(const FieldAt& at, uint64_t value) {
    if (at.bits > 32) {
      // A 64-bit quantity from bit 0 of its first dword, low dword first.
      if (at.shift != 0 || !dwords_.in_range(at.dword + 1u)) [[unlikely]] {
        failed_ = true;
        return;
      }
      dwords_[at.dword] = static_cast<uint32_t>(value);
      dwords_[at.dword + 1u] = static_cast<uint32_t>(value >> 32);
      return;
    }
    if (!dwords_.in_range(at.dword)) [[unlikely]] {
      failed_ = true;
      return;
    }
    const uint32_t mask = (at.bits == 32 ? ~uint32_t{0} : ((uint32_t{1} << at.bits) - 1u)) << at.shift;
    dwords_[at.dword] = (dwords_[at.dword] & ~mask) | ((static_cast<uint32_t>(value) << at.shift) & mask);
  }

  ArrayView<uint32_t> dwords_;
  GenIndex gen_;
  bool failed_ = false;
};

// Reads a field back (tests, validators). 0 for a field the generation lacks or outside the view.
inline uint64_t unpack(ArrayView<const uint32_t> dwords, GenIndex gen, const GenField& f) {
  const FieldAt& at = f.at[gen_slot(gen)];
  if (at.bits == 0 || !dwords.in_range(at.dword)) return 0;
  if (at.bits > 32) {
    if (!dwords.in_range(at.dword + 1u)) return 0;
    return uint64_t{dwords[at.dword]} | (uint64_t{dwords[at.dword + 1u]} << 32);
  }
  const uint32_t mask = at.bits == 32 ? ~uint32_t{0} : ((uint32_t{1} << at.bits) - 1u);
  return (dwords[at.dword] >> at.shift) & mask;
}

}  // namespace hardware::intel_gen4
