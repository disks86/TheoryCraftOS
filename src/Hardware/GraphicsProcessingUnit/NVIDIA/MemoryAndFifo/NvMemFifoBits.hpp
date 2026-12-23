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

// Small building blocks of the NvMemFifo unit: a bit field of up to 64 bits inside a 64- or 128-bit entry (the generated headers describe
// every field with it), the value-to-name tables of the generated fault names, and bounds-checked little-endian loads and stores on views
// (instance memory, page tables, RAMFC and runlists are all little-endian words in memory the CPU sees through a view).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_memfifo {

// A field {low bit, width}. In a 128-bit entry (the dual PDE) the low bit may be 64 or more: place128/take128 handle both halves.
struct NvMemFifoField {
  uint8_t low = 0;
  uint8_t bits = 0;

  constexpr uint64_t max() const { return bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1; }
  // Within one 64-bit word (low + bits <= 64).
  constexpr uint64_t mask() const { return max() << low; }
  constexpr uint64_t place(uint64_t value) const { return (value & max()) << low; }
  constexpr uint64_t take(uint64_t word) const { return (word >> low) & max(); }
  constexpr bool fits(uint64_t value) const { return value <= max(); }
  // Within a 128-bit entry held as two quadwords (lo: bits 63:0, hi: bits 127:64). A field may not straddle bit 64 in the formats used
  // here; such a field takes and places nothing (checked by the generated-table test).
  constexpr bool in_high() const { return low >= 64; }
  constexpr bool straddles() const { return low < 64 && low + bits > 64; }
  constexpr void place128(uint64_t& lo, uint64_t& hi, uint64_t value) const {
    if (straddles()) return;
    if (in_high()) hi |= NvMemFifoField{static_cast<uint8_t>(low - 64), bits}.place(value);
    else lo |= place(value);
  }
  constexpr uint64_t take128(uint64_t lo, uint64_t hi) const {
    if (straddles()) return 0;
    return in_high() ? NvMemFifoField{static_cast<uint8_t>(low - 64), bits}.take(hi) : take(lo);
  }
};

// One named value of a generated enumeration, and a table of them.
struct NvMemFifoNameTable;
struct NvMemFifoName {
  uint32_t value;
  const char* name;
  const NvMemFifoNameTable* sub;   // NV50 VM-trap clients: the subclient table, else null
};
struct NvMemFifoNameTable {
  const NvMemFifoName* entries = nullptr;
  uint32_t count = 0;
  bool bitfield = false;           // entries are bit masks, not field values

  // The entry of an enum value, or null for a value the table does not list.
  constexpr const NvMemFifoName* find(uint32_t value) const {
    for (uint32_t i = 0; i < count; ++i) {
      if (entries[i].value == value) return &entries[i];
    }
    return nullptr;
  }
  // The name of an enum value, or "UNKNOWN".
  constexpr const char* name(uint32_t value) const {
    const NvMemFifoName* entry = find(value);
    return entry ? entry->name : "UNKNOWN";
  }
  // For a bitfield table: the bits of `value` that no entry names.
  constexpr uint32_t unnamed_bits(uint32_t value) const {
    uint32_t named = 0;
    for (uint32_t i = 0; i < count; ++i) named |= entries[i].value;
    return value & ~named;
  }
};

// Little-endian words at a byte offset of a view; false (and nothing written) when the word does not lie inside the view or the offset is
// not naturally aligned. The structures here are all naturally aligned, so a misaligned offset is a bug in the caller.
[[nodiscard]] inline bool nvmf_store32(ByteView view, uint64_t offset, uint32_t value) {
  if ((offset & 3) != 0 || offset > view.size() || view.size() - offset < 4) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) view[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}
[[nodiscard]] inline bool nvmf_load32(ConstByteView view, uint64_t offset, uint32_t* value) {
  if ((offset & 3) != 0 || offset > view.size() || view.size() - offset < 4) [[unlikely]] return false;
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) v |= uint32_t{view[offset + i]} << (8 * i);
  *value = v;
  return true;
}
[[nodiscard]] inline bool nvmf_store64(ByteView view, uint64_t offset, uint64_t value) {
  if ((offset & 7) != 0 || offset > view.size() || view.size() - offset < 8) [[unlikely]] return false;
  for (uint32_t i = 0; i < 8; ++i) view[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}
[[nodiscard]] inline bool nvmf_load64(ConstByteView view, uint64_t offset, uint64_t* value) {
  if ((offset & 7) != 0 || offset > view.size() || view.size() - offset < 8) [[unlikely]] return false;
  uint64_t v = 0;
  for (uint32_t i = 0; i < 8; ++i) v |= uint64_t{view[offset + i]} << (8 * i);
  *value = v;
  return true;
}

}  // namespace hardware::nv_memfifo
