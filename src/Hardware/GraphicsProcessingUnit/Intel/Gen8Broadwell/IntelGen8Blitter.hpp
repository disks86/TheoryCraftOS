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

// The Gen8 blitter (BCS) commands of docs/Hardware/Intel/Gen8Broadwell.md 13.7: the XY_ command table with the Gen8 lengths, the BR13
// dword, the layouts SNA and igt emit (XY_COLOR_BLT, XY_SRC_COPY_BLT, XY_SETUP_MONO_PATTERN_SL_BLT, XY_SETUP_BLT with XY_SCANLINES_BLT,
// XY_SETUP_CLIP_BLT, XY_PIXEL_BLT, XY_TEXT_IMMEDIATE_BLT, XY_PAT_BLT_IMMEDIATE) with the coordinate and pitch rules, and the BCS_SWCTRL
// load that makes the tiled bits mean Y-tiling for one batch.
//
// The document gives only the header and length of XY_PAT_BLT, XY_MONO_PAT_BLT, XY_MONO_SRC_COPY_BLT, XY_FULL_MONO_PATTERN_BLT,
// XY_FULL_MONO_PATTERN_MONO_SRC_BLT and XY_MONO_SRC_COPY_IMMEDIATE_BLT (their fields are in PRM Volume 10): emit_raw() writes those with
// the header and length checked and the body as the caller lays it out.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen8 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

enum class Gen8BlitCommand : uint8_t {
  SetupBlt,
  SetupClipBlt,
  SetupMonoPatternSlBlt,
  PixelBlt,
  ScanlinesBlt,
  TextImmediateBlt,
  ColorBlt,
  PatBlt,
  MonoPatBlt,
  SrcCopyBlt,
  MonoSrcCopyBlt,
  FullMonoPatternBlt,
  FullMonoPatternMonoSrcBlt,
  MonoSrcCopyImmediateBlt,
  PatBltImmediate,
  Count,
};
inline constexpr uint32_t kGen8BlitCommandCount = static_cast<uint32_t>(Gen8BlitCommand::Count);

struct Gen8BlitCommandInfo {
  const char* name;
  uint32_t opcode;     // bits 28:22
  uint32_t dw0;        // without the length
  uint32_t length;     // Gen8 dwords; for the immediate forms the fixed part before the data
  bool immediate;      // followed by data dwords
};
const Gen8BlitCommandInfo& gen8_blit_command(Gen8BlitCommand command);

// DW0 flags (13.7).
inline constexpr uint32_t kBltWriteAlpha = 1u << 21, kBltWriteRgb = 1u << 20, kBltSrcTiled = 1u << 15, kBltDstTiled = 1u << 11;
// BR13 bits beyond depth, ROP and pitch.
inline constexpr uint32_t kBr13SolidPattern = 1u << 31, kBr13ClippingEnabled = 1u << 30, kBr13MonoSourceTransparency = 1u << 29;
// Raster operations (13.7).
inline constexpr uint8_t kRopCopy = 0xcc, kRopFill = 0xf0, kRopInvert = 0x55, kRopBlack = 0x00, kRopWhite = 0xff;
// BCS_SWCTRL (13.7): bit 0 source Y-tiled, bit 1 destination Y-tiled, bits 17:16 their write masks.
inline constexpr uint32_t kBcsSwctrl = 0x22200;
inline constexpr uint32_t kBcsSwctrlSrcY = 1u << 0, kBcsSwctrlDstY = 1u << 1, kBcsSwctrlMasks = 3u << 16;

enum class Gen8BlitDepth : uint8_t { Bpp8 = 0, Rgb565 = 1, Argb1555 = 2, Bpp32 = 3 };
enum class Gen8BlitTiling : uint8_t { Linear, X, Y };

struct Gen8BlitSurface {
  uint64_t address = 0;       // 48-bit graphics address
  uint32_t pitch = 0;         // bytes; a dword multiple; at most 32767 in the field (bytes linear, dwords tiled)
  Gen8BlitTiling tiling = Gen8BlitTiling::Linear;
};

// A rectangle: (x1, y1) inclusive, (x2, y2) exclusive.
struct Gen8BlitRect {
  int32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};

// The pitch field of a surface: bytes when linear, dwords when tiled. False for a pitch that is 0, not a dword multiple or too large.
[[nodiscard]] bool gen8_blit_pitch(const Gen8BlitSurface& surface, uint32_t* field);
// BR13: colour depth in 25:24, ROP in 23:16, the destination pitch field in 15:0, plus `extra` (kBr13*).
constexpr uint32_t gen8_br13(Gen8BlitDepth depth, uint8_t rop, uint32_t pitch_field, uint32_t extra = 0) {
  return extra | (uint32_t{static_cast<uint8_t>(depth)} << 24) | (uint32_t{rop} << 16) | (pitch_field & 0xffffu);
}

