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

// The jobs of a draw or a dispatch (docs/Hardware/Arm/MaliBifrost.md section 10 "Jobs and job chains" and section 11 "Tiler jobs and IDVS"): the
// Primitive and Primitive Size descriptors, the compute / vertex job (type 4 / 5, 192 bytes), the tiler job (type 7, 256 bytes), the indexed-vertex
// (IDVS) job (type 10, 384 bytes), and the scoreboard that gives each job of a chain its index, dependencies and barrier the way Mesa builds chains.
//
//   JobScoreboard board;
//   JobHeader vertex, tiler;
//   if (!board.add(job_type::kVertex, 0, &vertex) || !board.add(job_type::kTiler, vertex.index, &tiler)) ...
//   if (!write_compute_job(vertex_job, vertex, invocation, kVertexJobTaskSplit, vertex_draw)) ...
//   PrimitiveFields primitive;  primitive.mode = DrawMode::Triangles;  primitive.count = 3;
//   if (!write_tiler_job(tiler_job, tiler, invocation, primitive, PrimitiveSize{}, tiler_context_va, fragment_draw)) ...
//
// The Draw descriptors are built by the caller (128 bytes each, the renderer state of the draw) and copied in. The fragment job of a render pass is in
// its own chain on slot 0 (MaliBifrostFramebuffer.hpp).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDispatch.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostJobs.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kComputeJobBytes = desc::common::compute_job::kSize;           // 192
inline constexpr uint32_t kTilerJobBytes = desc::common::tiler_job::kSize;               // 256
inline constexpr uint32_t kIndexedVertexJobBytes = desc::common::indexed_vertex_job::kSize;   // 384
inline constexpr uint32_t kDrawBytes = desc::common::draw::kSize;                        // 128

// The primitive kinds of the Draw Mode enumeration (QuadStrip exists on v6 only).
enum class DrawMode : uint8_t { Points, Lines, LineStrip, LineLoop, Triangles, TriangleStrip, TriangleFan, Polygon, Quads, QuadStrip };
// The enumeration value of a mode on an architecture (6 or 7). False for QuadStrip on v7 or an architecture outside Bifrost.
[[nodiscard]] bool draw_mode_value(uint32_t arch, DrawMode mode, uint32_t* out);
constexpr bool is_line_mode(DrawMode mode) {
  return mode == DrawMode::Lines || mode == DrawMode::LineStrip || mode == DrawMode::LineLoop;
}

// Provoking vertex (section 11): for lines Mesa sets the Primitive's First provoking vertex and selects the vertex through the Draw's Flat Shading
// Vertex; other primitives take the convention in the Primitive. `first`: the first vertex of a primitive provokes (OpenGL's last-vertex convention
// is `first == false`).
struct ProvokingVertex {
  bool primitive_first = true;     // Primitive "First provoking vertex"
  uint32_t draw_flat_shading_vertex = 0;   // Draw "Flat Shading Vertex"
};
ProvokingVertex provoking_vertex(DrawMode mode, bool first);

enum class RestartMode : uint8_t { None, Implicit, Explicit };   // Implicit: the all-ones index of the index type; Explicit: restart_index
enum class PointSizeSource : uint8_t { Fixed, ArrayFp16, ArrayFp32 };

struct PrimitiveFields {
  DrawMode mode = DrawMode::Triangles;
  uint32_t index_bytes = 0;        // 0: not indexed; 1, 2 or 4
  uint32_t count = 0;              // indices (indexed) or vertices; at least 1
  uint64_t indices = 0;            // the index buffer's GPU address (indexed draws; aligned to the index size)
  int32_t base_vertex = 0;         // added to every index
  RestartMode restart = RestartMode::None;
  uint32_t restart_index = 0;      // Explicit only; must fit the index size
  bool first_provoking_vertex = true;
  bool secondary_shader = false;   // IDVS: run the varying shader for the vertices of visible primitives
  PointSizeSource point_size = PointSizeSource::Fixed;
  bool low_depth_cull = true, high_depth_cull = true;   // depth clipping against 0 and 1 (the document's defaults)
  uint32_t job_task_split = kTilerJobTaskSplit;
};

