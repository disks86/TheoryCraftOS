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

// Command streams for the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 10.4 "Method header words") and the copy engine's class 85b5
// (13.6): a bounds-checked pushbuffer writer with the increasing, non-increasing and long non-increasing headers, and the method
// sequence of one copy, every value checked against its field so that the microcode never answers INVALID_BITFIELD, with the tile
// shifts the microcode derives from TILE_MODE.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv50 {

// ---- Pushbuffer (10.4) ----

class Nv50PushBuffer {
 public:
  static constexpr uint32_t kMaxCount = 2047;          // the 11-bit count of the short headers
  static constexpr uint32_t kMaxLongCount = 0xffffff;  // the 24-bit count word of the long non-increasing header

  explicit Nv50PushBuffer(ArrayView<uint32_t> words) : words_(words) {}

  // Increasing: data[i] goes to method + 4 i. False (nothing written, overflowed() set) when it does not fit, the count is 0 or above
  // 2047, the subchannel above 7, or the method misaligned / beyond 0x1ffc (or the last one beyond it).
  [[nodiscard]] bool increasing(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data);
  [[nodiscard]] bool single(uint32_t subchannel, uint32_t method, uint32_t value);
  // Non-increasing: every word to `method` (count 1..2047).
  [[nodiscard]] bool non_increasing(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data);
  // Long non-increasing (IB mode): header 0x00030000 | subc << 13 | method, then the count word, then the data (count 1..0xffffff).
  [[nodiscard]] bool long_non_increasing(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data);
  // The header and count word of a long non-increasing write whose `count` data words follow in another IB segment (11.4: the index
  // buffer referenced by its own IB entry). The words written here end where that segment's data begins.
  [[nodiscard]] bool long_non_increasing_header(uint32_t subchannel, uint32_t method, uint32_t count);

  uint32_t size() const { return used_; }   // words written
  ArrayView<const uint32_t> words() const { return ArrayView<const uint32_t>(words_.data(), used_); }
  bool overflowed() const { return failed_; }
  void clear() { truncate(0); }
  // Drops everything after the first `words` words (a command sequence that did not fit) and the overflow mark.
  void truncate(uint32_t words) {
    used_ = words < used_ ? words : used_;
    failed_ = false;
  }

 private:
  [[nodiscard]] bool room(uint64_t words) const { return words <= words_.size() - used_; }
  [[nodiscard]] bool emit(uint32_t header, bool count_word, uint32_t count, ArrayView<const uint32_t> data);

  ArrayView<uint32_t> words_;
  uint32_t used_ = 0;
  bool failed_ = false;
};

// The header words (10.4).
constexpr uint32_t nv50_method_header(uint32_t count, uint32_t subchannel, uint32_t method) {
  return (count << 18) | (subchannel << 13) | method;
}
constexpr uint32_t nv50_method_header_ni(uint32_t count, uint32_t subchannel, uint32_t method) {
  return 0x40000000u | nv50_method_header(count, subchannel, method);
}

// ---- Copy engine, class 85b5 (13.6) ----

