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

// A command table's parameter space (docs/Hardware/AMD/AtomBios.md 8.7): a zeroed buffer of the table's _PS_ALLOCATION size, filled by
// structure field (the generated AtomField / AtomBits descriptors) and read back by field after the run, since outputs overlay the inputs.
//
// The interpreter sees the PS as dwords whose byte n is bits 8n..8n+7 of the value (8.5.3), so byte offsets are mapped onto the dword values,
// independent of host byte order. A field that does not fit the buffer is a programming error of the caller: it is not written, and ok()
// turns false so that the call fails with BadArgument instead of running the table with a half-filled PS.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomField.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_atom {

template <uint32_t Bytes>
class AtomParams {
 public:
  static_assert(Bytes > 0, "a parameter space holds at least one byte");
  static constexpr uint32_t kWords = (Bytes + 3) / 4;

  void set(AtomField f, uint32_t value) {
    if (f.bytes != 1 && f.bytes != 2 && f.bytes != 4) [[unlikely]] {
      ok_ = false;
      return;
    }
    if (uint64_t{f.offset} + f.bytes > uint64_t{kWords} * 4) [[unlikely]] {
      ok_ = false;
      return;
    }
    for (uint32_t i = 0; i < f.bytes; ++i) put_byte(f.offset + i, static_cast<uint8_t>(value >> (8 * i)));
  }
  // A bit field inside its 32-bit little-endian storage unit: the other bits of the unit keep their values.
  void set(AtomBits b, uint32_t value) {
    const AtomField unit{b.offset, 4};
    if (uint64_t{b.offset} + 4 > uint64_t{kWords} * 4) [[unlikely]] {
      ok_ = false;
      return;
    }
    set(unit, (get(unit) & ~b.mask()) | b.place(value));
  }
  uint32_t get(AtomField f) const {
    if (f.bytes == 0 || f.bytes > 4 || uint64_t{f.offset} + f.bytes > uint64_t{kWords} * 4) [[unlikely]] return 0;
    uint32_t v = 0;
    for (uint32_t i = 0; i < f.bytes; ++i) v |= uint32_t{byte(f.offset + i)} << (8 * i);
    return v;
  }
  uint32_t get(AtomBits b) const { return b.take(get(AtomField{b.offset, 4})); }

  uint32_t& word(uint32_t index) { return words_[index < kWords ? index : 0]; }
  uint32_t word(uint32_t index) const { return index < kWords ? words_[index] : 0; }
  bool ok() const { return ok_; }
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(words_, kWords); }

 private:
  uint8_t byte(uint32_t offset) const { return static_cast<uint8_t>(words_[offset / 4] >> (8 * (offset % 4))); }
  void put_byte(uint32_t offset, uint8_t value) {
    const uint32_t shift = 8 * (offset % 4);
    uint32_t& w = words_[offset / 4];
    w = (w & ~(0xFFu << shift)) | (uint32_t{value} << shift);
  }

  uint32_t words_[kWords] = {};
  bool ok_ = true;
};

}  // namespace hardware::amd_atom
