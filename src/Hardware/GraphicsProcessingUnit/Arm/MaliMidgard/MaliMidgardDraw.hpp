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

// The shader jobs of Midgard (docs/Hardware/Arm/MaliMidgard.md 10.3, 11.1, 11.2, 11.4; Descriptors companion "Invocation", "Draw",
// "Primitive", "Primitive Size", "Compute Job", "Tiler Job"): the invocation packing of compute and vertex work, the job task split, the
// 120-byte Draw descriptor (v4 and v5), the Primitive section of tiler jobs, and the payloads of compute, vertex and tiler jobs.
//
// Payload encoders write the job's words from byte 32 on and leave the 32-byte header alone, so a chain builder (MaliMidgardChain.hpp) can
// write the headers once the links are known; encode_*_job() write a whole job with its header. Every encoder checks its input and writes
// nothing on a refusal.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobs.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_midgard::draw {

// Job sizes in 32-bit words (10.3).
inline constexpr uint32_t kComputeJobWordsV4 = 48;   // 192 bytes: 8 bytes of zero padding at 184
inline constexpr uint32_t kComputeJobWordsV5 = 46;   // 184 bytes
inline constexpr uint32_t kTilerJobWords = 48;       // 192 bytes
inline constexpr uint32_t kDrawWords = 30;           // 120 bytes
inline constexpr uint32_t kVertexJobTaskSplit = 5;
inline constexpr uint32_t kTilerJobTaskSplit = 6;
inline constexpr uint32_t kThreadGroupSplitMinEfficient = 2;
constexpr uint32_t compute_job_words(uint8_t architecture) { return architecture == 4 ? kComputeJobWordsV4 : kComputeJobWordsV5; }

// --- The `padded` encoding (Descriptors companion): a value (2 * odd + 1) << shift, stored as shift in bits [4:0] and odd in [7:5].
[[nodiscard]] Optional<uint8_t> encode_padded(uint32_t value);
constexpr uint32_t decode_padded(uint8_t stored) {
  return (stored & 0x1F) >= 32 ? 0 : (2u * (stored >> 5) + 1) << (stored & 0x1F);
}
// The padded vertex count of an instanced draw (11.3): >= vertex_count and representable in the padded encoding. 0 for 0, and 0 when the
// count has no padded form within 32 bits.
uint32_t padded_vertex_count(uint32_t vertex_count);

// --- Invocation section (11.2).
struct Invocation {
  uint32_t invocations = 0;   // the packed counts
  uint8_t size_y_shift = 0, size_z_shift = 0;
  uint8_t workgroups_x_shift = 0, workgroups_y_shift = 0, workgroups_z_shift = 0;
  uint8_t thread_group_split = 0;
};
// Compute dispatch: workgroup size and count, each >= 1, packed in the order size X, Y, Z, count X, Y, Z; thread group split = the count X
// shift. Empty when a value is 0 or the six values need more than 32 bits.
[[nodiscard]] Optional<Invocation> compute_invocation(uint32_t size_x, uint32_t size_y, uint32_t size_z, uint32_t count_x, uint32_t count_y,
                                                      uint32_t count_z);
// Vertex and tiler jobs: instance_count <= 1 gives Invocations = vertex_count - 1 with only the count Z shift (32) set; an instanced draw
// runs size (1, 1, 1) and counts (1, padded_vertex_count, instance_count). Thread group split 2 ("minimum efficient") in both. Empty for
// vertex_count 0 or counts that do not fit.
[[nodiscard]] Optional<Invocation> vertex_invocation(uint32_t vertex_count, uint32_t instance_count);
// The Job Task Split of a compute job: ceil_log2(x + 1) + ceil_log2(y + 1) + ceil_log2(z + 1); empty when it does not fit the 4-bit field.
[[nodiscard]] Optional<uint32_t> compute_job_task_split(uint32_t size_x, uint32_t size_y, uint32_t size_z);
[[nodiscard]] bool encode_invocation(Words words, const Invocation& invocation);   // 2 words
[[nodiscard]] bool decode_invocation(ConstWords words, Invocation* out);

