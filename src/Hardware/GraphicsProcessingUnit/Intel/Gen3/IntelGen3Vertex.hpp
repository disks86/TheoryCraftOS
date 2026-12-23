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

// The software vertex pipeline of Gen3 (docs/Hardware/Intel/Gen3.md 11.7, 11.11, 18.14). The hardware takes vertices in window
// coordinates and clips only to the drawing rectangle and scissor, with no documented guard band: transformation, clipping to the view
// volume and the viewport transform happen here, and every vertex sent stays inside the viewport intersected with 0 to 2048 (section
// 19 "guard band"). Clipped vertices are packed in the fixed component order of 11.7 (position with W = 1/w for perspective, point
// width, diffuse as an ARGB8888 word, specular with the fog factor in its A byte, the fog parameter, texture coordinate sets as float or
// half-float), ready for an inline primitive or for a vertex buffer drawn through S0/S1 (draw_indirect_chunks).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3State3d.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3 {

inline constexpr uint32_t kMaxVaryings = 12;

// A vertex after the vertex stage: clip-space position and up to kMaxVaryings four-component attributes.
struct ClipVertex {
  float position[4] = {0, 0, 0, 1};
  float attributes[kMaxVaryings][4] = {};
};

struct Viewport {
  float x = 0, y = 0, width = 0, height = 0;   // window coordinates, row 0 at the top of the target
  float near_depth = 0, far_depth = 1;
};

struct VertexSetup {
  VertexFormat format;                  // what the hardware is told in S2/S4
  Viewport viewport;
  uint32_t target_width = 0, target_height = 0;   // pixels of the drawing rectangle (at most 2048)
  bool y_up = true;                     // normalized y points up (OpenGL); false: down (Vulkan-style)
  bool depth_zero_to_one = false;       // clip z from 0 to w (Direct3D/Vulkan) instead of -w to w
  // Attribute sources (an index into ClipVertex::attributes, or -1).
  int8_t diffuse = -1, specular = -1, point_size = -1, texcoord[kTexCoordSets] = {-1, -1, -1, -1, -1, -1, -1, -1};
  int8_t fog = -1;                      // its X component: the fog parameter, and the A byte of the specular word
  // Flat attributes (bit i: attribute i): every vertex of a primitive takes the provoking vertex's value (its first, or its last with
  // `provoking_last`) before clipping, so that the hardware's interpolation leaves it constant. Gen3 shades flat only the colours and
  // the fog (S4 bits 18 to 15); flat coordinate sets are made here.
  uint16_t flat = 0;
  bool provoking_last = false;
  // Coordinate sets the pipeline fills itself (no source needed; -1: none): the window position (x, y, z, 1/w), to be interpolated
  // without perspective (S3), and the facing in X (+1 front, -1 back; lines and points are front facing), as the fragment program's
  // POSITION and FACE inputs read them (11.10).
  int8_t window_position_set = -1, face_set = -1;
  bool front_ccw = true;                // front faces wind counter-clockwise as seen on the target with row 0 at the top
};

uint16_t float_to_half(float value);
// RGBA floats (clamped to 0 to 1) to the ARGB8888 word of 11.7 (bytes B, G, R, A in memory).
uint32_t pack_argb(const float (&rgba)[4]);

class SoftwareVertexPipeline {
 public:
  // False (with nothing changed) when the setup cannot be served: a vertex wider than 63 dwords, a texture set enabled in the format
  // without a source, a source out of range, a viewport that is empty, a target larger than 2048.
  [[nodiscard]] bool configure(const VertexSetup& setup);
  uint32_t vertex_dwords() const { return vertex_dwords_; }

  // Triangles of `vertices` (by `indices` three at a time, or in order when `indices` is empty), clipped and packed as a triangle list
  // into `out`. `*vertex_count` is the number of output vertices (a multiple of 3; 0 when everything was clipped away). NoSpace when
  // `out` is too small (see max_output_dwords), BadArgument for an index out of range or a count that is not whole triangles.
  [[nodiscard]] Status triangles(ArrayView<const ClipVertex> vertices, ArrayView<const uint16_t> indices, ArrayView<uint32_t> out,
                                 uint32_t* vertex_count);
  // Lines (pairs), clipped, as a line list.
  [[nodiscard]] Status lines(ArrayView<const ClipVertex> vertices, ArrayView<const uint16_t> indices, ArrayView<uint32_t> out,
                             uint32_t* vertex_count);
  // Points: those inside the view volume, as a point list.
  [[nodiscard]] Status points(ArrayView<const ClipVertex> vertices, ArrayView<uint32_t> out, uint32_t* vertex_count);

  // Room that `primitives` input triangles can need after clipping (each can become a polygon of up to 3 + 7 vertices).
  uint64_t max_output_dwords(uint64_t triangles) const { return triangles * 3 * 8 * vertex_dwords_; }

  // 4x4 column-major matrix applied to `position` (the transform stage, for callers whose positions are in object space).
  static void transform(const float (&matrix)[16], ClipVertex* vertex);

 private:
  static constexpr uint32_t kPlanes = 7;   // w > 0, the four viewport edges, near and far
  static constexpr uint32_t kMaxPolygon = 3 + kPlanes;
  float distance(uint32_t plane, const ClipVertex& v) const;
  static void lerp(const ClipVertex& a, const ClipVertex& b, float t, ClipVertex* out);
  bool pack(const ClipVertex& v, ArrayView<uint32_t> out, uint64_t* at, float face = 1.0f) const;
  void window_xy(const ClipVertex& v, float* x, float* y) const;
  float facing(const ClipVertex& a, const ClipVertex& b, const ClipVertex& c) const;
  void make_flat(ClipVertex* vertices, uint32_t count) const;

  VertexSetup setup_;
  uint32_t vertex_dwords_ = 0;
  bool configured_ = false;
  bool empty_ = false;             // the viewport misses the target: nothing is drawn
  float plane_[kPlanes][5] = {};   // dist = p0 x + p1 y + p2 z + p3 w + p4
  float x_scale_ = 0, x_offset_ = 0, y_scale_ = 0, y_offset_ = 0, z_scale_ = 0, z_offset_ = 0;
  ClipVertex poly_[2][kMaxPolygon] = {};   // clip scratch (members: 3.5 KiB is too much for a kernel stack)
};

// 11.11: a sequential draw of `count` vertices from vertex `first` of a buffer at GGTT `base` with `vertex_dwords` dwords per vertex, cut
// into chunks the hardware can take: each chunk re-bases S0 (below 256 MiB) so that its start index stays below 0x1ffff, and holds at
// most 0x1ffff vertices, a whole number of primitives. Only lists can be cut (strips and fans would lose their shared vertices): those
// longer than one chunk are BadArgument.
struct IndirectChunk {
  uint32_t s0 = 0;      // the S0 word
  uint32_t first = 0;   // start index relative to it
  uint32_t count = 0;
};
[[nodiscard]] Status draw_indirect_chunks(PrimitiveType type, uint64_t base, uint32_t vertex_dwords, uint64_t first, uint64_t count,
                                          ArrayView<IndirectChunk> out, uint32_t* chunks);
// Emits the chunks: for each, load state immediate 1 with S0 alone, then the sequential primitive.
[[nodiscard]] Status emit_indirect_chunks(intel_mem::IntelMemCommandWriter& w, PrimitiveType type, ArrayView<const IndirectChunk> chunks);

}  // namespace hardware::intel_gen3
