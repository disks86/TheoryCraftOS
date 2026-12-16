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

// The variable-length integers map files are made of (the ones of Protocol Buffers): seven bits per byte, the lowest first, the top bit set on all but the last.
#pragma once
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace maps {

// False at the end of the data, and for one that does not fit 64 bits.
[[nodiscard]] inline bool read_varint(ByteReader& in, uint64_t* out) {
  uint64_t value = 0;
  for (uint32_t shift = 0; shift < 64; shift += 7) {
    const uint8_t byte = in.u8();
    if (!in.ok() || (shift == 63 && byte > 1)) [[unlikely]] return false;
    value |= uint64_t{byte & 0x7Fu} << shift;
    if (byte < 0x80) {
      *out = value;
      return true;
    }
  }
  return false;
}

[[nodiscard]] inline bool write_varint(uint64_t value, ByteBuffer* out) {
  for (; value >= 0x80; value >>= 7)
    if (!out->put8(static_cast<uint8_t>(value | 0x80))) [[unlikely]] return false;
  return out->put8(static_cast<uint8_t>(value));
}

// Signed numbers are written with the sign in the lowest bit.
constexpr int64_t unzigzag(uint64_t v) { return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1); }

}  // namespace maps