// Fixed point size (IEEE-754 binary32 bits) or the per-vertex size array's GPU address.
struct PrimitiveSize {
  uint32_t fixed_size_bits = 0x3F800000u;   // 1.0
  uint64_t size_array = 0;
};

// The 24-byte Primitive descriptor. False (nothing written) for a short view, a mode the architecture lacks, a zero count, an index size other
// than 0/1/2/4, indices that are missing or misaligned for an indexed draw (or given for a draw that is not), restart without indices, an explicit
// restart index wider than the index size, or a task split above the field.
[[nodiscard]] bool write_primitive(ByteView descriptor, uint32_t arch, const PrimitiveFields& fields);
// The 8-byte Primitive Size: the fixed size, or the size array's address when `point_size` reads an array. False for a short view or a missing array.
[[nodiscard]] bool write_primitive_size(ByteView descriptor, PointSizeSource source, const PrimitiveSize& size);

// Compute (type 4) or vertex (type 5) job: header, Invocation @32, Compute Job Parameters @40 (Job Task Split), Draw @64. `header.type` must be one of
// the two. False (job bytes cleared but not usable) for a short job view, a draw view other than 128 bytes, a bad header or task split.
[[nodiscard]] bool write_compute_job(ByteView job, const JobHeader& header, const InvocationFields& invocation, uint32_t job_task_split,
                                     ConstByteView draw);
// Tiler job (type 7): header, Invocation @32 (the vertex job's), Primitive @40, Primitive Size @64, Tiler pointer @72 (the Tiler Context, 64-byte
// aligned), padding, Draw @128 (the fragment stage's).
[[nodiscard]] bool write_tiler_job(ByteView job, JobHeader header, uint32_t arch, const InvocationFields& invocation, const PrimitiveFields& primitive,
                                   const PrimitiveSize& size, uint64_t tiler_context, ConstByteView draw);
// Indexed-vertex job (type 10): as the tiler job, with the fragment Draw @128 and the vertex (position shader) Draw @256.
[[nodiscard]] bool write_indexed_vertex_job(ByteView job, JobHeader header, uint32_t arch, const InvocationFields& invocation,
                                            const PrimitiveFields& primitive, const PrimitiveSize& size, uint64_t tiler_context,
                                            ConstByteView fragment_draw, ConstByteView vertex_draw);

// The fields of a written Primitive, for tests and crash-dump readers.
[[nodiscard]] bool read_primitive(ConstByteView descriptor, uint32_t arch, PrimitiveFields* out);

// The scoreboarding rules of section 10 for one chain (slot 1): every job gets the next index; a job that uses the tiler (tiler, indexed-vertex)
// depends (Dependency 2) on the previous one so primitives reach the tiler in submission order; a tiler job that consumes a vertex job's output
// depends on it (Dependency 1); compute dispatches set Barrier. Fragment jobs are not scheduled here: each is the only job of its chain (index 1).
class JobScoreboard {
 public:
  // The header of the next job of `type`. `vertex_job`: the index of the vertex job a tiler job reads (0: none; only for tiler jobs, and it must be
  // an earlier vertex job of this chain). False (nothing changed) for a fragment or unknown type, a bad vertex_job, or a full chain (kMaxJobs: the
  // caller starts another chain).
  [[nodiscard]] bool add(uint32_t type, uint16_t vertex_job, JobHeader* out);
  uint16_t count() const { return count_; }
  uint16_t last_tiler_job() const { return last_tiler_; }
  void reset() { *this = JobScoreboard(); }
  // The unit's limit (the 16-bit Index field allows 65535): 4096 jobs keep the vertex-job bitmap at 512 bytes.
  static constexpr uint32_t kMaxJobs = 4096;

 private:
  uint16_t count_ = 0;
  uint16_t last_tiler_ = 0;
  // The vertex jobs of the chain, one bit per index (a tiler job may only read one of them).
  uint64_t vertex_bits_[kMaxJobs / 64] = {};
};

// The header of a render pass's fragment job (section 10: Index 1, alone in its chain).
JobHeader fragment_job_header();

}  // namespace hardware::mali_bifrost
