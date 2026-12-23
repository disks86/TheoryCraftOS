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

// Clears, copies, blits and HiZ operations through the 3D pipeline (docs/Hardware/Intel/Gen6SandyBridge.md sections 11.7 and 11.11):
//
//  - `emit_rect_draw`: a rectangle list of three screen-space vertices with the vertex and geometry stages and the clipper disabled and
//    the viewport transform off, every state item of the 11.4 order emitted (all state is stale afterwards); the vertex data (VUE header,
//    position, the pixel shader's attributes) is written into the batch's state buffer;
//  - `emit_hiz_operation`: depth clear, depth resolve and HiZ resolve as such draws with the pixel shader disabled, the 3DSTATE_WM bit
//    and DEPTH_STENCIL_STATE of the 11.7 table, and the flushes before and after;
//  - the coordinate transforms of the blit kernels: a W-tiled stencil seen as a Y-tiled surface, and the 4x interleaved sample layout.
//
// The pixel shader kernels of clears and blits are the ExecutionUnitIsa unit's (the caller passes their offsets).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Depth.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Draw.hpp"

namespace hardware::intel_gen6 {

// ---------------------------------------------------------------- coordinate transforms (11.11)

struct Coord {
  uint32_t x, y;
  bool operator==(const Coord& o) const { return x == o.x && y == o.y; }
};
// Pixel (X, Y) of the Y-tiled view of a stencil buffer to pixel (X', Y') of the W-tiled stencil, and back.
constexpr Coord y_view_to_w(Coord p) {
  return Coord{((p.x & ~0xBu) >> 1) | ((p.y & 1u) << 2) | (p.x & 1u), ((p.y & ~1u) << 1) | ((p.x & 8u) >> 2) | ((p.x & 2u) >> 1)};
}
constexpr Coord w_to_y_view(Coord p) {
  return Coord{((p.x & ~5u) << 1) | ((p.y & 2u) << 2) | ((p.y & 1u) << 1) | (p.x & 1u), ((p.y & ~3u) >> 1) | ((p.x & 4u) >> 2)};
}
// Sample `s` (0 to 3) of pixel (X, Y) of a 4x interleaved surface to its single-sampled position, and back.
constexpr Coord msaa_encode(Coord p, uint32_t s) {
  return Coord{((p.x & ~1u) << 1) | ((s & 1u) << 1) | (p.x & 1u), ((p.y & ~1u) << 1) | (s & 2u) | (p.y & 1u)};
}
struct MsaaSample {
  Coord pixel;
  uint32_t sample;
};
constexpr MsaaSample msaa_decode(Coord q) {
  return MsaaSample{Coord{((q.x & ~3u) >> 1) | (q.x & 1u), ((q.y & ~3u) >> 1) | (q.y & 1u)}, (q.y & 2u) | ((q.x & 2u) >> 1)};
}
// The Y-tiled view of a stencil rectangle: twice the width and half the height (rounded up), in which the kernel discards the pixels
// that fall outside the stencil rectangle.
constexpr Coord stencil_y_view_size(Coord w_size) { return Coord{w_size.x * 2u, (w_size.y + 1u) / 2u}; }

// ---------------------------------------------------------------- rectangle draws

inline constexpr uint32_t kMaxRectAttributes = 14;   // VUE slots after the header and the position

// One vec4 per rectangle vertex (in the vertex order of the draw: (x1, y1), (x0, y1), (x0, y0)).
struct RectAttribute {
  float value[3][4];
};

struct RectDraw {
  // The render area: the drawing rectangle and the scissor, 1 to 8192 each.
  uint32_t width = 1, height = 1;
  // The rectangle, in pixels.
  float x0 = 0, y0 = 0, x1 = 1, y1 = 1;
  float z = 0;                                 // depth of the vertices
  ArrayView<const RectAttribute> attributes;   // pixel shader inputs (VUE slots 2 and up)
  uint64_t state_address = 0;                  // GPU address of the state buffer (the vertex data is read from it)
  uint32_t samples = 1;
  // State the caller wrote into the state buffer.
  CcPointers cc;                               // blend, depth/stencil, colour calculator (every change bit is set by the draw)
  uint32_t ps_binding_table = 0, ps_samplers = 0;
  uint32_t ps_constants = 0, ps_constant_bytes = 0;
  WmDesc wm;                                   // the kernel(s), or none (HiZ operations)
  const DepthBinding* depth = nullptr;         // null: no depth or stencil buffer
};

// Writes the vertex data and viewports into `state`, then emits the whole draw (preamble, viewports, URB through `urb`, CC pointers,
// binding table and sampler pointers, multisample, clip off, VS off with its PIPE_CONTROL, GS off, SF without the viewport transform,
// PS constants, WM, scissor, depth buffers, drawing rectangle, vertex buffer and elements, 3DPRIMITIVE RECTLIST) and marks every item
// stale in `dirty`. Nothing is written to `w` on failure (the state buffer is rolled back).
[[nodiscard]] intel_mem::MemStatus emit_rect_draw(intel_mem::IntelMemCommandWriter& w, StateBuffer& state, UrbState& urb,
                                                  DrawDirty& dirty, const TierLimits& limits, const RectDraw& draw, uint64_t scratch);

// ---------------------------------------------------------------- HiZ operations (11.7)

struct HizRequest {
  HizOperation operation = HizOperation::DepthClear;
  DepthBinding binding;             // depth and HiZ required; binding.level and binding.base_layer are operated (layers must be 1)
  uint64_t state_address = 0;
};
// Before: PIPE_CONTROL render-target and depth cache flush with CS stall. The draw of the whole level with the pixel shader disabled
// (WM maximum threads still non-zero), the WM bit and DEPTH_STENCIL_STATE of the operation (clear and HiZ resolve: depth write, test off;
// depth resolve: depth write, test NEVER). After: PIPE_CONTROL depth stall, then PIPE_CONTROL depth cache flush with CS stall.
// A depth clear needs the clear value in the binding and is refused for D16 levels whose width is not a multiple of 16. `tracker`
// (optional) is updated for the operated level and layer.
[[nodiscard]] intel_mem::MemStatus emit_hiz_operation(intel_mem::IntelMemCommandWriter& w, StateBuffer& state, UrbState& urb,
                                                      DrawDirty& dirty, const TierLimits& limits, const HizRequest& request,
                                                      uint64_t scratch, HizTracker* tracker = nullptr);

}  // namespace hardware::intel_gen6
