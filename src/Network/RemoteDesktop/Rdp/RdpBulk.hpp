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

// RDP bulk data decompression (MS-RDPBCGR 3.1.8, MS-RDPEGDI 3.1.8), the receiving side of what a server compresses its updates and its
// virtual channel data with:
//  - RDP 4.0 (PACKET_COMPR_TYPE_8K): MPPC with an 8 KB history (MS-RDPBCGR 3.1.8.4.1);
//  - RDP 5.0 (PACKET_COMPR_TYPE_64K): MPPC with a 64 KB history and the longer offsets and lengths (3.1.8.4.2);
//  - RDP 6.0 (PACKET_COMPR_TYPE_RDP6, "NCRUSH"): LZ77 over a 64 KB history with an offset cache of four, Huffman coded with the fixed
//    tables of MS-RDPEGDI 3.1.8.1.4 (least significant bit first, ended by the EOS code);
//  - RDP 6.1 (PACKET_COMPR_TYPE_RDP61, "XCRUSH"): matches against a 2,000,000-byte history (RDP61_COMPRESSED_DATA, MS-RDPEGDI 2.2.2.4.1),
//    optionally inside RDP 5.0 compression (L1_INNER_COMPRESSION: the level-2 compressor is RDP 5.0, as MS-RDPEGDI 3.1.8.2.3 says).
//
// The flags byte is the share data header's compressedType, the fast-path compressionFlags, or the top byte of a channel PDU's flags shifted
// down by 16 (CompressionTypeMask in the low nibble, PACKET_COMPRESSED 0x20, PACKET_AT_FRONT 0x40, PACKET_FLUSHED 0x80). PACKET_FLUSHED
// is applied first (the history filled with zeros, the offset and the offset cache reset), then PACKET_AT_FRONT, then the data is decompressed
// if PACKET_COMPRESSED is set (otherwise it is passed through as it is). The history of each format is allocated the first time that format
// is used. A decompressor whose input was corrupt stays usable: the server's next PACKET_FLUSHED brings both ends back in step, but until then
// the data that comes out may be wrong, so the session fails the connection instead (as Windows does).
#pragma once
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace network::remote::rdp {

namespace bulk {
constexpr uint8_t kTypeMask = 0x0F;
constexpr uint8_t kType8K = 0x0, kType64K = 0x1, kTypeRdp6 = 0x2, kTypeRdp61 = 0x3;
constexpr uint8_t kCompressed = 0x20, kAtFront = 0x40, kFlushed = 0x80;
// RDP 6.1 level-1 flags (MS-RDPEGDI 2.2.2.4.1).
constexpr uint8_t kL1Compressed = 0x01, kL1NoCompression = 0x02, kL1AtFront = 0x04, kL1InnerCompression = 0x10;

constexpr uint32_t kHistory8K = 8192, kHistory64K = 65536, kHistoryRdp61 = 2000000;

// The RDP 6.0 code tables (MS-RDPEGDI 3.1.8.1.4.1 and 3.1.8.1.4.2), also for the tests' reference compressor.

// MS-RDPEGDI 3.1.8.1.4.1 Table 1 and Table 2: 0-255 literals, 256 the end of the stream, 257-288 a copy offset (the index into the copy-offset
// tables + 257), 289-292 one of the four cached offsets. The specification's table lists 293 codes; the canonical code its lengths make leaves
// one 13-bit code (0x1FFF, symbol 293) that no encoder sends: it is in the table so that the code is complete, and decoding it is an error.
inline constexpr uint8_t kLecLengths[294] = {
    6,  6,  6,  7,  7,  7,  7,  7,  7,  7,  7,  8,  8,  8,  8,  8,  8,  8,  9,  8,  9,  9,  9,  9,  8,  8,  9,  9,  9,  9,  9,  9,
    8,  9,  9,  10, 9,  9,  9,  9,  9,  9,  9,  10, 9,  10, 10, 10, 9,  9,  10, 9,  10, 9,  10, 9,  9,  9,  10, 10, 9,  10, 9,  9,
    8,  9,  9,  9,  9,  10, 10, 10, 9,  9,  10, 10, 10, 10, 10, 10, 9,  9,  10, 10, 10, 10, 10, 10, 10, 9,  10, 10, 10, 10, 10, 10,
    8,  10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 9,  10, 10, 10, 10, 10, 10, 10, 9,  10, 10, 10, 10, 10, 10, 9,
    7,  9,  9,  10, 9,  10, 10, 10, 9,  10, 10, 10, 10, 10, 10, 10, 9,  10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
    10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 13, 10, 10, 10, 10, 10, 10, 11, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
    9,  10, 10, 10, 10, 10, 9,  10, 10, 10, 10, 10, 9,  10, 10, 10, 9,  10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
    9,  10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 9,  10, 8,  9,  9,  10, 9,  10, 10, 10, 9,  10, 10, 10, 9,  9,  8,  7,
    13, 13, 7,  7,  10, 7,  7,  6,  6,  6,  6,  5,  6,  6,  6,  5,  6,  5,  6,  6,  6,  6,  6,  6,  6,  6,  6,  6,  6,  6,  6,  6,
    8,  5,  6,  7,  7,  13};

inline constexpr uint16_t kLecCodes[294] = {
    0x0004, 0x0024, 0x0014, 0x0011, 0x0051, 0x0031, 0x0071, 0x0009, 0x0049, 0x0029, 0x0069, 0x0015, 0x0095, 0x0055, 0x00d5, 0x0035,
    0x00b5, 0x0075, 0x001d, 0x00f5, 0x011d, 0x009d, 0x019d, 0x005d, 0x000d, 0x008d, 0x015d, 0x00dd, 0x01dd, 0x003d, 0x013d, 0x00bd,
    0x004d, 0x01bd, 0x007d, 0x006b, 0x017d, 0x00fd, 0x01fd, 0x0003, 0x0103, 0x0083, 0x0183, 0x026b, 0x0043, 0x016b, 0x036b, 0x00eb,
    0x0143, 0x00c3, 0x02eb, 0x01c3, 0x01eb, 0x0023, 0x03eb, 0x0123, 0x00a3, 0x01a3, 0x001b, 0x021b, 0x0063, 0x011b, 0x0163, 0x00e3,
    0x00cd, 0x01e3, 0x0013, 0x0113, 0x0093, 0x031b, 0x009b, 0x029b, 0x0193, 0x0053, 0x019b, 0x039b, 0x005b, 0x025b, 0x015b, 0x035b,
    0x0153, 0x00d3, 0x00db, 0x02db, 0x01db, 0x03db, 0x003b, 0x023b, 0x013b, 0x01d3, 0x033b, 0x00bb, 0x02bb, 0x01bb, 0x03bb, 0x007b,
    0x002d, 0x027b, 0x017b, 0x037b, 0x00fb, 0x02fb, 0x01fb, 0x03fb, 0x0007, 0x0207, 0x0107, 0x0307, 0x0087, 0x0287, 0x0187, 0x0387,
    0x0033, 0x0047, 0x0247, 0x0147, 0x0347, 0x00c7, 0x02c7, 0x01c7, 0x0133, 0x03c7, 0x0027, 0x0227, 0x0127, 0x0327, 0x00a7, 0x00b3,
    0x0019, 0x01b3, 0x0073, 0x02a7, 0x0173, 0x01a7, 0x03a7, 0x0067, 0x00f3, 0x0267, 0x0167, 0x0367, 0x00e7, 0x02e7, 0x01e7, 0x03e7,
    0x01f3, 0x0017, 0x0217, 0x0117, 0x0317, 0x0097, 0x0297, 0x0197, 0x0397, 0x0057, 0x0257, 0x0157, 0x0357, 0x00d7, 0x02d7, 0x01d7,
    0x03d7, 0x0037, 0x0237, 0x0137, 0x0337, 0x00b7, 0x02b7, 0x01b7, 0x03b7, 0x0077, 0x0277, 0x07ff, 0x0177, 0x0377, 0x00f7, 0x02f7,
    0x01f7, 0x03f7, 0x03ff, 0x000f, 0x020f, 0x010f, 0x030f, 0x008f, 0x028f, 0x018f, 0x038f, 0x004f, 0x024f, 0x014f, 0x034f, 0x00cf,
    0x000b, 0x02cf, 0x01cf, 0x03cf, 0x002f, 0x022f, 0x010b, 0x012f, 0x032f, 0x00af, 0x02af, 0x01af, 0x008b, 0x03af, 0x006f, 0x026f,
    0x018b, 0x016f, 0x036f, 0x00ef, 0x02ef, 0x01ef, 0x03ef, 0x001f, 0x021f, 0x011f, 0x031f, 0x009f, 0x029f, 0x019f, 0x039f, 0x005f,
    0x004b, 0x025f, 0x015f, 0x035f, 0x00df, 0x02df, 0x01df, 0x03df, 0x003f, 0x023f, 0x013f, 0x033f, 0x00bf, 0x02bf, 0x014b, 0x01bf,
    0x00ad, 0x00cb, 0x01cb, 0x03bf, 0x002b, 0x007f, 0x027f, 0x017f, 0x012b, 0x037f, 0x00ff, 0x02ff, 0x00ab, 0x01ab, 0x006d, 0x0059,
    0x17ff, 0x0fff, 0x0039, 0x0079, 0x01ff, 0x0005, 0x0045, 0x0034, 0x000c, 0x002c, 0x001c, 0x0000, 0x003c, 0x0002, 0x0022, 0x0010,
    0x0012, 0x0008, 0x0032, 0x000a, 0x002a, 0x001a, 0x003a, 0x0006, 0x0026, 0x0016, 0x0036, 0x000e, 0x002e, 0x001e, 0x003e, 0x0001,
    0x00ed, 0x0018, 0x0021, 0x0025, 0x0065, 0x1fff};

// MS-RDPEGDI 3.1.8.1.4.2 Tables 4 and 5.
inline constexpr uint8_t kLomLengths[32] = {4, 2, 3, 4, 3, 4, 4, 5, 4, 5, 5, 6, 6, 7, 7, 8, 7, 8, 8, 9, 9, 8, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
inline constexpr uint16_t kLomCodes[32] = {0x0001, 0x0000, 0x0002, 0x0009, 0x0006, 0x0005, 0x000d, 0x000b, 0x0003, 0x001b, 0x0007,
                                0x0017, 0x0037, 0x000f, 0x004f, 0x006f, 0x002f, 0x00ef, 0x001f, 0x005f, 0x015f, 0x009f,
                                0x00df, 0x01df, 0x003f, 0x013f, 0x00bf, 0x01bf, 0x007f, 0x017f, 0x00ff, 0x01ff};

// Table 3 and Table 6.
inline constexpr uint8_t kCopyOffsetBits[32] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14};
inline constexpr uint32_t kCopyOffsetBase[32] = {1,    2,    3,    4,    5,    7,     9,     13,    17,    25,    33,    49,    65,    97,    129,   193,
                                      257,  385,  513,  769,  1025, 1537,  2049,  3073,  4097,  6145,  8193,  12289, 16385, 24577, 32769, 49153};
inline constexpr uint8_t kLomBits[30] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 6, 6, 8, 8, 14, 14};
inline constexpr uint16_t kLomBase[30] = {2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 14, 16, 18, 22, 26, 30, 34, 42, 50, 58, 66, 82, 98, 114, 130, 194, 258, 514, 2, 2};

}  // namespace bulk