// --- Draw descriptor (11.1). Addresses of 0 mean "none".
struct DrawDescriptor {
  uint32_t occlusion_mode = 0;          // desc::enums::OcclusionMode; with a mode other than Disabled `occlusion` must be set
  bool front_face_ccw = false, cull_front_face = false, cull_back_face = false;
  uint8_t flat_shading_vertex = 0;      // lines: 0 first vertex, 1 last (Midgard)
  bool primitive_barrier = false, clean_fragment_write = false;
  bool exclude_filtered_perf_counters = false;   // v5 only
  uint32_t instance_size = 1;           // the padded vertex count (11.3), 1 when not instanced; must have a padded encoding
  uint32_t instance_primitive_size = 1; // padded encoding as well
  int32_t offset_start = 0;             // first vertex (base vertex for non-indexed draws)
  int32_t primitive_index_base = 0;
  uint64_t position = 0, uniform_buffers = 0, textures = 0, samplers = 0, push_uniforms = 0, state = 0;
  uint64_t attribute_buffers = 0, attributes = 0, varying_buffers = 0, varyings = 0, viewport = 0, occlusion = 0;
  uint64_t thread_storage = 0;          // the batch's FBD: v4 SFBD (64-byte aligned), v5 tagged MFBD pointer (tag in bits [5:0])
};
// Checks the alignments the Descriptors companion gives (RSD 64, attribute and varying buffers 32, records 8, uniform buffers 8, samplers 32,
// viewport 32, texture pointer array 8), the 48-bit address range, the padded encodings, and the occlusion pointer.
[[nodiscard]] bool valid_draw(uint8_t architecture, const DrawDescriptor& draw);
[[nodiscard]] bool encode_draw(Words words, uint8_t architecture, const DrawDescriptor& draw);   // 30 words

// --- Primitive section of tiler jobs (11.4).
struct PrimitiveState {
  uint32_t draw_mode = 0;               // desc::enums::DrawMode
  uint32_t index_type = 0;              // desc::enums::IndexType: 0 none, 1 8-bit, 2 16-bit, 3 32-bit
  uint32_t index_count = 0;             // >= 1 (vertices for non-indexed draws)
  uint64_t indices = 0;                 // index buffer address (aligned to the index size), 0 without indices
  int32_t base_vertex_offset = 0;       // index bias minus the first vertex
  uint32_t primitive_restart = 0;       // desc::enums::PrimitiveRestart; needs indices
  uint32_t primitive_restart_index = 0; // explicit mode only
  bool first_provoking_vertex = true;   // forced to true for line modes (the Draw flat-shading bit then chooses)
  bool low_depth_cull = true, high_depth_cull = true;
  uint32_t point_size_array_format = 0; // desc::enums::PointSizeArrayFormat: None or FP16 (per-vertex point size, 11.4)
};
[[nodiscard]] bool valid_primitive(const PrimitiveState& primitive);
[[nodiscard]] bool encode_primitive(Words words, const PrimitiveState& primitive);   // 6 words; job task split 6
constexpr bool is_line_mode(uint32_t mode) {
  return mode == desc::enums::DrawMode::kLines || mode == desc::enums::DrawMode::kLinesWithAdjacency ||
         mode == desc::enums::DrawMode::kLineStrip || mode == desc::enums::DrawMode::kLineStripWithAdjacency ||
         mode == desc::enums::DrawMode::kLineLoop;
}

// Primitive Size section: the fixed point size (IEEE binary32 bits) or, with a per-vertex point-size array, its address (11.4).
struct PrimitiveSize {
  uint32_t fixed_size_bits = 0x3F800000;   // 1.0
  uint64_t size_array = 0;                  // when the Primitive's point size array format is FP16
};

// --- Payloads (words from byte 32 of the job on; the header words 0..7 are not touched). `job` covers the whole job.
// Compute and vertex jobs share the layout: Invocation at 32, Parameters at 40 (Job Task Split in word 0 [29:26]), Draw at 64.
[[nodiscard]] bool encode_shader_job_payload(Words job, uint8_t architecture, const Invocation& invocation, uint32_t job_task_split,
                                             const DrawDescriptor& draw);
// Tiler: Invocation at 32, Primitive at 40, Draw at 64 (with Position), Primitive Size at 184.
[[nodiscard]] bool encode_tiler_job_payload(Words job, uint8_t architecture, const Invocation& invocation, const PrimitiveState& primitive,
                                            const DrawDescriptor& draw, const PrimitiveSize& size);

// Whole jobs: header (type set by the encoder) and payload.
[[nodiscard]] bool encode_compute_job(Words job, uint8_t architecture, jobs::JobHeader header, const Invocation& invocation,
                                      uint32_t job_task_split, const DrawDescriptor& draw);   // type 4, barrier set (10.3 rule 6)
[[nodiscard]] bool encode_vertex_job(Words job, uint8_t architecture, jobs::JobHeader header, const Invocation& invocation,
                                     const DrawDescriptor& draw);                               // type 5, job task split 5
[[nodiscard]] bool encode_tiler_job(Words job, uint8_t architecture, jobs::JobHeader header, const Invocation& invocation,
                                    const PrimitiveState& primitive, const DrawDescriptor& draw, const PrimitiveSize& size);   // type 7

}  // namespace hardware::mali_midgard::draw
