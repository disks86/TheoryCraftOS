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
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4FfKernels.hpp"

namespace hardware::intel_gen4 {

struct ClipKernelDesc {
  intel_eu::ClipPrimitive primitive = intel_eu::ClipPrimitive::Triangle;
  uint32_t vue_slots = 3;              // header, NDC, position and outputs; at least 3
  uint32_t user_planes = 0;            // user planes pushed with the constants (0 to 6 on the 965, 8 on G4X/ILK)
  bool d3d_depth = false;              // near plane z >= 0 (API mode Direct3D) instead of z >= -w
  bool first_vertex_convention = false;
  uint32_t flat_slots = 0;             // bit s: VUE slot s is flat shaded (slots 3 to 31)
};
// The provoking vertex the flat copy takes: triangles 2 (last) or 0 (first), lines 1 or 0, points 0.
uint32_t clip_provoking_vertex(const ClipKernelDesc& desc);
// The vertex pool: the input vertices and the vertices clipping can create (two per plane for triangles, one for lines).
uint32_t clip_pool_vertices(const ClipKernelDesc& desc);
// The constant read length the clip state must ask for: the plane registers (0 without user planes).
uint32_t clip_constant_registers(const ClipKernelDesc& desc);

// BadArgument for fewer than 3 slots, more user planes than the group has, flat bits on slots 0 to 2, or a layout beyond 128 registers
// (large VUEs with many planes: the caller lowers the varyings or the plane count).
[[nodiscard]] KernelStatus build_clip_kernel(allocators::IAllocator& allocator, Group group, const ClipKernelDesc& desc,
                                             IntelGen4FfKernel& out);

}  // namespace hardware::intel_gen4
