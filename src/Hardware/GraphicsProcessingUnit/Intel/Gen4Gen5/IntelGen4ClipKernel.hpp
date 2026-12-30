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

// The clip kernel of docs/Hardware/Intel/Gen4Gen5.md 11.8 (checklist 18.16), with the payload and messages of ExecutionUnitIsa.md
// 11.12.10. The clipper hands the kernel every object it neither accepts nor rejects trivially, with the OR of its vertices' outcodes in
// r0 DW2. The kernel turns them into a plane mask (fixed planes in bits 5:0 in the order z <= w, z >= -w, y <= w, y >= -w, x <= w,
// x >= -w; user planes from bit 6), and clips against every plane in the mask:
//
//  - triangles: Sutherland-Hodgman over a list of vertex addresses (two lists of byte addresses swapped after each plane, read and
//    written through a0), new vertices taken from a pool after the three input vertices; the result goes out as a TRIFAN, one URB entry
//    per vertex (allocate and complete on all but the last, complete and EOT on the last); fewer than three vertices left: nothing;
//  - lines: each endpoint outside a plane is replaced by the intersection; both outside: nothing; out as a LINESTRIP of two vertices;
//  - points: outside any plane in the mask: nothing; else the point as a POINTLIST.
//
// A new vertex interpolates every row of its VUE linearly in clip space from the edge's inside-to-outside parameter t = d0 / (d0 - d1);
// its header slot is the first vertex's (the Gen4 negative-W bit 6 cleared), its NDC slot is computed again from the new position as
// (x/w, y/w, z/w, 1/w). Flat-shaded slots are first copied from the provoking vertex into the other input vertices, so that every
// vertex of the output carries the provoking value whatever the setup stage takes. A thread that writes nothing ends with the header-only
// URB write. On Ironlake FF_SYNC is sent once, right before the first URB message of either path.
//
// Fixed planes use the clip-space position directly (d = w -+ c; the near plane is z >= 0 in Direct3D mode); user plane k is the vec4 at
// constant 6 + k of the pushed plane block (the CURBE layout of 11.4: the six fixed planes, then the user planes, two per register).
// The 965's negative 1/W flag (r0 DW2 bit 20) and the bad-outcodes flag (bit 13) mark all six fixed planes as crossed: the outcodes are
// undefined then, and clipping against a plane no vertex is outside of leaves the primitive unchanged.
//
// The rasterizer state of the 3D interface (kFeature2RasterizerState), which 11.8 puts in the clip kernel ("two-sided polygon mode
// decomposition (unfilled triangles into lines or points, with edge flags) and polygon offset selection for unfilled modes"); the clip
// state's mode must then be "clip non-rejected", so that the kernel sees every triangle:
//
//  - depth_clip off (every class): the near and far planes leave the plane mask, so z is not clipped (the clip state's viewport Z test is
//    off too, 11.8; the colour calculator clamps the depth to CC_VIEWPORT instead);
//  - the facing of a triangle is the sign of the 3x3 determinant n_z = det[x y w] of its clip-space positions times the viewport's
//    1/m00 * 1/m11 (the orientation of the visible part of a triangle in window space, whatever the signs of its w): above zero it
//    winds clockwise on the target (row 0 at the top), the convention of SF_STATE's front winding. n_z == 0 (seen edge-on) draws nothing;
//  - depth_bias: the plane of the triangle in clip space, (n_x, n_y, n_z, n_w) from the 3x3 cofactors, gives the window-space depth
//    slopes dz/dx = -m22 n_x / (n_z m00) and dz/dy = -m22 n_y / (n_z m11); the bias is constant * r + slope * max(|dz/dx|, |dz/dy|)
//    limited by the clamp (NaN: 0), r the constant unit of a normalised format or, for a float format, 2^(e - 23) with e the exponent
//    of the largest window depth of the clipped polygon's vertices (0 below the smallest normal unit), as graphics::depth_bias_value
//    defines it. bias / m22 is added to every output vertex's NDC z (and bias * w / m22 to its clip-space z), so every fragment's
//    window depth moves by the bias (none when m22 is 0: the depth range is a single value the clamp gives back anyway);
//  - wireframe: the kernel culls (the setup stage culls triangles only and gets lines), carries an edge flag in bit 16 of each list
//    entry through Sutherland-Hodgman (an input edge is a polygon edge, an edge along a plane is not; the edge from a new vertex where
//    the polygon re-enters keeps the outside vertex's flag) and writes each flagged edge of the clipped polygon as a LINESTRIP of two
//    vertices, LINESTRIP_BF for a back face (Commands companion, 3D_Prim_Topo_Type 19: the back-facing form, which the colour
//    calculator's double-sided stencil takes as a back face), then ends with the header-only write.
//
// The raster constants are two registers after the plane registers (clip_raster_register): see fill_clip_raster_constants.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4FfKernels.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen4 {

