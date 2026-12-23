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

// The fixed-function kernels of Gen4 to Gen6 (docs/Hardware/Intel/ExecutionUnitIsa.md 11.12.10; checklist item H4): the Gen4/5 clip kernel,
// the Gen4/5 strips-and-fans (setup, SF) kernel, the Gen4/5 geometry kernel that decomposes primitives, and the Gen6 geometry kernel that
// writes transform feedback (stream output). What a driver needs to build them: the primitive topology codes, the r0 and r1 fields these
// threads read, the plane mask and the fixed plane table of the clipper, each kernel's register layout, and the exact sequence of URB and
// streamed-vertex-buffer messages each output primitive takes (descriptors, header DW2 values, allocate, complete and EOT).
//
// No floating point here (the AArch64 kernel has no FP registers): payload values that are floats are passed as their bit patterns, and the
// arithmetic on them (plane equations, the clip itself) is what the EU kernel computes, not this code.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuPayload.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_eu {

// --- Primitive topology (compiler/intel_prim.h codes, in r0 DW2 bits 4:0 and the URB write header DW2 bits 6:2) ------------------------

namespace prim {
inline constexpr uint8_t kPointList = 0x01, kLineList = 0x02, kLineStrip = 0x03, kTriList = 0x04, kTriStrip = 0x05, kTriFan = 0x06,
                         kQuadList = 0x07, kQuadStrip = 0x08, kLineListAdj = 0x09, kLineStripAdj = 0x0A, kTriListAdj = 0x0B,
                         kTriStripAdj = 0x0C, kTriStripReverse = 0x0D, kPolygon = 0x0E, kRectList = 0x0F, kLineLoop = 0x10,
                         kPointListBf = 0x11, kLineStripCont = 0x12, kLineStripBf = 0x13, kLineStripContBf = 0x14, kTriFanNoStipple = 0x16;
}  // namespace prim
// A code of the list on a generation with fixed-function kernels (Gen4 to Gen6); the adjacency codes 0x09 to 0x0C from G45.
[[nodiscard]] bool ff_topology_valid(Generation g, uint8_t topology);

// The registers one vertex takes: URB rows of 256 bits hold two 16-byte VUE slots, so (slots + 1) / 2.
inline constexpr uint32_t ff_vertex_registers(uint32_t vue_slots) { return (vue_slots + 1u) / 2u; }
// An odd slot count leaves the upper half (DW4 to DW7) of a vertex's last register unused; the clip kernel zeroes it.
inline constexpr bool ff_vertex_has_odd_half(uint32_t vue_slots) { return (vue_slots & 1u) != 0; }

// One URB (or streamed vertex buffer) message of a fixed-function kernel: the descriptor, whether the SEND ends the thread, and the
// header DW2 the kernel writes before it (0 when the message keeps r0's DW2, as the SF writes and FF_SYNC do).
struct FfMessage {
  uint8_t sfid = enums::kSfidUrb;    // URB; the streamed vertex buffer write goes to the render cache data port (SFID 5)
  Descriptor descriptor;
  bool eot = false;
  uint32_t header_dw2 = 0;
  uint16_t first_register = 0;       // data registers of the vertex (or attribute block) the message carries, from register 0 of it
  uint8_t data_registers = 0;        // including a padding register (Gen6 even rule)
  constexpr bool operator==(const FfMessage&) const = default;
};

// --- Clip kernel (Gen4, G45, Gen5) -------------------------------------------------------------------------------------------------------

