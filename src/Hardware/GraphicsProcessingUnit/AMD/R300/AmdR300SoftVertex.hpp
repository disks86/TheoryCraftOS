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

// The CPU half of the transform path of the chips without a vertex engine (RS400, RS480, RS600, RS690, RS740; docs/Hardware/AMD/R300.md
// 11.2 and 11.5): the vertex shader runs on the CPU (AmdR300GraphicsDevice calls the module's function), and what it gives in clip
// space is clipped here against the six planes of Direct3D clip space (-w <= x <= w, -w <= y <= w, 0 <= z <= w, the convention the 3D
// device uses), divided by w and put through the viewport, so that the rasterizer gets window coordinates with clipping off
// (VAP_CLIP_CNTL bit 16) and VAP_VTE_CNTL = VTX_XY_FMT | VTX_Z_FMT (11.5).
//
// A window vertex is x, y, z (after the divide and the viewport) and 1 / w as its fourth component, then the varyings: the form the
// rasterizer interpolates perspective-correctly with these VTE bits (the document leaves the fourth component open; status file, gaps).
// Varyings are interpolated linearly in clip space where clipping makes a new vertex, which is perspective-correct.
//
// These integrated chips are x86 chipsets (R300.md 1), so this file is compiled for x86-64 only; it computes in floating point.
#pragma once

#if defined(__x86_64__)
#define AMD_R300_SOFT_VERTEX 1

#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

inline constexpr uint32_t kSoftMaxVaryings = 8;            // the eight texture-coordinate slots of the TCL bypass (11.2)
inline constexpr uint32_t kSoftClipPlanes = 6;
inline constexpr uint32_t kSoftMaxClipped = 3 + kSoftClipPlanes;   // each plane adds at most one corner to a convex polygon

struct SoftVertex {
  float clip[4] = {0, 0, 0, 1};
  float varying[kSoftMaxVaryings][4] = {};
};

// The viewport transform: window = ndc * scale + offset on each axis (z: the depth range).
struct SoftViewport {
  float scale[3] = {1, 1, 1};
  float offset[3] = {0, 0, 0};
};

// The signed distance of `v` to clip plane `plane` (0..5: w + x, w - x, w + y, w - y, z, w - z); inside where it is >= 0.
float soft_plane_distance(const SoftVertex& v, uint32_t plane);
bool soft_inside(const SoftVertex& v);

// Clips the triangle `in` (three vertices); `out` receives the corners of the clipped convex polygon in order (a fan from corner 0
// draws it). Returns the corner count: 0 when nothing is left, else 3 to kSoftMaxClipped. `varyings` (at most kSoftMaxVaryings) are
// interpolated with the position. `out` must hold kSoftMaxClipped vertices.
uint32_t soft_clip_triangle(ArrayView<const SoftVertex> in, uint32_t varyings, ArrayView<SoftVertex> out);
// Clips the line `in` (two vertices) into `out` (two vertices). False when nothing is left.
[[nodiscard]] bool soft_clip_line(ArrayView<const SoftVertex> in, uint32_t varyings, ArrayView<SoftVertex> out);

// The dwords of one window vertex with `varyings` varyings.
constexpr uint32_t soft_window_dwords(uint32_t varyings) { return 4 + 4 * varyings; }
// Writes the window vertex of `v` (already clipped, so w > 0) into `out` (soft_window_dwords(varyings) words, IEEE single bits).
// False when `out` is too short or w is not positive.
[[nodiscard]] bool soft_window_vertex(const SoftVertex& v, const SoftViewport& viewport, uint32_t varyings, ArrayView<uint32_t> out);

}  // namespace hardware::amd_r300

#endif  // __x86_64__
