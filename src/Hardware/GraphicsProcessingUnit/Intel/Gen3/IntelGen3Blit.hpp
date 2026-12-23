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

// The blitter of Gen2/Gen3 (docs/Hardware/Intel/Gen3.md 10.4, 9.3, 18.8): COLOR_BLT, SRC_COPY_BLT, XY_COLOR_BLT and XY_SRC_COPY_BLT with
// their BR13 word (pitch, raster operation, colour depth), the write-alpha/RGB bits of 32 bpp, and the rules for tiled surfaces (no tiling
// bits before the i965: a tiled surface must be covered by a fence register, its pitch stays in bytes and obeys the tiled pitch rules).
//
// Every encoder checks the whole command before it writes its first dword: on failure nothing is emitted. A blit never writes outside the
// surface it was given (`bytes`), so a wrong rectangle cannot reach a neighbouring buffer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Tiling.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_gen3 {

// BR13 bits 25:24.
enum class BlitDepth : uint8_t { Bpp8 = 0, Rgb565 = 1, Argb1555 = 2, Bpp32 = 3 };
constexpr uint32_t blit_bytes_per_pixel(BlitDepth depth) { return depth == BlitDepth::Bpp8 ? 1 : depth == BlitDepth::Bpp32 ? 4 : 2; }

inline constexpr uint8_t kRopSolidFill = 0xf0;   // pattern/colour copy (10.4)
inline constexpr uint8_t kRopSourceCopy = 0xcc;

inline constexpr uint32_t kColorBltDwords = 5, kSrcCopyBltDwords = 6, kXyColorBltDwords = 6, kXySrcCopyBltDwords = 8;

// A surface the blitter reads or writes: its GGTT address (the origin), pitch in bytes, size (the bound bytes from the origin on), pixel
// depth and tiling. `fenced`: a fence register covers it (required when tiled: 10.4).
struct BlitSurface {
  uint64_t address = 0;
  uint32_t pitch = 0;
  uint64_t bytes = 0;
  BlitDepth depth = BlitDepth::Bpp32;
  Tiling tiling = Tiling::None;
  bool fenced = false;
};

// x2 and y2 exclusive (10.4: "(y2 << 16) or x2 (exclusive)").
struct BlitRect {
  uint32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};

// BR13 (10.4): bits 15:0 pitch, 23:16 raster operation, 25:24 depth. Clipping (bit 30) is never set: the clip rectangle is loaded by
// XY_SETUP_CLIP_BLT, whose layout the document does not give.
constexpr uint32_t blit_br13(uint32_t pitch, uint8_t rop, BlitDepth depth) {
  return (pitch & 0xFFFFu) | (uint32_t{rop} << 16) | (uint32_t{static_cast<uint8_t>(depth)} << 24);
}

// Whether `surface` can be used by the blitter on this chip: a GGTT address below 4 GiB, a pitch that fits BR13 (and for tiled surfaces is a
// power of two, a multiple of the tile width and at most 8192, 9.3), a fence for a tiled surface (10.4). BadArgument otherwise.
[[nodiscard]] Status blit_check_surface(const Chip& chip, const BlitSurface& surface);

// XY_COLOR_BLT: fills `rect` of `dst` with `color` (the low 16 bits at 16 bpp, the low 8 at 8 bpp) through raster operation `rop`.
[[nodiscard]] Status emit_xy_color_blt(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const BlitSurface& dst, const BlitRect& rect,
                                       uint32_t color, uint8_t rop = kRopSolidFill);
// XY_SRC_COPY_BLT: copies the rectangle of `src` at (src_x, src_y) to `rect` of `dst`. Both surfaces must have the same depth.
[[nodiscard]] Status emit_xy_src_copy_blt(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const BlitSurface& dst, const BlitRect& rect,
                                          const BlitSurface& src, uint32_t src_x, uint32_t src_y, uint8_t rop = kRopSourceCopy);
// COLOR_BLT: fills `height` rows of `width_bytes` bytes from the origin of `dst`.
[[nodiscard]] Status emit_color_blt(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const BlitSurface& dst, uint32_t width_bytes,
                                    uint32_t height, uint32_t color, uint8_t rop = kRopSolidFill);
// SRC_COPY_BLT: copies `height` rows of `width_bytes` bytes from the origin of `src` to the origin of `dst`.
[[nodiscard]] Status emit_src_copy_blt(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const BlitSurface& dst, uint32_t width_bytes,
                                       uint32_t height, const BlitSurface& src, uint8_t rop = kRopSourceCopy);

// Ends a batch (10.3): MI_BATCH_BUFFER_END, padded with one MI_NOOP to an even number of dwords. NoSpace when it does not fit.
[[nodiscard]] Status emit_batch_end(intel_mem::IntelMemCommandWriter& w);

}  // namespace hardware::intel_gen3
