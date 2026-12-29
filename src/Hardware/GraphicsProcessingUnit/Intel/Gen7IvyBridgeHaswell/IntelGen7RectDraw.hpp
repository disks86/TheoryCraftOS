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

// The one-rectangle draw the HiZ operations and the fast colour clear and resolve are made of (docs/Hardware/Intel/
// Gen7IvyBridgeHaswell.md section 11, "Depth, stencil and HiZ buffers" and "Fast colour clear and multisample control surfaces"):
// RECTLIST with 3 vertices, the viewport transform off, the clipper off with its perspective divide off, solid fill, no culling, every
// geometry stage and stream output off, blending off, one layer per draw. The pixel shader is either absent (thread dispatch off in
// 3DSTATE_WM, 16-pixel dispatch still enabled in 3DSTATE_PS because the hardware needs one dispatch mode, maximum threads programmed,
// Haswell's sample mask 1) or a kernel that writes a constant colour (the fast clear and resolve).
//
// The draw follows the draw-time rules it touches: the Ivy Bridge PIPE_CONTROL before 3DSTATE_VS, the Ivy Bridge GT2 CS stall when
// the GS enable changes, 3DSTATE_SF's depth format, the inclusive vertex-buffer end address and Ivy Bridge's two extra bytes, and the
// constant slots (encode_constants, section 11 "Constants").
//
// The vertices: the vertex shader is off, so the vertex fetcher writes the URB entry itself: element 0 is the entry's header (all
// zeros), element 1 the position (x, y, z from the buffer, w = 1.0). Pixel coordinates go in directly (no viewport transform). The
// header-element layout is not in the document (status file, open gaps).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Surface.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Urb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

// The three vertices of a RECTLIST (x, y, z each): (x1, y1), (x0, y1), (x0, y0).
inline constexpr uint32_t kRectVertexDwords = 9;
inline constexpr uint32_t kRectVertexPitch = 12;
// Bytes to allocate for them: Ivy Bridge reads up to 2 bytes past the last element (section 11), rounded to a dword.
uint32_t rect_vertex_allocation(const Gen7Variant& variant);
// The IEEE single bit pattern of a whole number below 2^24 (exact); larger values are rounded down to a representable one.
uint32_t float_bits_of(uint32_t value);
// Fills the vertex buffer of a rectangle; `z_bits` is the depth (a float's bits).
void rect_vertices(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t z_bits, uint32_t (&out)[kRectVertexDwords]);

// 3DSTATE_WM DW1 bits of the HiZ operations (one at most).
inline constexpr uint32_t kWmDepthBufferClear = 1u << 30, kWmDepthBufferResolve = 1u << 28, kWmHizResolve = 1u << 27;
// 3DSTATE_PS DW4 bits of the colour operations (one at most).
inline constexpr uint32_t kPsFastClear = 1u << 8, kPsResolve = 1u << 6;

// One push-constant range of a stage: a 32-byte aligned address and its length in 32-byte units.
struct ConstantRange {
  uint32_t address = 0;
  uint32_t length = 0;
};
inline constexpr uint32_t kConstantSlots = 4;
inline constexpr uint32_t kMaxConstantUnits = 64;   // 2048 bytes per stage
// The 6 body dwords of 3DSTATE_CONSTANT_xS (section 11, "Constants"): Ivy Bridge and Bay Trail fill the slots from 0, Haswell from 3
// down; `mocs` goes with the first buffer dword. BadArgument for more than four ranges, an empty or misaligned range, more than 64
// units in all, or a MOCS that does not fit.
[[nodiscard]] intel_mem::MemStatus encode_constants(const Gen7Variant& variant, ArrayView<const ConstantRange> ranges, uint8_t mocs,
                                                    uint32_t (&body)[6]);

struct RectDraw {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // pixels; right and bottom exclusive
  uint32_t samples = 1;                       // 1, 4 or 8
  uint32_t vertex_address = 0;                // the buffer rect_vertices() filled (dword aligned)
  uint8_t vertex_mocs = 0;
  // Offsets from the dynamic state base, 64-byte aligned: DEPTH_STENCIL_STATE, COLOR_CALC_STATE, BLEND_STATE.
  uint32_t depth_stencil_state = 0, color_calc_state = 0, blend_state = 0;
  DepthFormat sf_depth_format = DepthFormat::D16Unorm;   // the bound depth buffer's format (D16 when there is none)
  uint32_t wm_bits = 0;                       // kWmDepthBufferClear, kWmDepthBufferResolve or kWmHizResolve
  // Pixel shader (0: none, thread dispatch off).
  uint32_t ps_kernel = 0;                     // instruction-base offset, 64-byte aligned
  uint32_t ps_binding_table = 0;              // surface-state-base offset, 32-byte aligned
  uint32_t ps_binding_entries = 0;
  uint32_t ps_grf_start = 0;                  // dispatch GRF start of the constant/setup data
  ConstantRange ps_constants;                 // the colour of a fast clear (length 0: none)
  uint8_t constant_mocs = 0;
  uint32_t ps_bits = 0;                       // kPsFastClear or kPsResolve
  bool gs_was_enabled = false;                // the GS of the previous draw (the Ivy Bridge GT2 rule)
};

inline constexpr uint32_t kRectDrawMaxDwords = 192;

// The whole rectangle draw, all of it or nothing (NoSpace). BadArgument for an empty or too large rectangle, a sample count other
// than 1, 4 or 8, a misaligned pointer, more than one operation bit, a HiZ operation with a pixel shader or a colour operation without
// one.
[[nodiscard]] intel_mem::MemStatus emit_rect_draw(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control,
                                                  const Gen7Variant& variant, const ScratchTarget& scratch, const RectDraw& draw);

}  // namespace hardware::intel_gen7
