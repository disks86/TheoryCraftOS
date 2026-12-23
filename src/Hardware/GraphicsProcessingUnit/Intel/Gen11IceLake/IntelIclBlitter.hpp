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

// The Gen11 blitter (BCS): docs/Hardware/Intel/Gen11IceLake.md section 11.8 and the Blitter companion.
//
// Two layers:
//  - encoders, one per XY_* command whose layout the companion gives (sections 5.1 to 5.8), plus xy_command() which builds the header
//    of any of the 25 commands of section 3 around a body the caller made (the companion lists opcode and length only for the others);
//  - IntelIclBlitter::copy() and fill(): the rules of 11.8 and companion sections 2, 5.6 and 6 (BCS_SWCTRL around Tile-Y blits with
//    MI_FLUSH_DW, fast copy where it is allowed and XY_SRC_COPY_BLT otherwise, Wa_1209644611, Tile-X through XY_SRC_COPY_BLT, the
//    16384-pixel chunks, the flushes between fast copies).
//
// Every encoder checks its arguments and the room first: on failure nothing of the command is written (NoSpace for a full writer,
// BadArgument for an argument against the document, Unsupported for a combination the engine does not have).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_icl {

enum class BltTiling : uint8_t {
  Linear,
  TileX,    // 512 bytes x 8 rows
  TileY,    // legacy Y: 128 bytes x 32 rows
  TileYf,   // fast copy only (DW0 value 2 with the DW1 Yf bit)
  Tile64,   // 64 KiB tiles (Ys), fast copy only
};

// BR13 bits 25:24 (companion section 4).
enum class BltDepth : uint8_t { Bpp8 = 0, Rgb565 = 1, Argb1555 = 2, Bpp32 = 3 };
uint32_t blt_depth_bytes(BltDepth depth);

// XY_FAST_COPY_BLT DW1 bits 26:24 (section 5.6); 2 is reserved.
enum class FastDepth : uint8_t { Bpp8 = 0, Bpp16 = 1, Bpp32 = 3, Bpp64 = 4, Bpp128 = 5 };

// A rectangle: (x1, y1) inclusive, (x2, y2) exclusive (section 1 "Coordinates").
struct BltRect {
  int32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};
struct BltPoint {
  int32_t x = 0, y = 0;
};

// A surface as the blitter sees it: a graphics address and the pitch in bytes (signed: a negative pitch walks upwards, linear XY_*
// copies and fills only).
struct BltSurface {
  uint64_t address = 0;
  int32_t pitch = 0;
  BltTiling tiling = BltTiling::Linear;
};

// BR13 / BR01 (section 4).
struct Br13 {
  BltDepth depth = BltDepth::Bpp32;
  uint8_t rop = 0xCC;
  bool solid_pattern = false;       // bit 31 (setup and pattern commands)
  bool clip = false;                // bit 30
  bool mono_source_transparent = false;    // bit 29
  bool mono_pattern_transparent = false;   // bit 28
};

// Section 2: BCS_SWCTRL bits.
inline constexpr uint32_t kBcsSwctrlSourceTileY = 1u << 0;
inline constexpr uint32_t kBcsSwctrlDestinationTileY = 1u << 1;
inline constexpr uint32_t kBcsSwctrlNoCacheInvalidate = 1u << 2;   // fast copy only
inline constexpr uint32_t kBcsSwctrlSmallCache = 1u << 3;          // fast copy only
// The masked value that sets the two Tile-Y bits (11.8: 0x00030000 | bits).
constexpr uint32_t bcs_swctrl_tile_y(bool source_y, bool destination_y) {
  return 0x00030000u | (source_y ? kBcsSwctrlSourceTileY : 0u) | (destination_y ? kBcsSwctrlDestinationTileY : 0u);
}

// Section 1 and 6 limits.
inline constexpr int32_t kBltMaxPitchField = 32767;    // the signed 16-bit pitch field: 32768 or more is refused
inline constexpr uint32_t kBltMaxHeight = 65536;       // lines
inline constexpr uint32_t kBltMaxScanlineBytes = 32768;
inline constexpr uint32_t kBltChunk = 16384;           // pixels per side of one command (section 6)
inline constexpr uint32_t kBltLinearAlign = 64;
inline constexpr uint32_t kBltTiledAlign = 4096;

// Wa_1209644611 (11.8): a fast copy of at most 8 rows with height mod 4 = 3 is avoided.
constexpr bool wa_1209644611_applies(uint32_t height) { return height <= 8 && (height & 3u) == 3u; }

