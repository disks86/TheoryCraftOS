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

// LZJH: ITU-T V.44 (11/2000) in its packet method (Annex B.1), as IPComp carries it (RFC 3051). Every message is compressed on its own:
// the dictionary starts empty (7.5.1, 7.5.2), the message itself is the history, there are 1525 codewords (4 to 1524; 0 to 3 are the
// control codes ETM, FLUSH, STEPUP, REINIT) and strings of at most 255 characters (B.1.2), and the message ends with FLUSH and zero bits
// to the next octet (RFC 3051 2.3). Codes are packed least significant bit first (6.6), each behind a prefix (Table 5):
//
//                      after a codeword    otherwise
//   codeword, control  1 + C2 bits         1 + C2 bits         C2 starts at 6; STEPUP before a codeword >= 2^C2 widens it (7.11.2)
//   ordinal            00 + C5 bits        0 + C5 bits         C5 starts at 7; STEPUP before the first ordinal > 127 makes it 8 (7.11.1)
//   string extension   01 + length         -                   1: 1, 2-4: 0 + 2 bits (n - 1), 5-12: 0 00 0 + 3 bits (n - 5),
//                                                              13-253: 0 00 1 + 8 bits (n - 13) (Tables 3 and 4, N7 = 255)
//
// A codeword names a string the decoder made earlier: each code after an ordinal or a codeword adds that string plus the code's first
// character, and an extension adds the codeword's string plus the extension (Table 2). The encoder walks the tree of string-segments
// of 6.2.1 (a root per character, segments linked down and sideways); the decoder keeps where each string ends and how long it is (6.2.2).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {

// The packet-method parameters (V.44 B.1.2) and the operating constants they imply (Table 11).
inline constexpr uint32_t kLzjhCodewords = 1525;      // N2: codewords, control codes included
inline constexpr uint32_t kLzjhFirstCodeword = 4;     // N5
inline constexpr uint32_t kLzjhMaxString = 255;       // N7
inline constexpr uint32_t kLzjhMaxCodewordBits = 11;  // N1: the bits of N2 - 1

// Compresses independent messages with no allocation per call: the node tree is this object's own (about 12 KiB). One message at a time.
class LzjhCompressor {
 public:
  static constexpr uint32_t kMaxInput = 65535;
  // Compresses `in` (at most kMaxInput bytes) into `out` (cleared first). False if `in` is too large or memory ran out.
  [[nodiscard]] bool compress(ConstByteView in, ByteBuffer* out);

 private:
  // A string-segment (6.2.1): `length` characters of the message from `position`, linked to the segments that follow it (down) and to
  // the next one at its own level (side). 0 links nowhere (codewords start at 4). `first` repeats the segment's first character so that
  // a search along the side links touches only the nodes.
  struct Node {
    uint16_t position, down, side;
    uint8_t length, first;
  };
  static_assert(sizeof(Node) == 8);
  uint16_t root_[256];
  Node node_[kLzjhCodewords];
};

// Decompresses one LZJH message (up to its FLUSH; what follows, padding, is ignored), appending to `out`. A message that begins with ETM
// carries its data uncompressed from the next octet (V.44 Annex B). False - with `out` unchanged - if the data ends before FLUSH, a
// codeword is greater than the next one to be made (or equal to it when no string is being made), a STEPUP would widen codewords past
// 11 bits or ordinals past 8, an extension would make a string longer than 255, ETM comes after the first code, or the output would
// pass `max_output` bytes. REINIT empties the dictionary (7.12). The string collection is this object's own (about 7.5 KiB).
class LzjhDecompressor {
 public:
  [[nodiscard]] bool decompress(ConstByteView in, ByteBuffer* out, uint64_t max_output);

 private:
  uint32_t end_[kLzjhCodewords];     // each string's last character, as an offset into this call's output
  uint8_t length_[kLzjhCodewords];   // and its length (2 to 255)
};

}  // namespace media