// The fields of r0 DW2 the clipper delivers. User outcodes are 6 on Gen4 (bits 19:14; bit 20 is then the negative 1/W flag Mesa reads) and 8
// on G45 and Gen5 (bits 21:14); the negative-W outcode (bit 12) exists from G45.
struct ClipThreadFlags {
  uint8_t topology = 0;              // bits 4:0
  bool edge0 = false, edge1 = false; // bits 8, 9
  bool negative_w = false;           // bit 12 (G45 and later)
  bool bad_outcodes = false;         // bit 13: the guard-band and viewport outcodes are undefined
  uint8_t user_outcodes = 0;         // plane 0 in bit 0
  uint8_t guard_band = 0;            // bits 25:22 as bits 3:0 (X min, X max, Y min, Y max from bit 3 down)
  bool negative_rhw = false;         // bit 20, Gen4 only
  uint8_t fixed_outcodes = 0;        // bits 31:26 as bits 5:0
  constexpr bool operator==(const ClipThreadFlags&) const = default;
};
// Empty outside Gen4 to Gen5.
[[nodiscard]] Optional<ClipThreadFlags> parse_clip_r0_dw2(Generation g, uint32_t dw2);

enum class ClipPrimitive : uint8_t { Point, Line, Triangle };
inline constexpr uint32_t clip_input_vertices(ClipPrimitive p) { return p == ClipPrimitive::Point ? 1u : (p == ClipPrimitive::Line ? 2u : 3u); }
// The user clip planes a generation has: 6 on Gen4, 8 on G45 and Gen5 (0 elsewhere).
uint32_t clip_user_plane_limit(Generation g);

struct ClipPlaneMask {
  uint16_t mask = 0;                 // bits 5:0 the fixed planes, from bit 6 the user planes
  bool recompute_fixed = false;      // Gen4 triangles with the negative 1/W flag: the kernel recomputes bits 5:0 from the positions
  constexpr bool operator==(const ClipPlaneMask&) const = default;
};
// The kernel's plane mask: fixed-plane outcodes in bits 5:0 and, with user planes enabled, the user outcodes from bit 6 (the r0 field moved
// down by 8). With the Gen4 negative 1/W flag a line treats all six fixed planes as crossed; a triangle clears them and recomputes them.
ClipPlaneMask clip_plane_mask(const ClipThreadFlags& flags, ClipPrimitive primitive, bool user_planes);

// The fixed planes in the plane-mask order (0 z <= w, 1 z >= -w, 2 y <= w, 3 y >= -w, 4 x <= w, 5 x >= -w): the vector p with p . v >= 0
// inside, as four signed bytes x, y, z, w.
struct ClipPlaneBytes {
  int8_t x = 0, y = 0, z = 0, w = 0;
  constexpr bool operator==(const ClipPlaneBytes&) const = default;
};
inline constexpr uint32_t kClipFixedPlanes = 6;
[[nodiscard]] Optional<ClipPlaneBytes> fixed_clip_plane(uint32_t plane);
// The doubleword the kernel loads for a fixed plane without user planes: x in byte 0 to w in byte 3, -1 written as 0xff.
[[nodiscard]] Optional<uint32_t> fixed_clip_plane_dword(uint32_t plane);
// The byte offset of plane `plane` in the plane table: 4 bytes per plane for the built-in byte table, 16 (a vec4 of floats) with user planes,
// where the six fixed planes precede the user planes in the pushed constants. Empty for a plane past the table.
[[nodiscard]] Optional<uint32_t> clip_plane_offset(Generation g, uint32_t plane, bool user_planes, uint32_t user_plane_count);
// Registers of pushed plane equations with user planes: (6 + user planes + 1) / 2.
inline constexpr uint32_t clip_plane_registers(uint32_t user_planes) { return (kClipFixedPlanes + user_planes + 1u) / 2u; }

struct ClipLayoutRequest {
  ClipPrimitive primitive = ClipPrimitive::Triangle;
  uint8_t vue_slots = 2;             // VUE slots of a vertex (header and position included), 1 to 28
  bool user_planes = false;          // planes pushed as constants
  uint8_t user_plane_count = 0;
  uint8_t created_vertices = 0;      // room for the vertices clipping creates
  uint8_t temporaries = 0;           // kernel temporaries and vertex index lists
};
// r0; [plane equations]; one block of nr_regs registers per input vertex, then the created vertices; [Gen5: the FF_SYNC-sent register];
// the temporaries. The order of the last two is this unit's choice (the document fixes only that they follow the vertices).
struct ClipLayout {
  PayloadBlock header, planes, vertices, ff_sync, temporaries;
  uint8_t vertex_registers = 0;
  uint16_t total = 0;
  constexpr bool operator==(const ClipLayout&) const = default;
};
// Empty outside Gen4 to Gen5, for no or too many VUE slots (a vertex must fit one URB write: at most 14 registers), user planes beyond the
// generation's limit or with planes disabled, or a layout beyond the thread's 128 registers.
[[nodiscard]] Optional<ClipLayout> clip_layout(Generation g, const ClipLayoutRequest& r);
// The first register of vertex `vertex` (input vertices first, then created ones). Empty past the block.
[[nodiscard]] Optional<uint32_t> clip_vertex_register(const ClipLayout& l, uint32_t vertex);

