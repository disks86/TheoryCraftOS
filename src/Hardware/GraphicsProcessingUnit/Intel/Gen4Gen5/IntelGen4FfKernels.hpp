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

// The driver's own EU kernels for the fixed-function stages of docs/Hardware/Intel/Gen4Gen5.md 11.7 to 11.9 (checklist 18.16), built
// with the ExecutionUnitIsa unit's assembler from the payloads and message sequences of ExecutionUnitIsa.md 11.12.10:
//
//  - the strips-and-fans setup kernel (11.9): z and 1/w copied into each vertex's position slot, perspective attributes multiplied by
//    their vertex's 1/w, then per register of two VUE slots the plane equation Cx, Cy, C0 written with a transposed URB write at offset
//    4 * i; flat slots take the provoking vertex's value (r1.1) with zero gradients; lines use the gradient along the line, points zero
//    gradients or the sprite-coordinate coefficients. One kernel per primitive class, or one that chooses the class from r1.0's
//    topology at run time (`SfPrimitiveClass::Any`, for draws whose clip stage turns triangles into lines or points);
//  - the geometry decomposition kernel (11.7): quads, quad strips, flat-shaded polygons and line loops turned into triangle lists or
//    line strips with the API's provoking vertex where the setup stage expects it, one URB entry per output vertex (FF_SYNC first on
//    Ironlake).
//
// The vertex and pixel kernels come from the ExecutionUnitIsa shader back end (IntelGen4Shaders); the clip kernel is IntelGen4ClipKernel.
// Every kernel runs NoMask in single program flow (the threads start with 4 channels enabled), Align1, and is assembled for the group's
// EU generation (965G/965GM: Gen4, G45/GM45: G45, Ironlake: Gen5).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFixedFunction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"

namespace hardware::intel_gen4 {

// The EU generation and device traits of a group (no 32x32 multiply, no 64-bit types on these chips).
intel_eu::Generation eu_generation(Group group);
intel_eu::DeviceTraits eu_device(Group group);

enum class KernelStatus : uint8_t {
  Ok,
  BadArgument,      // a description the stage cannot take (slot counts, an unknown mode)
  Assembly,         // the assembler refused (a bug: the code is generated here)
  OutOfMemory,
  Unsupported,      // the group has no such kernel (the media modes a chip lacks)
};
const char* kernel_status_name(KernelStatus status);

// An assembled fixed-function kernel and what its unit state needs to know about it.
struct IntelGen4FfKernel {
  explicit IntelGen4FfKernel(allocators::IAllocator& allocator) : code(allocator) {}
  intel_eu::AssembledKernel code;
  uint32_t grf_registers = 0;          // registers the thread uses (r0 to the last temporary)
  uint32_t vertex_read_length = 0;     // URB rows per vertex the stage reads (the unit state's vertex URB entry read length)
  uint32_t output_vertices = 0;        // geometry: URB entries written per thread
  uint32_t attribute_rows = 0;         // setup: attribute rows written per primitive (the windower reads twice as many 128-bit rows)
};

// --- Strips-and-fans setup kernel (11.9) -----------------------------------------------------------------------------------------

enum class SfPrimitiveClass : uint8_t { Point, Line, Triangle, Any };
// How a VUE slot is interpolated. The position slot (2) is always linear (it carries z and 1/w after the copy of step 1).
enum class SfInterpolation : uint8_t { Perspective, Linear, Flat, SpriteCoord };
inline constexpr uint32_t kSfMaxVueSlots = 30;
struct SfKernelDesc {
  SfPrimitiveClass primitive = SfPrimitiveClass::Triangle;
  uint32_t vue_slots = 3;                         // the VUE's slots: header, NDC, position and the outputs; 3 to 30
  // The attributes the pixel kernel reads: output slot s (2 the position, from 3 the varyings: pixel input s - 2) takes VUE slot
  // source[s] (0: the same slot), so the vertex outputs need not be in the pixel kernel's input order. output_slots 0: vue_slots.
  uint32_t output_slots = 0;                      // 3 to 30
  uint8_t source[kSfMaxVueSlots] = {};
  SfInterpolation slots[kSfMaxVueSlots] = {};     // indexed by output slot; slots 0 and 1 are not used
  bool sprite_lower_left = false;                 // the sprite origin: t runs against y
};
inline uint32_t sf_output_slots(const SfKernelDesc& d) { return d.output_slots ? d.output_slots : d.vue_slots; }
// The setup registers (r1.1 provoking vertex, r1.2 determinant, r1.3..r1.6 deltas, r1.3 point width) are as ExecutionUnitIsa.md 11.12.10
// gives them. The thread reads (vue_slots + 1) / 2 - 1 rows per vertex from URB offset 1 (`vertex_read_length`) and writes
// (output_slots + 1) / 2 - 1 attribute rows (`attribute_rows`).
// BadArgument for slot counts out of range, a source outside the VUE or naming slots 0 to 2, or an unknown interpolation mode.
[[nodiscard]] KernelStatus build_sf_kernel(allocators::IAllocator& allocator, Group group, const SfKernelDesc& desc, IntelGen4FfKernel& out);

// --- Geometry decomposition kernel (11.7) ----------------------------------------------------------------------------------------

enum class GsDecomposition : uint8_t {
  Quads,         // QUADLIST objects of 4 vertices: two triangles
  QuadStrip,     // QUADSTRIP objects of 4 vertices in strip order (outline 0 1 3 2): two triangles
  PolygonFlat,   // POLYGON objects delivered as fan triangles (polygon vertex 0 first): one triangle, provoking vertex = polygon vertex 0
  LineLoop,      // LINELOOP objects of 2 vertices: one line strip segment
};
struct GsKernelDesc {
  GsDecomposition kind = GsDecomposition::Quads;
  uint32_t vue_slots = 3;                         // 1 to 28 (a vertex is at most 14 URB rows)
  bool first_vertex_convention = false;           // provoking vertex: false = last (GL default), true = first
};
// The output vertex order of a decomposition: source vertex indices, in emission order. Each consecutive group of three (or two for a
// line loop) is one primitive. With the last-vertex convention the API's provoking vertex is put at triangle position 2 (the SF state's
// triangle-list provoking vertex 2), with the first-vertex convention at position 0; the winding of the outline is kept.
struct GsOrder {
  uint8_t vertex[6] = {};
  uint8_t count = 0;
  uint8_t per_primitive = 3;
  uint8_t input_vertices = 4;
  uint8_t topology = intel_eu::prim::kTriList;    // the output topology written in header DW2
};
GsOrder gs_output_order(const GsKernelDesc& desc);
[[nodiscard]] KernelStatus build_gs_kernel(allocators::IAllocator& allocator, Group group, const GsKernelDesc& desc, IntelGen4FfKernel& out);

}  // namespace hardware::intel_gen4
