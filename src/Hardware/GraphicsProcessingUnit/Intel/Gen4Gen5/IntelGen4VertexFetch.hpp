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

// Vertex fetch of docs/Hardware/Intel/Gen4Gen5.md 11.5:
//
//  - 3DSTATE_VERTEX_BUFFERS: up to 17 buffers (index 0..16), pitch within the field (2047 bytes on 965/G4X, 4095 on Ironlake), the
//    start address, on Ironlake the end address = the last valid byte (the hardware bounds-checks against it), per-instance buffers
//    with their step rate. The 965/G4X layout has a "max index" dword in place of the end address; it is written 0, as the reference
//    does (open gap in the status file).
//  - 3DSTATE_VERTEX_ELEMENTS: up to 18 elements; element i lands at VUE dword 4 * i; missing components filled with 0, 0, 0, 1 (1.0
//    for float formats, integer 1 for integer ones); with no attribute at all one R32G32B32A32_FLOAT element storing 0, 0, 0, 1.0; the
//    vertex/instance ID element (base vertex and base instance from a driver buffer in components 0 and 1, controls 5 and 6 on 2 and 3);
//    the edge flag as the last element (store source on component 0, no store on the others). Formats the fetcher cannot convert are
//    fetched raw (`vertex_fetch_format`) and fixed up by the VS kernel.
//  - 3DSTATE_INDEX_BUFFER: format = index size / 2, start address, end address = last valid byte, cut index enable.
//  - 3DPRIMITIVE: topology, sequential or random access, counts, instance count at least 1, start instance (G4X/ILK), base vertex;
//    `plan_primitive` picks native topologies, the reference's shortcuts (a quad strip as a triangle strip and a single quad as a fan
//    with solid fill and smooth shading), the cases that need the decomposing GS kernel, and drops dangling vertices.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4StateCommon.hpp"