// For a POLYGON object: the edge flags the kernel zeroes (vertex 0 when edge indicator 0 is clear, vertex 2 when indicator 1 is clear).
// Nothing for other topologies.
struct PolygonEdgeFlags {
  bool clear_vertex0 = false, clear_vertex2 = false;
  constexpr bool operator==(const PolygonEdgeFlags&) const = default;
};
PolygonEdgeFlags clip_polygon_edge_flags(const ClipThreadFlags& flags);

enum class ClipOutput : uint8_t { TriFan, LineStrip, PointList };
// Header DW2 of output vertex `vertex` of `count`: (topology << 2) | (start << 1) | end. A fan or strip starts at its first vertex and ends
// at its last; every point both starts and ends. Empty for a vertex past the count.
[[nodiscard]] Optional<uint32_t> clip_output_dw2(Generation g, ClipOutput output, uint32_t vertex, uint32_t count);
// Gen5 sends FF_SYNC (allocate, header r0, response over r0) once before the first URB write or the thread-ending message.
inline bool clip_needs_ff_sync(Generation g) { return g == Generation::Gen5; }
// The write of one output vertex: message length nr_regs + 1, global offset 0, no swizzle. A vertex that is not the thread's last allocates
// the next entry (response 1 into r0) and completes this one; the last completes and ends the thread.
[[nodiscard]] Optional<FfMessage> clip_vertex_write(Generation g, uint8_t vertex_registers, bool last, uint32_t header_dw2);
// A thread that produces nothing: a header-only URB write, unused, complete and EOT.
[[nodiscard]] Optional<FfMessage> clip_empty_end(Generation g);

// --- Strips-and-fans (setup) kernel (Gen4, G45, Gen5) ---------------------------------------------------------------------------------

inline constexpr uint32_t kSfDispatchGrfStart = 3;   // the vertices start at r3
inline constexpr uint32_t kSfUrbReadOffset = 1;      // the row with the VUE header and NDC position is skipped

enum class SfPrimitive : uint8_t { Point, Line, Triangle };
// r0 the header, r1 the setup values, r2 z and 1/w of the three vertices, from r3 the vertices of (slots + 1) / 2 - 1 registers each.
struct SfPayload {
  PayloadBlock header, setup, depth_w, vertices;
  uint8_t vertex_registers = 0;      // also the URB read length
  uint16_t total = 0;
  constexpr bool operator==(const SfPayload&) const = default;
};
// Empty outside Gen4 to Gen5 or for fewer than 2 or more than 30 slots (a URB read of at most 14 registers).
[[nodiscard]] Optional<SfPayload> sf_payload(Generation g, SfPrimitive primitive, uint32_t vue_slots);
[[nodiscard]] Optional<uint32_t> sf_vertex_register(const SfPayload& p, uint32_t vertex);