// XY_SRC_COPY_CHROMA_BLT DW0 bits 19:17 (section 5.3; the encoding is the 965 manual's, an assumption for Gen11).
enum class ChromaRange : uint8_t {
  Off = 0,
  SourceRgbOutside = 1,
  SourceArgbOutside = 3,
  DestinationArgbInside = 5,
  DestinationRgbInside = 7,
};

// XY_MONO_PAT_FIXED_BLT DW0 bits 18:15 (section 5.8).
enum class FixedPattern : uint8_t {
  HorizontalHatch = 0, VerticalHatch = 1, ForwardDiagonal = 2, BackwardDiagonal = 3, Cross = 4, DiagonalCross = 5,
  ScreenDoor = 8, WideScreenDoor = 9, WalkingOne = 10, WalkingZero = 11,
};

// A plain copy for IntelIclBlitter::copy(): `width` x `height` pixels of `bytes_per_pixel` (1, 2, 4, 8 or 16) from (src_x, src_y) of
// `src` to (dst_x, dst_y) of `dst`. Pitches positive.
struct BltCopy {
  BltSurface dst;
  BltSurface src;
  uint32_t bytes_per_pixel = 4;
  uint32_t dst_x = 0, dst_y = 0;
  uint32_t src_x = 0, src_y = 0;
  uint32_t width = 0, height = 0;
};

// A solid fill: `rect` of `dst` with `color` at 1, 2 or 4 bytes per pixel.
struct BltFill {
  BltSurface dst;
  uint32_t bytes_per_pixel = 4;
  uint32_t x = 0, y = 0, width = 0, height = 0;
  uint32_t color = 0;
};

// What copy() chose, for tests and statistics.
struct BltPlan {
  uint32_t fast_copies = 0;
  uint32_t src_copies = 0;
  uint32_t color_fills = 0;
  uint32_t flushes = 0;
  bool swctrl_written = false;
};

class IntelIclBlitter {
 public:
  // `address_bits`: the graphics addresses the engine may use (the platform's PPGTT width, 48 on Ice Lake, 36 on Elkhart/Jasper Lake).
  explicit IntelIclBlitter(uint32_t address_bits = 48) : address_bits_(address_bits), commands_(1100) {}

  // --- encoders (companion section 5)
  // 5.1, 7 dwords.
  [[nodiscard]] intel_mem::MemStatus xy_color_blt(intel_mem::IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect, const Br13& br,
                                                  uint32_t color) const;
  // 5.2, 10 dwords. The raster operation must use the source and no pattern.
  [[nodiscard]] intel_mem::MemStatus xy_src_copy_blt(intel_mem::IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect,
                                                     const BltSurface& src, BltPoint src_pos, const Br13& br) const;
  // 5.3, 12 dwords. BR13 bits 29:26 are reserved here (no transparency bits).
  [[nodiscard]] intel_mem::MemStatus xy_src_copy_chroma_blt(intel_mem::IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect,
                                                            const BltSurface& src, BltPoint src_pos, const Br13& br, ChromaRange range,
                                                            uint32_t low, uint32_t high) const;
  // 5.4, 10 dwords each: the setup state for the pixel, scanline and text commands. Clip coordinates are 15-bit positive.
  [[nodiscard]] intel_mem::MemStatus xy_setup_blt(intel_mem::IntelMemCommandWriter& w, const BltSurface& dst, BltRect clip, const Br13& br,
                                                  uint32_t background, uint32_t foreground, uint64_t pattern_address) const;
  [[nodiscard]] intel_mem::MemStatus xy_setup_mono_pattern_sl_blt(intel_mem::IntelMemCommandWriter& w, const BltSurface& dst, BltRect clip,
                                                                  const Br13& br, uint32_t background, uint32_t foreground,
                                                                  uint64_t mono_pattern) const;
  // Section 3: the clip rectangle only (3 dwords: Y1/X1, Y2/X2).
  [[nodiscard]] intel_mem::MemStatus xy_setup_clip_blt(intel_mem::IntelMemCommandWriter& w, BltRect clip) const;
  // 5.5: a mono glyph from memory (5 dwords; the source 64-byte aligned) and inline (3 + n dwords, n even: an odd count is padded with a
  // zero dword, since an odd one hangs the engine).
  [[nodiscard]] intel_mem::MemStatus xy_text_blt(intel_mem::IntelMemCommandWriter& w, BltRect rect, uint64_t source, bool byte_packed) const;
  [[nodiscard]] intel_mem::MemStatus xy_text_immediate_blt(intel_mem::IntelMemCommandWriter& w, BltRect rect,
                                                           ArrayView<const uint32_t> bits) const;
  // 5.6, 10 dwords: tiling in the command, no ROP, no clipping, positive pitches.
  [[nodiscard]] intel_mem::MemStatus xy_fast_copy_blt(intel_mem::IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect,
                                                      const BltSurface& src, BltPoint src_pos, FastDepth depth) const;
  // 5.7, 14 dwords: colour source, mono pattern, destination. `seed` is the pattern's horizontal and vertical seed (0 to 7 each).
  [[nodiscard]] intel_mem::MemStatus xy_full_mono_pattern_blt(intel_mem::IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect,
                                                              const BltSurface& src, BltPoint src_pos, const Br13& br, BltPoint seed,
                                                              uint32_t pattern_background, uint32_t pattern_foreground,
                                                              uint64_t pattern) const;
  // 5.8, 8 dwords: one of the built-in mono patterns.
  [[nodiscard]] intel_mem::MemStatus xy_mono_pat_fixed_blt(intel_mem::IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect,
                                                           const Br13& br, FixedPattern pattern, BltPoint seed,
                                                           uint32_t pattern_background, uint32_t pattern_foreground) const;
  // Any of the 25 commands of section 3 by opcode: the header with `dw0_flags` (bits 21:8 only) and the DWord Length, then `body`. The
  // body must have the command's length - 1 dwords (+ n for the immediate forms; XY_TEXT_IMMEDIATE_BLT needs n even).
  [[nodiscard]] intel_mem::MemStatus xy_command(intel_mem::IntelMemCommandWriter& w, uint32_t opcode, uint32_t dw0_flags,
                                                ArrayView<const uint32_t> body) const;

