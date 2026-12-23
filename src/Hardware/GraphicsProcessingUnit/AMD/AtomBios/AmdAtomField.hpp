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

// The two field descriptors the generated layout headers (AmdAtomLayout*.hpp) are written in.
#pragma once
#include <stdint.h>

namespace hardware::amd_atom {

// A whole field of a byte-packed structure: its byte offset from the start of the structure and its size in bytes.
struct AtomField {
  uint32_t offset;
  uint32_t bytes;
  constexpr uint32_t end() const { return offset + bytes; }
};

// A bit field: the byte offset of its storage unit, then its low bit and width counted from bit 0 of that little-endian unit.
struct AtomBits {
  uint32_t offset;
  uint32_t shift;
  uint32_t bits;
  constexpr uint32_t mask() const { return bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u) << shift; }
  constexpr uint32_t take(uint32_t unit) const { return (unit & mask()) >> shift; }
  constexpr uint32_t place(uint32_t value) const { return (value << shift) & mask(); }
};

}  // namespace hardware::amd_atom