// r1 as the kernel reads it; float values as their bit patterns.
struct SfSetup {
  uint16_t topology = 0;             // DW0 15:0
  bool sprite_point = false;         // DW0 bit 16
  uint8_t provoking_vertex = 0;      // DW1, 0 to 2
  uint32_t determinant = 0;          // DW2
  uint32_t dx0 = 0, dx2 = 0, dy0 = 0, dy2 = 0;   // DW3 to DW6 (dx0 is the point width for points)
  constexpr bool operator==(const SfSetup&) const = default;
};
// From the eight doublewords of r1. Empty for fewer than 8 doublewords or a provoking vertex above 2.
[[nodiscard]] Optional<SfSetup> parse_sf_setup(ArrayView<const uint32_t> r1);
// Where z and 1/w of vertex `vertex` are in r2 (DW 2v and 2v + 1) and where the kernel copies them: DW2 and DW3 of the vertex's first
// register, the z and w of the position slot.
struct SfDepthCopy {
  PayloadDword z_from, w_from, z_to, w_to;
  constexpr bool operator==(const SfDepthCopy&) const = default;
};
[[nodiscard]] Optional<SfDepthCopy> sf_depth_copy(const SfPayload& p, uint32_t vertex);
// The flag mask that selects the perspective-corrected half of an attribute register: 0x0f the lower vec4 (even slot), 0xf0 the upper.
inline constexpr uint32_t sf_half_mask(bool upper) { return upper ? 0xF0u : 0x0Fu; }

// Point sprite coefficients of the texture coordinate as float bit patterns, except Cx.x and Cy.y, which are 1 / point width and +-1 / point
// width (computed by the kernel): Cx = (1/w, 0, 0, 0), Cy = (0, +-1/w, 0, 0), C0 = (0, 0 or 1, 0, 1). With a lower-left sprite origin t
// runs against y: Cy.y is negative and C0.y is 1.
struct SpriteCoefficients {
  bool cy_negative = false;
  uint32_t c0[4] = {0, 0, 0, 0};
  constexpr bool operator==(const SpriteCoefficients&) const = default;
};
SpriteCoefficients sf_sprite_coefficients(bool lower_left_origin);

// The URB write of attribute register `index` (m1 Cx, m2 Cy, m3 C0): message length 4, transpose swizzle, global offset 4 x index, no
// response; the last write completes and ends the thread. Empty outside Gen4 to Gen5 or for an offset beyond the 6-bit field.
[[nodiscard]] Optional<FfMessage> sf_attribute_write(Generation g, uint32_t index, bool last);

// --- Geometry kernel (Gen4/5 primitive decomposition, Gen6 stream output) -------------------------------------------------------------

struct FfGsLayoutRequest {
  uint8_t vue_slots = 2;
  uint8_t input_vertices = 3;        // 1 to 6 (adjacency primitives deliver up to 6)
  bool stream_output = false;        // Gen6: the SVBI register (dispatch "SVBI payload enable") and the destination index register
};
// r0; [Gen6 SVBI]; nr_regs per input vertex; the header; a temporary; [Gen6 destination indices].
struct FfGsLayout {
  PayloadBlock header, svbi, vertices, urb_header, temporary, destination_indices;
  uint8_t vertex_registers = 0;
  uint16_t total = 0;
  constexpr bool operator==(const FfGsLayout&) const = default;
};
[[nodiscard]] Optional<FfGsLayout> ff_gs_layout(Generation g, const FfGsLayoutRequest& r);
[[nodiscard]] Optional<uint32_t> ff_gs_vertex_register(const FfGsLayout& l, uint32_t vertex);

// The output topology: Gen4/5 write QUADLIST and QUADSTRIP as POLYGON and LINELOOP as LINESTRIP; Gen6 passes r0's topology through. Empty
// for an invalid code.
[[nodiscard]] Optional<uint8_t> ff_gs_output_topology(Generation g, uint8_t input_topology);
// FF_SYNC header DW1 of these kernels (Gen5 and Gen6): one primitive. Gen4 needs no FF_SYNC (the first handle is in r0 DW0).
inline bool ff_gs_needs_ff_sync(Generation g) { return g == Generation::Gen5 || g == Generation::Gen6; }
inline constexpr uint32_t kFfGsPrimitives = 1;
// URB writes of one vertex: parts of at most 14 data registers at global offset = the register index within the vertex (on Gen6 each part
// an even count, the last padded). Only the vertex's last part completes; when the vertex is not the thread's last that part also
// allocates (response 1); the thread's final write ends the thread.
uint32_t ff_gs_vertex_write_count(uint32_t vertex_registers);
[[nodiscard]] Optional<FfMessage> ff_gs_vertex_write(Generation g, uint32_t vertex_registers, bool last_vertex, uint32_t part,
                                                     uint32_t header_dw2);
