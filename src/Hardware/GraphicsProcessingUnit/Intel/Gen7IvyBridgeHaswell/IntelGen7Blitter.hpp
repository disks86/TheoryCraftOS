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

// The blitter engine's commands of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 13 ("Blitter commands on Gen7"), for a
// batch that runs on the blitter ring (base 0x22000):
//
//  - the single-command encoders XY_COLOR_BLT, XY_SRC_COPY_BLT, XY_SETUP_BLT, XY_SETUP_CLIP_BLT and XY_TEXT_IMMEDIATE_BLT, with
//    BR13 (pitch, raster operation, colour depth) and the DW0 write-alpha / write-colour / tiled bits; each checks rules 1 and 2
//    (pitch range and alignment, pixel and 4 KiB alignment) and the 16-bit coordinates, and writes nothing on a failure;
//  - IntelGen7BlitBatch, the fills and copies a driver issues: rectangles of any size split into pieces of at most 16384 pixels
//    in each direction (rule 3) with each piece's surface address moved to the piece (whole pixels on a linear surface, whole
//    tiles on a tiled one) so that every coordinate fits; BCS_SWCTRL loaded for Y-tiled surfaces with the MI_FLUSH_DW before each
//    change once the batch holds blits (rule 4); the dummy XY_SETUP_CLIP_BLT after a copy inside one object (rule 5), with the
//    pieces of an overlapping copy ordered so that no source pixel is overwritten before it is read; finish() resets BCS_SWCTRL
//    and ends with the closing flush (rules 4 and 6).
//
// Pixels of 8 and 16 bytes are copied as two or four 32-bit pixels (section 13, BR13); a fill of such pixels cannot be expressed
// with the one-dword colour and is Unsupported. Every operation checks that the whole sequence fits before it writes, so a
// NoSpace or BadArgument leaves the writer and the batch state as they were.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7DocTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

// BCS_SWCTRL (section 13 rule 4): masked; bit 0 source Y-tiled, bit 1 destination Y-tiled. Not context saved.
inline constexpr uint32_t kBcsSwctrl = 0x22200;
inline constexpr uint32_t kBcsSwctrlSrcY = 1u << 0, kBcsSwctrlDstY = 1u << 1;

namespace blt {
inline constexpr uint32_t kClient = 2u << 29;
inline constexpr uint32_t kWriteAlpha = 1u << 21, kWriteColor = 1u << 20;
inline constexpr uint32_t kSrcTiled = 1u << 15, kDstTiled = 1u << 11;
inline constexpr uint32_t kTextBytePacked = 1u << 16;   // XY_TEXT_IMMEDIATE_BLT
inline constexpr uint32_t kBr13TextBit = 1u << 29;      // XY_SETUP_BLT: the bit i965 sets for its text blits
inline constexpr uint32_t kMaxLengthField = 0xff;       // DW0 bits 7:0: length minus 2
// Raster operations (BR13 bits 23:16).
inline constexpr uint8_t kRopSourceCopy = 0xcc, kRopPatternFill = 0xf0, kRopClear = 0x00, kRopSet = 0xff;
// The largest piece of one command in each direction (rule 3).
inline constexpr uint32_t kMaxPiece = 16384;
// MI_FLUSH_DW in its 4-dword Gen7 form (rule 4) and the batch's MI_LOAD_REGISTER_IMM of BCS_SWCTRL.
inline constexpr uint32_t kFlushDwords = 4, kSwctrlLoadDwords = 3;
}  // namespace blt

// DW0 of a blitter command: client 2, the opcode, flags, length minus 2.
constexpr uint32_t blit_dw0(uint8_t opcode, uint32_t flags, uint32_t dwords) {
  return blt::kClient | (uint32_t(opcode) << 22) | flags | (dwords - 2u);
}
// The fixed length of a command of the section 13 table (0 when the sources do not use it).
uint32_t blit_command_dwords(uint8_t opcode);

enum class BlitTiling : uint8_t { Linear, X, Y };
// BR13 bits 25:24.
enum class BlitDepth : uint8_t { C8 = 0, Rgb565 = 1, Argb1555 = 2, C32 = 3 };

struct BlitSurface {
  uint32_t address = 0;            // graphics address of the surface's first byte (GGTT or PPGTT, as the batch runs)
  uint32_t pitch = 0;              // bytes per row
  uint32_t width = 0, height = 0;  // pixels
  uint32_t cpp = 4;                // bytes per pixel: 1, 2, 4, 8 or 16
  bool argb1555 = false;           // 2-byte pixels: ARGB1555 rather than RGB565 (BR13 depth 2 or 1)
  BlitTiling tiling = BlitTiling::Linear;
  uint64_t object = 0;             // the buffer object (rule 5 compares it); 0 = unknown, never the same as another
};

struct BlitRect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};