  // --- the rules of 11.8
  // A copy, split into commands of at most kBltChunk pixels per side. Fast copy where every rule of 5.6 holds (linear, Tile-Y, Yf or
  // 64 KiB tiling on both sides, 64-byte aligned addresses, pitches a multiple of 16 bytes (64 when a side is tiled), rows starting on
  // 16 bytes, no overlap, 64/128 bpp only with 64 KiB tiling, Wa_1209644611); XY_SRC_COPY_BLT otherwise (linear, Tile-X, Tile-Y; 8 and
  // 16 bytes per pixel as 32-bpp pixels). A Yf or 64 KiB surface that Wa_1209644611 keeps from one fast copy is copied in two (h - 1,
  // then 1 row). Tile-Y XY_* blits get MI_FLUSH_DW, BCS_SWCTRL, MI_FLUSH_DW first. Unsupported when no command can do the copy.
  [[nodiscard]] intel_mem::MemStatus copy(intel_mem::IntelMemCommandWriter& w, const BltCopy& request, BltPlan* plan = nullptr);
  // A solid fill through XY_COLOR_BLT (ROP 0xF0), in chunks.
  [[nodiscard]] intel_mem::MemStatus fill(intel_mem::IntelMemCommandWriter& w, const BltFill& request, BltPlan* plan = nullptr);
  // MI_FLUSH_DW (blitter synchronisation is MI_FLUSH_DW, never PIPE_CONTROL); with `store`, a post-sync write of `value` to the GGTT
  // address `address` (8-byte aligned) for completion.
  [[nodiscard]] intel_mem::MemStatus flush(intel_mem::IntelMemCommandWriter& w, bool store = false, uint64_t address = 0,
                                           uint32_t value = 0) const;
  // Forgets the fast-copy state (a new batch or context).
  void reset_stream() {
    have_fast_ = false;
  }

 private:
  [[nodiscard]] intel_mem::MemStatus check_surface(const BltSurface& s, bool fast) const;
  [[nodiscard]] intel_mem::MemStatus pitch_field(const BltSurface& s, uint32_t* out) const;
  [[nodiscard]] intel_mem::MemStatus put(intel_mem::IntelMemCommandWriter& w, ArrayView<uint32_t> dwords) const;
  [[nodiscard]] intel_mem::MemStatus fast_chunk(intel_mem::IntelMemCommandWriter& w, const BltCopy& r, uint32_t x, uint32_t y, uint32_t cw,
                                                uint32_t ch, FastDepth depth, BltPlan* plan);
  [[nodiscard]] intel_mem::MemStatus src_chunk(intel_mem::IntelMemCommandWriter& w, const BltCopy& r, uint32_t x, uint32_t y, uint32_t cw,
                                               uint32_t ch, uint32_t scale, BltDepth depth, BltPlan* plan) const;

  uint32_t address_bits_;
  intel_mem::IntelMemCommands commands_;
  // Fast-copy stream state (5.6): the tiling pair and destination of the last fast copy.
  bool have_fast_ = false;
  BltTiling last_src_tiling_ = BltTiling::Linear;
  BltTiling last_dst_tiling_ = BltTiling::Linear;
  uint64_t last_fast_dst_ = 0;
};

}  // namespace hardware::intel_icl