inline constexpr uint16_t kNv50CopyClass = 0x85b5;
namespace ce {
inline constexpr uint32_t OBJECT = 0x000, NOP = 0x100, PM_TRIGGER = 0x140, DMA_QUERY = 0x180, DMA_SRC = 0x184, DMA_DST = 0x188;
inline constexpr uint32_t SRC_TILE_MODE = 0x200, SRC_XSIZE = 0x204, SRC_YSIZE = 0x208, SRC_ZSIZE = 0x20c, SRC_ZOFF = 0x210,
                          SRC_XOFF = 0x214, SRC_YOFF = 0x218;
inline constexpr uint32_t DST_TILE_MODE = 0x220, DST_XSIZE = 0x224, DST_YSIZE = 0x228, DST_ZSIZE = 0x22c, DST_ZOFF = 0x230,
                          DST_XOFF = 0x234, DST_YOFF = 0x238;
inline constexpr uint32_t EXEC = 0x300, WRCACHE_FLUSH = 0x304, SRC_ADDRESS_HIGH = 0x30c, SRC_ADDRESS_LOW = 0x310,
                          DST_ADDRESS_HIGH = 0x314, DST_ADDRESS_LOW = 0x318, SRC_PITCH = 0x31c, DST_PITCH = 0x320, XCNT = 0x324,
                          YCNT = 0x328, FORMAT = 0x32c, SWZ_CONST0 = 0x330, SWZ_CONST1 = 0x334, QUERY_ADDRESS_HIGH = 0x338,
                          QUERY_ADDRESS_LOW = 0x33c, QUERY_COUNTER = 0x340;
// The field masks of 13.6: a value with any other bit fails with INVALID_BITFIELD.
inline constexpr uint32_t kTileModeMask = 0xfff, kXMask = 0x7ffff, kYMask = 0x1fff, kZSizeMask = 0x7ff, kZOffMask = 0xfff,
                          kAddressHighMask = 0xff, kPitchMask = 0x7ffff, kXcntMask = 0xffff, kYcntMask = 0x1fff, kFormatMask = 0x0333ffff;
inline constexpr uint32_t kExecRemap = 0x1, kExecSrcLinear = 0x10, kExecDstLinear = 0x100, kExecQuery = 0x1000, kExecShortQuery = 0x2000;
}  // namespace ce

// One side of a copy. A linear side uses its address and pitch; a tiled side its address (the start of the surface), tile mode, size in
// bytes x rows x layers and the offset of the copy origin inside it (9.6).
struct Nv50CeSurface {
  uint64_t address = 0;   // in the channel's VM, 40 bits
  bool linear = true;
  uint32_t pitch = 0;     // linear
  uint32_t tile_mode = 0, xsize = 0, ysize = 0, zsize = 1, zoff = 0, xoff = 0, yoff = 0;   // tiled
};

struct Nv50CeCopy {
  Nv50CeSurface src, dst;
  uint32_t xcnt = 0;      // bytes per line (elements with `remap`)
  uint32_t ycnt = 0;      // lines
  bool remap = false;     // FORMAT selects components (EXEC bit 0)
  uint32_t format = 0, const0 = 0, const1 = 0;
  bool query = false;     // a query after the copy (EXEC bit 12)
  bool short_query = false;   // 4 bytes (the counter) instead of 16
  uint64_t query_address = 0;
  uint32_t query_counter = 0;
};

enum class Nv50CeStatus : uint8_t {
  Ok,
  InvalidBitfield,   // a value outside its field (what the microcode would answer), an address above 40 bits
  BadArgument,       // a zero count, a subchannel above 7, a query address that is not 4-byte aligned
  Overflow,          // the pushbuffer is full (nothing of the copy is kept)
};
const char* nv50_ce_status_name(Nv50CeStatus status);

// The tile shifts the microcode derives (13.6): Tp (x, bytes: 4 for bits 3:0 = 0xe, else 6), Th (y: (bits 7:4) + 2 on GT215, + 3 on the
// Fermi build) and Td (z: bits 11:8).
struct Nv50CeTileShifts {
  uint8_t x = 0, y = 0, z = 0;
};
Nv50CeTileShifts nv50_ce_tile_shifts(uint32_t tile_mode, bool fermi_build = false);

// Writes the methods of one copy on `subchannel` (with the class already bound there): the source and destination sides, the counts,
// FORMAT and the constants when remapping, the query address and counter when asked, then EXEC. Checks everything first, so that a
// refused copy leaves the pushbuffer as it was.
[[nodiscard]] Nv50CeStatus nv50_ce_copy(Nv50PushBuffer& push, uint32_t subchannel, const Nv50CeCopy& copy);
// The EXEC word of a copy.
uint32_t nv50_ce_exec(const Nv50CeCopy& copy);

}  // namespace hardware::nv_nv50