// The tile geometry of section 9 / 13: X tiles 512 bytes x 8 rows, Y tiles 128 bytes x 32 rows; both 4 KiB.
uint32_t blit_tile_width(BlitTiling tiling);
uint32_t blit_tile_rows(BlitTiling tiling);

// Rules 1 and 2 for a surface as the blitter sees it (cpp 1, 2 or 4): the pitch range and alignment, the address alignment, and
// that the surface fits below 4 GiB. Surfaces of 8 and 16 bytes per pixel are checked as 4-byte pixels.
[[nodiscard]] intel_mem::MemStatus check_blit_surface(const BlitSurface& surface);
// BR13 for a surface (pitch field in bytes or, when tiled, in dwords), a raster operation and the surface's colour depth.
[[nodiscard]] intel_mem::MemStatus blit_br13(const BlitSurface& surface, uint8_t rop, uint32_t* br13);

// Single commands. Coordinates are those of the surface given (right and bottom exclusive, each below 65536).
[[nodiscard]] intel_mem::MemStatus xy_color_blt(intel_mem::IntelMemCommandWriter& w, const BlitSurface& dst, uint32_t x1, uint32_t y1,
                                                uint32_t x2, uint32_t y2, uint32_t color, uint8_t rop = blt::kRopPatternFill);
[[nodiscard]] intel_mem::MemStatus xy_src_copy_blt(intel_mem::IntelMemCommandWriter& w, const BlitSurface& src, uint32_t sx, uint32_t sy,
                                                   const BlitSurface& dst, uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2,
                                                   uint8_t rop = blt::kRopSourceCopy);
// XY_SETUP_CLIP_BLT; the dummy form of rule 5 is xy_setup_clip_blt(w, 0, 0, 0, 0).
[[nodiscard]] intel_mem::MemStatus xy_setup_clip_blt(intel_mem::IntelMemCommandWriter& w, uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2);
struct BlitSetup {
  BlitRect clip;
  uint32_t background = 0, foreground = 0;
  uint32_t pattern_base = 0;
  uint8_t rop = blt::kRopSourceCopy;
  bool for_text = false;   // BR13 bit 29, as i965 sets it before its XY_TEXT_IMMEDIATE_BLT commands
};
[[nodiscard]] intel_mem::MemStatus xy_setup_blt(intel_mem::IntelMemCommandWriter& w, const BlitSurface& dst, const BlitSetup& setup);
// XY_TEXT_IMMEDIATE_BLT after an XY_SETUP_BLT: the glyph rectangle and its mono bits inline (at most 254 dwords: the length field).
[[nodiscard]] intel_mem::MemStatus xy_text_immediate_blt(intel_mem::IntelMemCommandWriter& w, uint32_t x1, uint32_t y1, uint32_t x2,
                                                         uint32_t y2, ArrayView<const uint32_t> glyph_bits, bool byte_packed);
// MI_FLUSH_DW in the 4-dword form, no post-sync operation.
[[nodiscard]] intel_mem::MemStatus blit_flush(intel_mem::IntelMemCommandWriter& w);

// One batch of blits. Not thread safe: a batch is built by one thread.
class IntelGen7BlitBatch {
 public:
  explicit IntelGen7BlitBatch(intel_mem::IntelMemCommandWriter& writer) : w_(writer) {}

  // Fill `rect` of `dst` with `color` (a value of the surface's pixel size).
  [[nodiscard]] intel_mem::MemStatus fill(const BlitSurface& dst, const BlitRect& rect, uint32_t color, uint8_t rop = blt::kRopPatternFill);
  // Copy the rectangle of `src` at (sx, sy) with the size of `rect` to `rect` of `dst`. Both surfaces have the same pixel size.
  [[nodiscard]] intel_mem::MemStatus copy(const BlitSurface& src, uint32_t sx, uint32_t sy, const BlitSurface& dst, const BlitRect& rect,
                                          uint8_t rop = blt::kRopSourceCopy);
  // Reset BCS_SWCTRL if it was loaded (after a flush), then the closing flush (rule 6). The batch can be used again after it.
  [[nodiscard]] intel_mem::MemStatus finish();

  // Dwords the operations would write (for sizing a batch).
  static uint64_t fill_dwords(const BlitSurface& dst, const BlitRect& rect);
  static uint64_t copy_dwords(const BlitSurface& src, const BlitSurface& dst, const BlitRect& rect);

  bool holds_blits() const { return holds_blits_; }
  uint32_t swctrl() const { return swctrl_; }

 private:
  // The dwords a change of BCS_SWCTRL to `want` costs now (0 when it already has that value).
  uint32_t swctrl_cost(uint32_t want) const;
  void emit_swctrl(uint32_t want);

  intel_mem::IntelMemCommandWriter& w_;
  uint32_t swctrl_ = 0;
  bool holds_blits_ = false;
};

}  // namespace hardware::intel_gen7
