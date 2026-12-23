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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"

namespace hardware::nv_isa {
namespace {

bool valid_domain(uint32_t v) { return v <= 2; }
bool valid_spacing(uint32_t v) { return v <= 2; }
bool valid_topology(uint32_t v) { return v == 0 || v == 1 || v == 4; }

}  // namespace

bool pack_shader_info(const ShaderInfo& info, ArrayView<uint32_t> words) {
  if (words.size() < target::kWords) [[unlikely]] return false;
  if (!valid_domain(static_cast<uint32_t>(info.tess_domain)) || !valid_spacing(static_cast<uint32_t>(info.tess_spacing)) ||
      !valid_topology(static_cast<uint32_t>(info.mesh_topology))) [[unlikely]]
    return false;
  for (const XfbBuffer& buffer : info.xfb)
    if (buffer.stream > 3 || buffer.attribute_count > kXfbMaxAttributes) [[unlikely]] return false;

  uint32_t out[target::kWords] = {};
  out[target::kGprCount] = info.gpr_count;
  out[target::kBarrierCount] = info.barrier_count;
  out[target::kLocalMemory] = info.local_memory_bytes;
  out[target::kCrs] = info.crs_bytes;
  out[target::kHeaderBytes] = info.header_bytes;
  out[target::kWorkgroupXY] = info.workgroup_size[0] | (uint32_t{info.workgroup_size[1]} << 16);
  out[target::kWorkgroupZ] = info.workgroup_size[2];
  out[target::kSharedMemory] = info.shared_memory_bytes;
  out[target::kPixelFlags] = (info.writes_depth ? target::kPixelWritesDepth : 0) | (info.reads_sample_mask ? target::kPixelReadsSampleMask : 0) |
                             (info.post_depth_coverage ? target::kPixelPostDepthCoverage : 0) |
                             (info.sample_shading ? target::kPixelSampleShading : 0) |
                             (info.early_fragment_tests ? target::kPixelEarlyFragmentTests : 0) |
                             (info.depth_bounded ? target::kPixelDepthBounded : 0) | (info.uses_kill ? target::kPixelUsesKill : 0);
  out[target::kTessellation] = static_cast<uint32_t>(info.tess_domain) | (static_cast<uint32_t>(info.tess_spacing) << 2) |
                               (info.tess_ccw ? 1u << 4 : 0) | (info.tess_point_mode ? 1u << 5 : 0);
  out[target::kMeshLimits] = info.mesh_max_primitives | (uint32_t{info.mesh_max_vertices} << 16);
  out[target::kMeshFlags] = static_cast<uint32_t>(info.mesh_topology) | (info.mesh_needs_geometry_header ? 1u << 8 : 0) |
                            (info.mesh_after_task ? 1u << 9 : 0);
  out[target::kTaskPayload] = info.task_payload_bytes;
  out[target::kVtgOutputs] = (info.writes_layer ? 1u : 0) | (info.writes_point_size ? 2u : 0) | (info.writes_vprs_table_index ? 4u : 0) |
                             (uint32_t{info.clip_enable} << 8) | (uint32_t{info.cull_enable} << 16);
  for (uint32_t i = 0; i < kXfbBuffers; ++i) {
    const XfbBuffer& b = info.xfb[i];
    out[target::kXfbFirst + i] = b.stride | (uint32_t{b.stream} << 16) | (uint32_t{b.attribute_count} << 24);
  }
  out[target::kGeometryHeaderOffset] = info.geometry_header_offset;
  out[target::kConstantDataOffset] = info.constant_data_offset;
  out[target::kConstantDataBytes] = info.constant_data_bytes;
  for (uint32_t i = 0; i < target::kWords; ++i) words[i] = out[i];
  return true;
}

bool unpack_shader_info(ArrayView<const uint32_t> words, ShaderInfo* out) {
  if (words.size() < target::kWords) [[unlikely]] return false;
  const uint32_t pixel = words[target::kPixelFlags], tess = words[target::kTessellation], mesh = words[target::kMeshFlags];
  const uint32_t vtg = words[target::kVtgOutputs];
  if ((pixel >> 7) != 0 || (tess >> 6) != 0 || (mesh >> 10) != 0 || (vtg & 0xff0000f8u) != 0) [[unlikely]] return false;
  if (!valid_domain(tess & 3) || !valid_spacing((tess >> 2) & 3) || !valid_topology(mesh & 0xff) || words[target::kWorkgroupZ] > 0xffff) [[unlikely]]
    return false;
  ShaderInfo info;
  for (uint32_t i = 0; i < kXfbBuffers; ++i) {
    const uint32_t w = words[target::kXfbFirst + i];
    if (((w >> 18) & 0x3f) != 0 || (w >> 24) > kXfbMaxAttributes) [[unlikely]] return false;
    info.xfb[i].stride = static_cast<uint16_t>(w);
    info.xfb[i].stream = static_cast<uint8_t>((w >> 16) & 3);
    info.xfb[i].attribute_count = static_cast<uint8_t>(w >> 24);
  }
  info.gpr_count = words[target::kGprCount];
  info.barrier_count = words[target::kBarrierCount];
  info.local_memory_bytes = words[target::kLocalMemory];
  info.crs_bytes = words[target::kCrs];
  info.header_bytes = words[target::kHeaderBytes];
  info.workgroup_size[0] = static_cast<uint16_t>(words[target::kWorkgroupXY]);
  info.workgroup_size[1] = static_cast<uint16_t>(words[target::kWorkgroupXY] >> 16);
  info.workgroup_size[2] = static_cast<uint16_t>(words[target::kWorkgroupZ]);
  info.shared_memory_bytes = words[target::kSharedMemory];
  info.writes_depth = (pixel & target::kPixelWritesDepth) != 0;
  info.reads_sample_mask = (pixel & target::kPixelReadsSampleMask) != 0;
  info.post_depth_coverage = (pixel & target::kPixelPostDepthCoverage) != 0;
  info.sample_shading = (pixel & target::kPixelSampleShading) != 0;
  info.early_fragment_tests = (pixel & target::kPixelEarlyFragmentTests) != 0;
  info.depth_bounded = (pixel & target::kPixelDepthBounded) != 0;
  info.uses_kill = (pixel & target::kPixelUsesKill) != 0;
  info.tess_domain = static_cast<TessDomain>(tess & 3);
  info.tess_spacing = static_cast<TessSpacing>((tess >> 2) & 3);
  info.tess_ccw = (tess & (1u << 4)) != 0;
  info.tess_point_mode = (tess & (1u << 5)) != 0;
  info.mesh_max_primitives = static_cast<uint16_t>(words[target::kMeshLimits]);
  info.mesh_max_vertices = static_cast<uint16_t>(words[target::kMeshLimits] >> 16);
  info.mesh_topology = static_cast<MeshTopology>(mesh & 0xff);
  info.mesh_needs_geometry_header = (mesh & (1u << 8)) != 0;
  info.mesh_after_task = (mesh & (1u << 9)) != 0;
  info.task_payload_bytes = words[target::kTaskPayload];
  info.writes_layer = (vtg & 1) != 0;
  info.writes_point_size = (vtg & 2) != 0;
  info.writes_vprs_table_index = (vtg & 4) != 0;
  info.clip_enable = static_cast<uint8_t>(vtg >> 8);
  info.cull_enable = static_cast<uint8_t>(vtg >> 16);
  info.geometry_header_offset = words[target::kGeometryHeaderOffset];
  info.constant_data_offset = words[target::kConstantDataOffset];
  info.constant_data_bytes = words[target::kConstantDataBytes];
  *out = info;
  return true;
}

}  // namespace hardware::nv_isa
