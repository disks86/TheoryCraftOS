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

// What a compiled NVIDIA program tells the driver besides its code (docs/Hardware/Nvidia/ShaderIsa.md 17, NAK's shader info): the register
// and barrier counts, the memory sizes, and the per-stage facts the family unit programs into class methods or the QMD. The unit's back ends
// return it as `gpu::ShaderMetadata::target` words, named here; the family units read those words through unpack_shader_info() or the
// names below and never decode instructions.
//
// The code a back end returns starts with the program header (SPH) when the stage has one (header_bytes says how long: 0, 0x50 or 0x80),
// followed by the instructions, as the class methods expect them uploaded (7).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

enum class TessDomain : uint8_t { Isoline = 0, Triangle = 1, Quad = 2 };
enum class TessSpacing : uint8_t { Integer = 0, FractionalOdd = 1, FractionalEven = 2 };
enum class MeshTopology : uint8_t { Points = 0, Lines = 1, Triangles = 4 };

inline constexpr uint32_t kXfbBuffers = 4;
inline constexpr uint32_t kXfbMaxAttributes = 128;

struct XfbBuffer {
  uint16_t stride = 0;          // bytes
  uint8_t stream = 0;           // 0-3
  uint8_t attribute_count = 0;  // 0-128 words written per vertex
};

struct ShaderInfo {
  uint32_t gpr_count = 0;          // the hardware count: used + reserved, at least 4 (hardware_register_count)
  uint32_t barrier_count = 0;      // BAR barriers used
  uint32_t local_memory_bytes = 0; // per thread, rounded to 16
  uint32_t crs_bytes = 0;          // per warp (Fermi to Pascal)
  uint32_t header_bytes = 0;       // SPH at the start of the code
  uint32_t geometry_header_offset = 0;   // mesh: byte offset of the extra geometry SPH in the code (0: none)
  uint32_t constant_data_offset = 0;     // byte offset of the appended constant data in the code (0: none)
  uint32_t constant_data_bytes = 0;
  // Compute, task and mesh.
  uint16_t workgroup_size[3] = {0, 0, 0};
  uint32_t shared_memory_bytes = 0;      // rounded as section 9 says
  // Pixel.
  bool writes_depth = false, reads_sample_mask = false, post_depth_coverage = false, sample_shading = false, early_fragment_tests = false;
  bool depth_bounded = false;            // the depth written stays within the fixed-function min/max
  bool uses_kill = false;
  // Tessellation evaluation.
  TessDomain tess_domain = TessDomain::Isoline;
  TessSpacing tess_spacing = TessSpacing::Integer;
  bool tess_ccw = false, tess_point_mode = false;
  // Mesh and task.
  uint16_t mesh_max_primitives = 0, mesh_max_vertices = 0;
  MeshTopology mesh_topology = MeshTopology::Points;
  bool mesh_needs_geometry_header = false, mesh_after_task = false;
  uint32_t task_payload_bytes = 0;
  // Vertex-pipeline outputs.
  bool writes_layer = false, writes_point_size = false, writes_vprs_table_index = false;
  uint8_t clip_enable = 0, cull_enable = 0;
  XfbBuffer xfb[kXfbBuffers];
};

// The target-word numbers (ShaderMetadata::target[...]).
namespace target {
inline constexpr uint32_t kGprCount = 0;
inline constexpr uint32_t kBarrierCount = 1;
inline constexpr uint32_t kLocalMemory = 2;
inline constexpr uint32_t kCrs = 3;
inline constexpr uint32_t kHeaderBytes = 4;
inline constexpr uint32_t kWorkgroupXY = 5;        // x in 15:0, y in 31:16
inline constexpr uint32_t kWorkgroupZ = 6;
inline constexpr uint32_t kSharedMemory = 7;
inline constexpr uint32_t kPixelFlags = 8;         // bits below
inline constexpr uint32_t kTessellation = 9;       // domain 1:0, spacing 3:2, ccw 4, point mode 5
inline constexpr uint32_t kMeshLimits = 10;        // max primitives 15:0, max vertices 31:16
inline constexpr uint32_t kMeshFlags = 11;         // topology 7:0, geometry header 8, after task 9
inline constexpr uint32_t kTaskPayload = 12;
inline constexpr uint32_t kVtgOutputs = 13;        // layer 0, point size 1, VPRS index 2, clip enables 15:8, cull enables 23:16
inline constexpr uint32_t kXfbFirst = 14;          // 14-17: stride 15:0, stream 17:16, attribute count 31:24
inline constexpr uint32_t kGeometryHeaderOffset = 18;
inline constexpr uint32_t kConstantDataOffset = 19;
inline constexpr uint32_t kConstantDataBytes = 20;
inline constexpr uint32_t kWords = 21;
static_assert(kWords <= 32, "gpu::ShaderMetadata::kTargetWords is 32");

inline constexpr uint32_t kPixelWritesDepth = 1u << 0, kPixelReadsSampleMask = 1u << 1, kPixelPostDepthCoverage = 1u << 2;
inline constexpr uint32_t kPixelSampleShading = 1u << 3, kPixelEarlyFragmentTests = 1u << 4, kPixelDepthBounded = 1u << 5;
inline constexpr uint32_t kPixelUsesKill = 1u << 6;
}  // namespace target

// Writes `info` into `words` (at least target::kWords). False (nothing written) when a value does not fit its field: a workgroup
// dimension is 16 bits, a stream 2 bits, an attribute count at most 128, a domain, spacing or topology outside its enumeration.
[[nodiscard]] bool pack_shader_info(const ShaderInfo& info, ArrayView<uint32_t> words);
// The inverse. False when `words` is too short or holds a value no ShaderInfo packs to (reserved bits set, a bad enumeration value).
[[nodiscard]] bool unpack_shader_info(ArrayView<const uint32_t> words, ShaderInfo* out);

}  // namespace hardware::nv_isa
