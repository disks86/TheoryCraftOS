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

// The driver-supplied geometry kernel that writes stream output on Sandy Bridge (docs/Hardware/Intel/Gen6SandyBridge.md 11.8; the message
// sequence of docs/Hardware/Intel/ExecutionUnitIsa.md 11.12.10, "Gen6 stream output"). Sandy Bridge has no stream-output stage: when a
// pipeline captures the vertices of its vertex stage, this kernel runs in the geometry stage, once per primitive of 1, 2 or 3 vertices:
//
//   1. the header register = a copy of r0;
//   2. with captured entries: room = SVBI 0 + vertex count <= the maximum index (r1 DW0 and DW4, "SVBI payload enable"); without room
//      the writes are skipped (the primitive still goes down the pipeline);
//   3. destination indices SVBI 0 + (0, 1, 2); a TRISTRIP_REVERSE triangle (r0 DW2 bits 4:0) takes (0, 2, 1) with the first vertex
//      provoking and (1, 0, 2) with the last, so that the buffer holds the triangle in its original winding;
//   4. per vertex and per entry, a streamed vertex buffer write (render cache, binding table entry = the entry's number) of a header
//      holding the entry's components in DW0 onward (component `first + i` of its VUE slot in DW i; the position's y negated when the
//      entry asks for it; zero for an output the vertex stage does not write) and the destination index in DW5; the last write commits,
//      and a move from the commit's register waits for it once the block is done;
//   5. the header copied from r0 again, FF_SYNC for one primitive (its response DW0 the first output handle), then each vertex written to
//      the URB unchanged (header DW2 = r0's topology << 2 with the primitive start / end bits), the vertex's last write allocating the
//      next handle unless it is the thread's last, which ends the thread. Triangles of decomposed polygons (QUADLIST, QUADSTRIP, POLYGON)
//      write vertices 0 and 1 only with r0 DW2 bit 8 and end the primitive only with bit 9 (`polygon_edges`).
//
// The hardware advances SVBI 0 by the vertex count itself (3DSTATE_GS "SVBI post-increment"), so the kernel never writes an index back.
// The kernel uses r0 to r(layout.total - 1) and m0 to m15, every instruction NoMask, flow control by JMPI only.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFixedFunction.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen6 {

inline constexpr uint32_t kSolMaxEntries = 64;          // one binding table entry each (kMaxSoVaryings)
inline constexpr uint32_t kSolMaxVueSlots = 2 * 63;     // the GS read length is 1 to 63 registers of two slots

// One captured value: `count` components of VUE slot `slot` from component `first` (first + count <= 4).
struct SolEntry {
  uint8_t slot = 1;
  uint8_t first = 0;
  uint8_t count = 4;
  bool negate_y = false;   // the slot is the position: component 1 is written negated (the interface's +Y up, Vulkan's +Y down)
  bool missing = false;    // the vertex stage does not write the value: zeros are written
};

struct SolKernelRequest {
  uint32_t vertices = 3;                         // 1 points, 2 lines, 3 triangles
  uint32_t vue_slots = 2;                        // slots of each input vertex (header and position included), 1 to kSolMaxVueSlots
  intel_eu::ProvokingVertex provoking = intel_eu::ProvokingVertex::First;
  bool polygon_edges = false;                    // triangles of decomposed polygons (see above); only with 3 vertices
  ArrayView<const SolEntry> entries;             // binding table entry e is entries[e]; empty: no stream output (a pass-through)
};

enum class SolKernelStatus : uint8_t {
  Ok,
  BadRequest,     // a count, slot or component out of range
  Assembly,       // the instruction set refused an instruction (a defect of this generator)
  OutOfMemory,
};
const char* sol_kernel_status_name(SolKernelStatus status);

// What the stage state (3DSTATE_GS, 11.8) needs for the kernel.
struct SolKernelFacts {
  uint32_t grf_start = 2;              // the vertices from r2 (r1 the SVBI payload)
  uint32_t urb_read_length = 1;        // registers of each input vertex
  uint32_t binding_table_entries = 0;  // the entries' surfaces
  uint32_t vertices_per_primitive = 1; // the SVBI post-increment value
  uint32_t registers = 0;              // GRF registers the kernel uses
};

// Builds the kernel into `code` (8-byte units: compacted instructions take one, native ones two; ready to be copied to GPU memory).
[[nodiscard]] SolKernelStatus build_sol_kernel(allocators::IAllocator& allocator, const SolKernelRequest& request, List<uint64_t>& code,
                                               SolKernelFacts* facts);

}  // namespace hardware::intel_gen6