// Gen6, triangles of a decomposed polygon (QUADLIST, QUADSTRIP, POLYGON input): vertices 0 and 1 are written only when r0 DW2 bit 8 is set,
// vertex 2 carries "primitive end" only when bit 9 is set. Other topologies write every vertex and end on the last.
struct FfGsPolygonGate {
  bool write_first_two = true, end_on_third = true;
  constexpr bool operator==(const FfGsPolygonGate&) const = default;
};
[[nodiscard]] Optional<FfGsPolygonGate> ff_gs_polygon_gate(Generation g, uint32_t r0_dw2);

// --- Gen6 stream output -------------------------------------------------------------------------------------------------------------

struct SvbiPayload {
  uint32_t svbi[4] = {0, 0, 0, 0};   // DW0 to DW3
  uint32_t max_index = 0;            // DW4
  constexpr bool operator==(const SvbiPayload&) const = default;
};
[[nodiscard]] Optional<SvbiPayload> parse_svbi_payload(ArrayView<const uint32_t> dwords);
// SVBI0 + vertex count <= max index, without wrapping. The whole stream-out block is skipped when false.
bool sol_has_room(const SvbiPayload& svbi, uint32_t vertex_count);
enum class ProvokingVertex : uint8_t { First, Last };
struct SolIndices {
  uint32_t index[3] = {0, 0, 0};
  uint8_t count = 0;
  constexpr bool operator==(const SolIndices&) const = default;
};
// The destination index of each vertex: SVBI0 + (0, 1, 2); an incoming TRISTRIP_REVERSE triangle SVBI0 + (0, 2, 1) with the first vertex
// provoking and SVBI0 + (1, 0, 2) with the last, restoring the original winding. Empty for 0 or more than 3 vertices or a wrapping index.
[[nodiscard]] Optional<SolIndices> sol_destination_indices(uint32_t svbi0, uint32_t vertex_count, uint8_t topology, ProvokingVertex provoking);
// The SVBI post-increment the stage state programs: the vertex count (1 to 3).
inline constexpr uint32_t sol_svbi_increment(uint32_t vertex_count) { return vertex_count; }

struct SolBinding {
  uint8_t slot = 0;                  // the VUE slot of the varying
  uint8_t components[4] = {0, 1, 2, 3};   // header DW i takes component components[i] (0 to 3) of the slot
  uint8_t component_count = 4;       // 1 to 4
  bool point_size = false;           // point size lives in the w of its slot and is replicated
};
// The doubleword of the vertex data (register and doubleword from the vertex's first register) that header DW `component` receives. Empty
// for a component past the binding or a component number above 3.
[[nodiscard]] Optional<PayloadDword> sol_header_source(const SolBinding& b, uint32_t component);
// The streamed vertex buffer write of binding `binding` (binding table entry 0 + binding): header only; the very last write of the block sets
// the commit bit and returns one register, which the kernel then reads to wait. Empty outside Gen6 or for a binding past the table.
[[nodiscard]] Optional<FfMessage> sol_write(Generation g, uint32_t binding, bool last);

// --- Gen6 programmable geometry shader thread end ---------------------------------------------------------------------------------------

// FF_SYNC response: DW0 the first handle; with stream output DW1 to DW4 the SVBI values to use.
struct GsFfSyncSvbi {
  uint32_t svbi[4] = {0, 0, 0, 0};
  constexpr bool operator==(const GsFfSyncSvbi&) const = default;
};
[[nodiscard]] Optional<GsFfSyncSvbi> parse_gs_ff_sync_svbi(ArrayView<const uint32_t> response);
// The final header-only URB write: complete, unused, EOT, message length 1, DW2 bits 31:16 the primitives written to the stream-output
// buffers. Empty outside Gen6.
[[nodiscard]] Optional<FfMessage> gs_final_write(Generation g, uint16_t so_primitives);

}  // namespace hardware::intel_eu