struct ClipKernelDesc {
  intel_eu::ClipPrimitive primitive = intel_eu::ClipPrimitive::Triangle;
  uint32_t vue_slots = 3;              // header, NDC, position and outputs; at least 3
  uint32_t user_planes = 0;            // user planes pushed with the constants (0 to 6 on the 965, 8 on G4X/ILK)
  bool d3d_depth = false;              // near plane z >= 0 (API mode Direct3D) instead of z >= -w
  bool first_vertex_convention = false;
  uint32_t flat_slots = 0;             // bit s: VUE slot s is flat shaded (slots 3 to 31)
  bool depth_clip = true;              // clip against the near and far planes
  // Triangles only:
  bool wireframe = false;              // the polygon's edges as lines (the kernel culls)
  bool cull_front = false, cull_back = false;   // with wireframe: the faces the kernel drops
  bool front_ccw = true;               // with wireframe: front faces wind counter-clockwise on the target (SF_STATE's front winding)
  bool depth_bias = false;             // the raster constants' bias added to the output vertices
};
// The provoking vertex the flat copy takes: triangles 2 (last) or 0 (first), lines 1 or 0, points 0.
uint32_t clip_provoking_vertex(const ClipKernelDesc& desc);
// The vertex pool: the input vertices and the vertices clipping can create (two per plane for triangles, one for lines).
uint32_t clip_pool_vertices(const ClipKernelDesc& desc);
// Whether the kernel reads the raster constants (a triangle kernel with wireframe or depth bias).
bool clip_reads_raster(const ClipKernelDesc& desc);
// The constant read length the clip state must ask for: the plane registers (0 without user planes); with the raster constants the
// plane registers, the two raster registers and one of padding when that is odd (the CURBE is read in pairs of registers).
uint32_t clip_constant_registers(const ClipKernelDesc& desc);
// The raster constants' first register, counted from the first constant register (the plane registers come first).
uint32_t clip_raster_register(const ClipKernelDesc& desc);

// What the raster constants are made from: the SF viewport's scales and z translation (window = m * ndc + translation) and the depth
// bias of graphics::DepthBias (unorm_bits 0 for a float depth format).
struct ClipRasterInput {
  float m00 = 1, m11 = 1, m22 = 1, m32 = 0;
  float constant = 0, slope = 0, clamp = 0;
  uint8_t unorm_bits = 0;
};
inline constexpr uint32_t kClipRasterDwords = 16;   // two registers
// The 16 dwords (float bit patterns): 1/m00, 1/m11, m22, m32, constant, slope, clamp, the constant unit of a normalised format (0 for a
// float one), then 1/m22 (0 when m22 is 0) and seven zeros. A scale of 0 gives a reciprocal of 0 (nothing is drawn for it anyway).
// False when `out` is not 16 dwords.
[[nodiscard]] bool fill_clip_raster_constants(const ClipRasterInput& in, ArrayView<uint32_t> out);

// BadArgument for fewer than 3 slots, more user planes than the group has, flat bits on slots 0 to 2, a layout beyond 128 registers
// (large VUEs with many planes: the caller lowers the varyings or the plane count), or the triangle options (wireframe, culling, depth
// bias) on lines or points.
[[nodiscard]] KernelStatus build_clip_kernel(allocators::IAllocator& allocator, Group group, const ClipKernelDesc& desc,
                                             IntelGen4FfKernel& out);

}  // namespace hardware::intel_gen4
