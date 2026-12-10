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

#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {

// Decodes LZO1X data (what lzo1x_decompress_safe() accepts, from any of the lzo1x_1 ... lzo1x_999 compressors; what
// squashfs "lzo" stores), appending to `out`. The input must end exactly with the end marker. False - with `out`
// unchanged - on corrupt or truncated data, trailing bytes, or output past `max_output` bytes. The kernel's LZO-RLE
// variant (a stream starting 0x11 followed by a version byte) is not accepted.
[[nodiscard]] bool lzo1x_decompress(ConstByteView in, ByteBuffer* out, uint64_t max_output);

// Compresses independent messages into LZO1X-1 streams (the algorithm of liblzo2's lzo1x_1_compress() and the Linux kernel's
// lzo1x_1_compress() without its LZO-RLE extension: literal runs and M2/M3/M4 matches up to 48 KiB back, the last 20 bytes as
// literals, then the end marker 11 00 00), which liblzo2's lzo1x_decompress_safe() and lzo1x_decompress() above take, with no
// allocation per call beyond the output: the hash table is this object's own. Messages of at most kMaxInput bytes; one at a time.
class Lzo1xCompressor {
 public:
  static constexpr uint32_t kMaxInput = 65535;
  // `in` as one stream into `out` (cleared first). False if `in` is too large or memory ran out. An empty message gives just the end
  // marker 11 00 00. The output is never longer than in.size() + in.size() / 16 + 64 + 3 bytes (liblzo's bound for LZO1X).
  [[nodiscard]] bool compress(ConstByteView in, ByteBuffer* out);

 private:
  static constexpr uint32_t kHashBits = 13;
  uint16_t table_[1u << kHashBits];   // position of the last 4 bytes with each hash (0 at first: a candidate checked like any other)
};

}  // namespace media