class IntelGen8Blitter {
 public:
  // XY_COLOR_BLT (7 dwords): BR13; y1 << 16 | x1; y2 << 16 | x2; destination address; colour.
  [[nodiscard]] static MemStatus color_blt(IntelMemCommandWriter& w, const Gen8BlitSurface& dst, Gen8BlitDepth depth, uint8_t rop,
                                           const Gen8BlitRect& rect, uint32_t color);
  // XY_SRC_COPY_BLT (10 dwords). The source origin must not be negative.
  [[nodiscard]] static MemStatus src_copy_blt(IntelMemCommandWriter& w, const Gen8BlitSurface& dst, const Gen8BlitSurface& src,
                                              Gen8BlitDepth depth, uint8_t rop, const Gen8BlitRect& rect, int32_t src_x, int32_t src_y);
  // XY_SETUP_MONO_PATTERN_SL_BLT (10 dwords): BR13 (with kBr13SolidPattern when `solid`); the clip rectangle (all 0 when unused);
  // destination; background; foreground; the 64-bit pattern.
  [[nodiscard]] static MemStatus setup_mono_pattern_sl_blt(IntelMemCommandWriter& w, const Gen8BlitSurface& dst, Gen8BlitDepth depth, uint8_t rop,
                                                           bool solid, const Gen8BlitRect* clip, uint32_t background, uint32_t foreground,
                                                           uint64_t pattern);
  // XY_SETUP_BLT (10 dwords): BR13 with clipping and mono-source transparency; clip rectangle; destination; background; foreground;
  // pattern base address.
  [[nodiscard]] static MemStatus setup_blt(IntelMemCommandWriter& w, const Gen8BlitSurface& dst, Gen8BlitDepth depth, uint8_t rop,
                                           const Gen8BlitRect* clip, bool mono_transparency, uint32_t background, uint32_t foreground,
                                           uint64_t pattern_base);
  // XY_SCANLINES_BLT (3 dwords): a rectangle with the XY_SETUP_BLT state. `dst_tiled` must match the setup's surface.
  [[nodiscard]] static MemStatus scanlines_blt(IntelMemCommandWriter& w, bool dst_tiled, const Gen8BlitRect& rect);
  // XY_SETUP_CLIP_BLT (3 dwords): the clip rectangle of the setup state.
  [[nodiscard]] static MemStatus setup_clip_blt(IntelMemCommandWriter& w, const Gen8BlitRect& clip);
  // XY_PIXEL_BLT (2 dwords): one pixel with the setup state.
  [[nodiscard]] static MemStatus pixel_blt(IntelMemCommandWriter& w, bool dst_tiled, int32_t x, int32_t y);
  // XY_TEXT_IMMEDIATE_BLT (3 + data dwords): the glyph bits for the rectangle, bit packed or byte packed (DW0 bit 16).
  [[nodiscard]] static MemStatus text_immediate_blt(IntelMemCommandWriter& w, bool dst_tiled, bool byte_packed, const Gen8BlitRect& rect,
                                                    ArrayView<const uint32_t> data);
  // XY_PAT_BLT_IMMEDIATE (6 + 64 dwords at 32 bits per pixel, igt): BR13; y1 << 16 | x1; y2 << 16 | x2; destination; the 8 x 8 pattern.
  [[nodiscard]] static MemStatus pat_blt_immediate(IntelMemCommandWriter& w, const Gen8BlitSurface& dst, uint8_t rop, const Gen8BlitRect& rect,
                                                   ArrayView<const uint32_t> pattern);
  // Any command of the table: DW0 = header | flags | length, then `body` (length - 1 dwords; for the immediate forms at least the fixed
  // part). BadArgument for a body of the wrong size or flags that touch the opcode or length bits.
  [[nodiscard]] static MemStatus emit_raw(IntelMemCommandWriter& w, Gen8BlitCommand command, uint32_t flags, ArrayView<const uint32_t> body);

  // BCS_SWCTRL for a batch that blits Y-tiled surfaces: MI_FLUSH_DW first unless `first_in_batch`, then MI_LOAD_REGISTER_IMM with the
  // masks and the Y bits.
  [[nodiscard]] static MemStatus begin_y_tiling(IntelMemCommandWriter& w, bool first_in_batch, bool src_y, bool dst_y);
  // At the end of every batch that set it: MI_FLUSH_DW, then BCS_SWCTRL back to 0 (X-tiling) for the next user.
  [[nodiscard]] static MemStatus end_y_tiling(IntelMemCommandWriter& w);
  // Whether a pair of surfaces needs BCS_SWCTRL.
  static bool needs_swctrl(const Gen8BlitSurface& dst, const Gen8BlitSurface* src) {
    return dst.tiling == Gen8BlitTiling::Y || (src != nullptr && src->tiling == Gen8BlitTiling::Y);
  }
};

}  // namespace hardware::intel_gen8