namespace hardware::intel_gen4 {

inline constexpr uint32_t kMaxVertexBuffers = 17;
inline constexpr uint32_t kMaxVertexElements = 18;
inline constexpr uint8_t kNoComponent = 0xFF;

struct VertexBuffer {
  uint32_t index = 0;           // 0..16
  bool per_instance = false;
  uint32_t step_rate = 0;       // instances per element step (per-instance buffers)
  uint32_t pitch = 0;           // bytes
  uint32_t address = 0;         // GGTT address of the first byte
  uint32_t size = 0;            // bytes, at least 1
};
// BadArgument: no buffer, more than 17, an index out of range or repeated, a pitch beyond the field, an empty buffer, an end beyond
// 32 bits, a step rate on a per-vertex buffer.
[[nodiscard]] MemStatus emit_vertex_buffers(GenIndex gen, ArrayView<const VertexBuffer> buffers, IntelMemCommandWriter& w);

// One source attribute of the vertex shader.
struct VertexAttribute {
  uint32_t buffer = 0;          // vertex buffer index
  uint32_t offset = 0;          // byte offset in the vertex, 0..2047
  uint16_t format = 0;          // the source format code (Gen4Gen5.Formats.md, column VB)
  uint8_t components = 4;       // components the format delivers, 1..4
  bool integer = false;         // an integer (UINT/SINT) format: the fill value 1 is an integer
};
struct VertexElementsRequest {
  ArrayView<const VertexAttribute> attributes;
  // Vertex and instance ID (11.5): one more element after the attributes, reading base vertex and base instance (two 32-bit values)
  // from `system_buffer` and storing vertex ID and instance ID in components 2 and 3.
  bool system_values = false;
  uint32_t system_buffer = 0;
  uint32_t system_offset = 0;
  // The other form of that element (`system_from_buffer`), the one the EU unit's vertex kernels read: the vertex ID fetched as R32_UINT
  // from `system_buffer` into `vertex_id_component` (only component 0 can take a 32-bit source), the instance ID (control 6) into
  // `instance_id_component`, 0 in the others; kNoComponent leaves a value out. The buffer is the caller's identity buffer: the dword at
  // fetch index i holds i, so the component receives the fetch index, the base vertex already added (TGSI's VERTEXID).
  bool system_from_buffer = false;
  uint8_t vertex_id_component = 0xFF;
  uint8_t instance_id_component = 0xFF;
  // The edge flag: the last element, one component.
  bool edge_flag = false;
  VertexAttribute edge;
};
// Elements the request makes (the no-attribute element counts as one).
uint32_t vertex_element_count(const VertexElementsRequest& request);
// BadArgument: more than 18 elements, a component count outside 1..4, a buffer index out of range, a format the generation cannot
// fetch (VB column), an offset beyond the field.
[[nodiscard]] MemStatus emit_vertex_elements(GenIndex gen, const VertexElementsRequest& request, IntelMemCommandWriter& w);

// Fetch substitution (11.5): formats the fetcher cannot convert are fetched as a raw integer format and fixed up by the VS kernel.
enum class VertexFixup : uint8_t {
  None,
  Unpack1010102,     // fetched as R32_UINT; the kernel extracts 10, 10, 10, 2 bits (normalises, scales or sign-extends)
  Widen3To4,         // a three-component 8- or 16-bit integer or 16-bit float format fetched as its four-component form (two bytes
                     // more read at most); the element's control stores W, so the fourth source component never reaches the kernel
};
enum class VertexBase : uint8_t { Unorm, Snorm, Uscaled, Sscaled, Uint, Sint, Float };
struct VertexFormatChoice {
  uint16_t format = 0;
  uint8_t components = 4;
  bool integer = false;
  VertexFixup fixup = VertexFixup::None;
};
// The format to fetch an attribute of `components` channels of `bits` each (8, 16, 32) with `base` interpretation, or a packed
// 10-10-10-2 (`packed_1010102`, `bgra` for the BGRA order). Unsupported when the chip cannot fetch it even with a fix-up.
[[nodiscard]] MemStatus vertex_fetch_format(GenIndex gen, VertexBase base, uint32_t bits, uint32_t components, bool packed_1010102,
                                            bool bgra, VertexFormatChoice* out);
// Whether the generation's fetcher takes the format code (the VB column of the Formats companion).
bool vertex_format_supported(GenIndex gen, uint16_t format);

struct IndexBuffer {
  uint32_t index_bytes = 2;     // 1, 2, 4
  uint32_t address = 0;         // aligned to the index size
  uint32_t size = 0;            // bytes, a multiple of the index size, at least one index
  bool cut_index = false;
};
[[nodiscard]] MemStatus emit_index_buffer(GenIndex gen, const IndexBuffer& ib, IntelMemCommandWriter& w);

struct Primitive {
  uint32_t topology = 0;        // enums::PrimTopoType3d
  bool indexed = false;         // random access through the index buffer
  uint32_t vertex_count = 0;    // per instance
  uint32_t start = 0;           // first vertex or first index
  uint32_t instance_count = 1;  // at least 1
  uint32_t start_instance = 0;  // G4X, ILK
  int32_t base_vertex = 0;
};
// BadArgument: a topology outside the companion's list, an instance count of 0, a start instance on the 965.
[[nodiscard]] MemStatus emit_primitive(GenIndex gen, const Primitive& prim, IntelMemCommandWriter& w);

// The API's primitive modes and how they reach the hardware.
enum class DrawMode : uint8_t { Points, Lines, LineStrip, LineLoop, Triangles, TriangleStrip, TriangleFan, Quads, QuadStrip, Polygon, Rects };
struct PrimitivePlan {
  uint32_t topology = 0;
  uint32_t vertex_count = 0;    // after dropping dangling vertices; 0 means nothing to draw
  bool needs_gs = false;        // the decomposing GS kernel (11.7) must be enabled
};
// `solid_fill`: polygon mode fill on both faces; `smooth`: smooth shading. Flat shading or an unfilled mode sends polygons and line
// loops through the GS; quads and quad strips need it unless the reference's shortcut applies.
PrimitivePlan plan_primitive(DrawMode mode, uint32_t count, bool solid_fill, bool smooth);

}  // namespace hardware::intel_gen4