class BulkDecompressor {
 public:
  explicit BulkDecompressor(allocators::IAllocator& allocator);
  BulkDecompressor(const BulkDecompressor&) = delete;
  BulkDecompressor& operator=(const BulkDecompressor&) = delete;

  enum class Status : uint8_t { Ok, Corrupt, OutOfMemory };
  // Decompresses one packet. `out` is the packet's data: a view into the history (or `in` itself for data that is not compressed), valid
  // until the next call. Corrupt: not valid for the format (an unknown type, a code that does not exist, a copy from outside the history,
  // more data than the history holds, an RDP 6.0 stream without its end).
  [[nodiscard]] Status decompress(uint8_t flags, ConstByteView in, ConstByteView* out);
  // Forgets every history, as for a new connection (a redirection or a reconnection starts the compression over).
  void reset();

 private:
  struct Mppc {
    explicit Mppc(allocators::IAllocator& allocator) : history(allocator) {}
    List<uint8_t> history;   // (8 KB or 64 KB: the size is that of the type last used)
    uint32_t offset = 0;
    uint8_t type = 0xFF;
  };
  [[nodiscard]] Status mppc(Mppc& state, uint8_t flags, ConstByteView in, ConstByteView* out);
  [[nodiscard]] Status ncrush(uint8_t flags, ConstByteView in, ConstByteView* out);
  [[nodiscard]] Status xcrush(uint8_t flags, ConstByteView in, ConstByteView* out);
  [[nodiscard]] Status xcrush_level1(uint8_t flags, ConstByteView in, ConstByteView* out);

  Mppc mppc_;          // RDP 4.0 and 5.0
  Mppc inner_;         // RDP 6.1's level 2 (RDP 5.0)
  List<uint8_t> ncrush_history_;
  uint32_t ncrush_offset_ = 0;
  uint32_t offset_cache_[4] = {};
  List<uint8_t> xcrush_history_;
  uint32_t xcrush_offset_ = 0;
};

}  // namespace network::remote::rdp
