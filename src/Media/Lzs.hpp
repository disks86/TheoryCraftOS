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

// LZS (Stac, ANSI X3.241-1994) as IPComp (RFC 2395) and PPP (RFC 1967) carry it: a 2048-byte sliding window, no entropy coding. The bit
// stream, most significant bit first:
//
//   literal      0 bbbbbbbb
//   match        1 offset length        offset (1-2047 bytes back): 1 ooooooo (below 128) or 0 ooooooooooo
//   end marker   1 1 0000000            (the 7-bit offset 0), then zero bits to the next byte
//
//   length       2: 00   3: 01   4: 10   5: 1100   6: 1101   7: 1110
//                8 and more: 1111, then nibbles: each 1111 adds 15 and another follows; the last (0000-1110) adds itself to 8
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {

// Compresses independent messages (each its own history, ended by an end marker: what IPComp sends) with no allocation per call: the hash
// chains are this object's own. One message at a time.
class LzsCompressor {
 public:
  static constexpr uint32_t kMaxInput = 16384, kWindow = 2047;
  // Compresses `in` (at most kMaxInput bytes) into `out` (cleared first). `level` 1 to 9 searches harder. False if `in` is too large or
  // memory ran out.
  [[nodiscard]] bool compress(ConstByteView in, ByteBuffer* out, uint32_t level = 6);

 private:
  static constexpr uint32_t kHashBits = 12, kNone = 0xFFFF;
  uint16_t head_[1u << kHashBits];
  uint16_t chain_[kMaxInput];
};

// Decompresses one LZS block (up to its end marker; what follows it, padding, is ignored), appending to `out`. Matches may only reach back
// into what this call wrote. False - with `out` unchanged - if the data ends before the end marker, a match reaches before the start, an
// offset is 0 in its 11-bit form, or the output would pass `max_output` bytes.
[[nodiscard]] bool lzs_decompress(ConstByteView in, ByteBuffer* out, uint64_t max_output);

}  // namespace media
