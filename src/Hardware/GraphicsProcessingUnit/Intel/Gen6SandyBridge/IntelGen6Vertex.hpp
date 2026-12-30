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

// Vertex input, drawing and stream output on Sandy Bridge (docs/Hardware/Intel/Gen6SandyBridge.md sections 11.6 and 11.8):
//
//  - 3DSTATE_VERTEX_BUFFERS (inclusive end addresses), 3DSTATE_VERTEX_ELEMENTS (component controls from the format, the constant
//    element when there are no attributes, vertex and instance ID, the edge flag as the last element), the formats the vertex fetcher
//    cannot convert and the fetch format and shader fix-up that replace them, 3DSTATE_INDEX_BUFFER, 3DPRIMITIVE;
//  - stream output through the geometry shader: the buffer surfaces of the SO binding table sized so that a vertex that does not fit
//    is rejected, the four 3DSTATE_GS_SVB_INDEX commands, and the running vertex count software keeps across batches.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Render.hpp"

namespace hardware::intel_gen6 {

// ---------------------------------------------------------------- vertex formats (11.6)

// Formats the API may ask for that the vertex fetcher cannot convert (they have no Surface Format value, or none with vertex input in
// the Formats companion). Each is fetched as another format and fixed up in the vertex shader.
enum class EmulatedVertexFormat : uint8_t {
  None,
  R10G10B10A2Snorm, R10G10B10A2Uscaled, R10G10B10A2Sscaled, R10G10B10A2Sint,
  B10G10R10A2Unorm, B10G10R10A2Snorm, B10G10R10A2Uscaled, B10G10R10A2Sscaled, B10G10R10A2Uint, B10G10R10A2Sint,
  R8G8B8Uint, R8G8B8Sint, R16G16B16Uint, R16G16B16Sint,
};

// What the vertex shader must do with the fetched value.
enum class VertexFixup : uint8_t {
  None,
  Unorm1010102,    // the four fields of R10G10B10A2_UINT divided by 1023 / 3
  Snorm1010102,    // sign-extended, then divided by 511 / 1 and clamped to -1
  Uscaled1010102,  // converted to float
  Sscaled1010102,  // sign-extended, converted to float
  Sint1010102,     // sign-extended
  Uint1010102,     // as fetched
  Integer3,        // a 3-component integer format fetched as its 4-component counterpart: w forced to 1
};

struct VertexFetch {
  uint16_t format = 0;          // the Source Element Format written
  uint8_t components = 0;       // components the format has in memory (1 to 4)
  bool integer = false;         // a missing w is STORE_1_INT, not STORE_1_FP
  VertexFixup fixup = VertexFixup::None;
  bool swap_red_blue = false;   // BGRA: the shader swaps x and z after the fix-up
};

// The fetch plan for a hardware format (must have vertex input in the Formats companion) or an emulated one (`format` ignored).
[[nodiscard]] bool vertex_fetch(uint16_t format, EmulatedVertexFormat emulated, VertexFetch* out);
// Components (R, G, B, A, L, I channels) and whether the format is an integer one, from its Formats companion name.
[[nodiscard]] bool format_components(uint16_t format, uint8_t* components, bool* integer);

// ---------------------------------------------------------------- vertex buffers and elements

struct VertexBuffer {
  uint32_t index = 0;          // 0 to 32
  bool per_instance = false;
  uint32_t pitch = 0;          // bytes, 0 to 2048
  uint64_t address = 0;        // GPU address
  uint64_t size = 0;           // bytes; 0: a null vertex buffer (the fetcher returns zeros)
  uint32_t step_rate = 0;      // instances per element (0 for per-vertex data)
};
inline constexpr uint32_t kMaxVertexPitch = 2048;
uint32_t vertex_buffers_dwords(uint32_t count);
// 1 to 33 buffers with distinct indices. End address = the last valid byte (inclusive).
[[nodiscard]] intel_mem::MemStatus emit_vertex_buffers(intel_mem::IntelMemCommandWriter& w, ArrayView<const VertexBuffer> buffers);

struct VertexElement {
  enum class Kind : uint8_t {
    Attribute,     // `buffer`, `offset`, `format` / `emulated`
    SystemValues,  // vertex ID in x and / or instance ID in y (STORE_VID / STORE_IID), z and w 0
  };
  Kind kind = Kind::Attribute;
  uint32_t buffer = 0;
  uint32_t offset = 0;         // bytes, below 2048
  uint16_t format = 0;
  EmulatedVertexFormat emulated = EmulatedVertexFormat::None;
  bool edge_flag = false;      // must be the last element; only its first component is used
  bool vertex_id = false, instance_id = false;   // SystemValues
  // Attribute: w is the constant 1 (STORE_1_FP, STORE_1_INT for an integer format) even where the format has a fourth component
  // (a B8G8R8X8 attribute fetched as B8G8R8A8).
  bool w_one = false;
  // SystemValues: the instance ID is not STORE_IID but component y of an R32G32_UINT element read from `buffer` at `offset` (a
  // per-instance buffer of (0, n) pairs, so that the ID can start at a value of the caller's choosing).
  bool instance_id_from_buffer = false;
};
uint32_t vertex_elements_dwords(uint32_t count);
// 0 to 34 elements (none: one valid element storing 0, 0, 0, 1.0). `fixups` (optional, one per element) receives each element's plan.
[[nodiscard]] intel_mem::MemStatus emit_vertex_elements(intel_mem::IntelMemCommandWriter& w, ArrayView<const VertexElement> elements,
                                                        ArrayView<VertexFetch> fixups = {});

// ---------------------------------------------------------------- index buffer and 3DPRIMITIVE

enum class IndexFormat : uint8_t { Byte = 0, Word = 1, Dword = 2 };
struct IndexBuffer {
  IndexFormat format = IndexFormat::Word;
  bool cut_index = false;      // primitive restart with the all-ones index
  uint64_t address = 0;        // aligned to the index size
  uint64_t size = 0;           // bytes, a non-zero multiple of the index size
};
inline constexpr uint32_t kIndexBufferDwords = 3;
[[nodiscard]] intel_mem::MemStatus emit_index_buffer(intel_mem::IntelMemCommandWriter& w, const IndexBuffer& buffer);

struct Primitive {
  uint32_t topology = 4;       // state::x3d_prim_topo_type (TRILIST)
  bool indexed = false;
  uint32_t vertex_count = 0;   // per instance
  uint32_t start = 0;          // start vertex or start index
  uint32_t instance_count = 1; // at least 1
  uint32_t start_instance = 0;
  int32_t base_vertex = 0;     // added to each index
  bool internal_vertex_count = false;   // use the count recorded by stream output (dword 1 is then 0)
};
inline constexpr uint32_t kPrimitiveDwords = 6;
// BadArgument for an unknown topology, an adjacency topology without a geometry shader, no instances, or a count with the internal one.
[[nodiscard]] intel_mem::MemStatus emit_primitive(intel_mem::IntelMemCommandWriter& w, const Primitive& primitive, bool gs_active);

// ---------------------------------------------------------------- stream output (11.8)

struct SoBuffer {
  uint64_t address = 0;        // GPU address, dword aligned
  uint32_t size = 0;           // bytes, a multiple of 4
  uint32_t stride = 0;         // bytes per vertex, a non-zero multiple of 4, at most 2048
};
struct SoVarying {
  uint32_t buffer = 0;         // index into the bound buffers (0 to 3)
  uint32_t offset = 0;         // dwords from the start of a vertex
  uint32_t components = 4;     // 1 to 4
};
inline constexpr uint32_t kMaxSoBuffers = 4;
inline constexpr uint32_t kMaxSoVaryings = 64;

// The geometry of one varying's buffer surface: n = max(buffer_end - offset - components, 0) + stride (dwords), declared n * 4 bytes,
// entry count n * 4 / stride bytes.
struct SoSurface {
  uint16_t format = 0;         // R32_FLOAT to R32G32B32A32_FLOAT
  uint64_t address = 0;        // buffer start + offset
  uint32_t entries = 0;
  uint32_t pitch = 0;          // the stride in bytes
};
[[nodiscard]] bool so_surface(const SoBuffer& buffer, const SoVarying& varying, SoSurface* out);
// Writes one RENDER_SURFACE_STATE per varying (32-byte aligned) and their offsets in `surfaces` (sized to the varyings), in varying
// order: the front of the GS binding table.
[[nodiscard]] intel_mem::MemStatus write_so_surfaces(StateBuffer& state, ArrayView<const SoBuffer> buffers,
                                                     ArrayView<const SoVarying> varyings, ArrayView<uint32_t> surfaces);

// The maximum index of SVBI 0: the smallest size / stride over the bound buffers.
[[nodiscard]] bool so_max_index(ArrayView<const SoBuffer> buffers, uint32_t* max_index);
// The four 3DSTATE_GS_SVB_INDEX: index 0 with `vertex_count` and `max_index`, 1 to 3 with 0 and 0xFFFFFFFF.
inline constexpr uint32_t kSvbIndexDwords = 4 * 4;
[[nodiscard]] intel_mem::MemStatus emit_svb_indices(intel_mem::IntelMemCommandWriter& w, uint32_t vertex_count, uint32_t max_index);

// The running vertex count of the bound stream-output buffers, kept by software across batches (11.8) and reloaded with
// emit_svb_indices before the next draw that writes stream output. Owned by the thread building the context's batches.
class SoState {
 public:
  void bind(uint32_t max_index) {
    max_index_ = max_index;
    vertices_ = 0;
  }
  // The number of primitives the hardware wrote (SO_NUM_PRIMS_WRITTEN, 11.10) times their vertex count advances the index.
  void record(uint64_t primitives_written, uint32_t vertices_per_primitive);
  uint32_t vertices() const { return vertices_; }
  uint32_t max_index() const { return max_index_; }
  [[nodiscard]] intel_mem::MemStatus emit(intel_mem::IntelMemCommandWriter& w) const { return emit_svb_indices(w, vertices_, max_index_); }

 private:
  uint32_t vertices_ = 0;
  uint32_t max_index_ = 0;
};

}  // namespace hardware::intel_gen6
