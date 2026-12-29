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

// Blits on the Gen9 blitter engine (BCS), written from the rules of docs/Hardware/Intel/Gen9Skylake.Blitter.md and its XY_* command
// layouts (generated into IntelSklBlitter.hpp):
//
//  - fill:        XY_COLOR_BLT, a solid colour through a raster operation that reads no source;
//  - copy:        XY_SRC_COPY_BLT, the classic copy (X tiling, or Y through BCS_SWCTRL set and restored around it in the same batch);
//  - fast_copy:   XY_FAST_COPY_BLT, linear, X, Y, Yf and Ys with its own tiling fields, 8 to 128 bits per pixel;
//  - finish:      the MI_FLUSH_DW that ends a sequence (with a post-sync write for a fence);
//  - begin_immediate: an immediate form (_IMMEDIATE, XY_TEXT_IMMEDIATE_BLT) with its payload padded to an even number of dwords.
//
// Every rule the companion states is checked before anything is written: pitch units and limits, the tile-width multiples, the sign
// rules of negative pitches, the 16-bit coordinates, the 64-byte base alignment (and the fast copy's pitch and start-pixel alignment,
// stepping dependent), cacheable-to-cacheable, the raster operation of a copy and a fill, overlap. Coordinates are resolved the way the
// engine resolves them (a negative source or destination start moves both starts; a rectangle left empty is dropped and nothing is
// written), and copies larger than 16384 x 16384 pixels are split into chunks of at most that size. A failed call writes nothing
// (the writer's room is checked for the whole sequence first).
//
// The object keeps what the last fast copy programmed, so that the next one gets the MI_FLUSH_DW the companion requires between fast
// copies with different sources into one destination and between fast copies with different tiling fields. Not thread-safe: one per
// batch being written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

// BCS_SWCTRL (masked): bit 0 the source of a legacy blit is Y-tiled, bit 1 the destination (else X when its tiling bit is set).
inline constexpr uint32_t kBcsSwctrl = 0x22200;
inline constexpr uint32_t kBcsSwctrlSourceY = 1u << 0;
inline constexpr uint32_t kBcsSwctrlDestinationY = 1u << 1;
inline constexpr uint32_t kBcsSwctrlMask = 3u << 16;

// Raster operations (ROP3) the helpers use.
inline constexpr uint8_t kRopCopySource = 0xCC;
inline constexpr uint8_t kRopCopyPattern = 0xF0;

// Largest chunk of one blit command in each direction, and the largest coordinate (16-bit two's complement).
inline constexpr int32_t kBltChunk = 16384;
inline constexpr int32_t kBltMaxCoordinate = 32767;
// Mono source and text widths are limited to this many pixels.
inline constexpr int32_t kBltMaxMonoWidth = 32745;

struct BltSurface {
  uint64_t address = 0;            // GPU address of pixel (0, 0); 48 bits
  int32_t pitch = 0;               // bytes between rows; negative walks the surface bottom-up
  Tiling tiling = Tiling::Linear;  // legacy commands: Linear, X, Y; fast copy also Yf and Ys
  uint8_t bytes_per_pixel = 4;     // legacy: 1, 2 or 4; fast copy: 1, 2, 4, 8 or 16
  bool rgb1555 = false;            // 2 bytes per pixel: 1555 rather than 565 (legacy colour depth 2)
  bool cacheable = false;          // in snooped memory
  bool compressed_front_buffer = false;   // scanned out with frame buffer compression (a fast copy into it is refused)
};

// X1/Y1 inclusive, X2/Y2 exclusive.
struct BltRect {
  int32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};

// Whether a ROP3 code reads the source or the pattern (each operand is one bit of the 3-input truth table).
constexpr bool rop_reads_source(uint8_t rop) { return (((rop >> 2) ^ rop) & 0x33) != 0; }
constexpr bool rop_reads_pattern(uint8_t rop) { return (((rop >> 4) ^ rop) & 0x0F) != 0; }

class IntelSklBlitter {
 public:
  explicit IntelSklBlitter(const IntelSklIdentity& identity) : identity_(identity), commands_(uint16_t{900}) {}

  // XY_COLOR_BLT of `rect` with `color` (the low bpp bits). `byte_mask` is for 32-bit pixels: bit 1 alpha, bit 0 RGB (3: both, 0 is
  // refused: it writes nothing). The ROP must not read a source (0xF0 writes the colour).
  [[nodiscard]] intel_mem::MemStatus fill(intel_mem::IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect, uint32_t color,
                                          uint8_t byte_mask = 3, uint8_t rop = kRopCopyPattern);
  // XY_SRC_COPY_BLT of `rect` of `dst` from (`src_x`, `src_y`) of `src`. The ROP must read the source and no pattern.
  [[nodiscard]] intel_mem::MemStatus copy(intel_mem::IntelMemCommandWriter& w, const BltSurface& src, int32_t src_x, int32_t src_y,
                                          const BltSurface& dst, BltRect rect, uint8_t byte_mask = 3, uint8_t rop = kRopCopySource);
  // XY_FAST_COPY_BLT. Source and destination must not overlap.
  [[nodiscard]] intel_mem::MemStatus fast_copy(intel_mem::IntelMemCommandWriter& w, const BltSurface& src, int32_t src_x, int32_t src_y,
                                               const BltSurface& dst, BltRect rect);
  // MI_FLUSH_DW ending a sequence; with `post` a dword or qword store of `value` to the GGTT `address` (8-byte aligned).
  [[nodiscard]] intel_mem::MemStatus finish(intel_mem::IntelMemCommandWriter& w, intel_mem::PostSync post = intel_mem::PostSync::None,
                                            uint64_t address = 0, uint64_t value = 0);

  // An immediate form: header (one of the blt::*Immediate* kHeader values), its fixed dwords, then `payload` and a zero dword when the
  // payload is odd. `*packet` is the fixed part, zeroed except the header, for the caller to fill. BadArgument when the length does not
  // fit the 8-bit field or the header is not an immediate form.
  [[nodiscard]] static intel_mem::MemStatus begin_immediate(intel_mem::IntelMemCommandWriter& w, uint32_t header,
                                                            ArrayView<const uint32_t> payload, ArrayView<uint32_t>* packet);

  // Dwords the last successful call wrote, and the number of blit commands in them (0 when the rectangle was dropped).
  uint32_t last_dwords() const { return last_dwords_; }
  uint32_t last_commands() const { return last_commands_; }

 private:
  struct FastState {
    bool valid = false;
    uint64_t src = 0, dst = 0;
    uint32_t tiling_bits = 0;   // dword 0 bits 21:8 and dword 1 bits 31:30 of the last fast copy
  };

  [[nodiscard]] intel_mem::MemStatus check_legacy_surface(const BltSurface& s, uint32_t* pitch_field, uint32_t* color_depth) const;

  const IntelSklIdentity& identity_;
  intel_mem::IntelMemCommands commands_;
  FastState fast_;
  uint32_t last_dwords_ = 0;
  uint32_t last_commands_ = 0;
};

// Resolves source and destination starts as the engine does with clipping off: a negative coordinate on either side moves both starts
// forward by the same amount. False when nothing is left (the blit is dropped).
[[nodiscard]] bool blt_resolve(int32_t* src_x, int32_t* src_y, BltRect* dst);

}  // namespace hardware::intel_skl
