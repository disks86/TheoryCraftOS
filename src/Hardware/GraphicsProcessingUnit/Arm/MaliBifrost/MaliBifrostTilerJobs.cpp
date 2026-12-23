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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostTilerJobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"

namespace hardware::mali_bifrost {

namespace {

namespace jt = desc::common::job_type;
namespace prim = desc::common::primitive;
namespace psz = desc::common::primitive_size;
namespace cjp = desc::common::compute_job_parameters;

// Draw Mode values by DrawMode, per architecture (0xFF: none).
constexpr uint8_t kNoMode = 0xFF;
constexpr uint8_t kModesV6[] = {
    desc::v6::draw_mode::kPoints,        desc::v6::draw_mode::kLines,         desc::v6::draw_mode::kLineStrip, desc::v6::draw_mode::kLineLoop,
    desc::v6::draw_mode::kTriangles,     desc::v6::draw_mode::kTriangleStrip, desc::v6::draw_mode::kTriangleFan,
    desc::v6::draw_mode::kPolygon,       desc::v6::draw_mode::kQuads,         desc::v6::draw_mode::kQuadStrip,
};
constexpr uint8_t kModesV7[] = {
    desc::v7::draw_mode::kPoints,        desc::v7::draw_mode::kLines,         desc::v7::draw_mode::kLineStrip, desc::v7::draw_mode::kLineLoop,
    desc::v7::draw_mode::kTriangles,     desc::v7::draw_mode::kTriangleStrip, desc::v7::draw_mode::kTriangleFan,
    desc::v7::draw_mode::kPolygon,       desc::v7::draw_mode::kQuads,         kNoMode,
};
static_assert(sizeof(kModesV6) == static_cast<uint32_t>(DrawMode::QuadStrip) + 1 && sizeof(kModesV7) == sizeof(kModesV6));

constexpr uint32_t index_type_of(uint32_t bytes) {
  return bytes == 1 ? desc::common::index_type::kUINT8
         : bytes == 2 ? desc::common::index_type::kUINT16
                      : bytes == 4 ? desc::common::index_type::kUINT32 : desc::common::index_type::kNone;
}
constexpr uint32_t restart_value(RestartMode mode) {
  return mode == RestartMode::Implicit   ? desc::common::primitive_restart::kImplicit
         : mode == RestartMode::Explicit ? desc::common::primitive_restart::kExplicit
                                         : desc::common::primitive_restart::kNone;
}
constexpr uint32_t point_size_value(PointSizeSource source) {
  return source == PointSizeSource::ArrayFp16   ? desc::common::point_size_array_format::kFP16
         : source == PointSizeSource::ArrayFp32 ? desc::common::point_size_array_format::kFP32
                                                : desc::common::point_size_array_format::kNone;
}

[[nodiscard]] bool primitive_ok(uint32_t arch, const PrimitiveFields& f, uint32_t* mode) {
  if (!draw_mode_value(arch, f.mode, mode)) [[unlikely]] return false;
  if (f.count == 0) [[unlikely]] return false;
  const bool indexed = f.index_bytes != 0;
  if (indexed && index_type_of(f.index_bytes) == desc::common::index_type::kNone) [[unlikely]] return false;
  if (indexed && (f.indices == 0 || (f.indices & (f.index_bytes - 1)) != 0)) [[unlikely]] return false;
  if (!indexed && f.indices != 0) [[unlikely]] return false;
  if (!indexed && f.restart != RestartMode::None) [[unlikely]] return false;
  if (f.restart == RestartMode::Explicit && f.index_bytes < 4 && f.restart_index >> (8 * f.index_bytes) != 0) [[unlikely]] return false;
  if (f.job_task_split >= (1u << prim::kJobTaskSplit.width)) [[unlikely]] return false;
  return true;
}

[[nodiscard]] bool copy_draw(ByteView job, uint32_t offset, ConstByteView draw) {
  if (draw.size() != kDrawBytes) [[unlikely]] return false;
  return job.subview(offset, kDrawBytes).copy_from(draw);
}

}  // namespace

bool draw_mode_value(uint32_t arch, DrawMode mode, uint32_t* out) {
  const uint32_t i = static_cast<uint32_t>(mode);
  if (i >= sizeof(kModesV6) || (arch != 6 && arch != 7)) [[unlikely]] return false;
  const uint8_t value = arch == 6 ? kModesV6[i] : kModesV7[i];
  if (value == kNoMode) [[unlikely]] return false;
  *out = value;
  return true;
}

ProvokingVertex provoking_vertex(DrawMode mode, bool first) {
  ProvokingVertex v;
  v.primitive_first = is_line_mode(mode) || first;
  v.draw_flat_shading_vertex = first ? 1 : 0;
  return v;
}

bool write_primitive(ByteView d, uint32_t arch, const PrimitiveFields& f) {
  uint32_t mode = 0;
  if (d.size() < prim::kSize || !primitive_ok(arch, f, &mode)) [[unlikely]] return false;
  const ByteView p = d.first(prim::kSize);
  p.fill(0);
  bool ok = desc::pack(p, prim::kDrawMode, mode);
  ok &= desc::pack(p, prim::kIndexType, index_type_of(f.index_bytes));
  ok &= desc::pack(p, prim::kPointSizeArrayFormat, point_size_value(f.point_size));
  ok &= desc::pack(p, prim::kFirstProvokingVertex, f.first_provoking_vertex ? 1 : 0);
  ok &= desc::pack(p, prim::kLowDepthCull, f.low_depth_cull ? 1 : 0);
  ok &= desc::pack(p, prim::kHighDepthCull, f.high_depth_cull ? 1 : 0);
  ok &= desc::pack(p, prim::kSecondaryShader, f.secondary_shader ? 1 : 0);
  ok &= desc::pack(p, prim::kPrimitiveRestart, restart_value(f.restart));
  ok &= desc::pack(p, prim::kJobTaskSplit, f.job_task_split);
  ok &= desc::pack(p, prim::kBaseVertexOffset, static_cast<uint32_t>(f.base_vertex));
  ok &= desc::pack(p, prim::kPrimitiveRestartIndex, f.restart == RestartMode::Explicit ? f.restart_index : 0);
  ok &= desc::pack(p, prim::kIndexCount, f.count);
  ok &= desc::pack(p, prim::kIndices, f.indices);
  if (!ok) [[unlikely]] p.fill(0);
  return ok;
}

bool read_primitive(ConstByteView d, uint32_t arch, PrimitiveFields* out) {
  uint64_t mode = 0, type = 0, psa = 0, first = 0, low = 0, high = 0, secondary = 0, restart = 0, split = 0, base = 0, restart_index = 0, count = 0,
           indices = 0;
  if (!desc::unpack(d, prim::kDrawMode, &mode) || !desc::unpack(d, prim::kIndexType, &type) || !desc::unpack(d, prim::kPointSizeArrayFormat, &psa) ||
      !desc::unpack(d, prim::kFirstProvokingVertex, &first) || !desc::unpack(d, prim::kLowDepthCull, &low) ||
      !desc::unpack(d, prim::kHighDepthCull, &high) || !desc::unpack(d, prim::kSecondaryShader, &secondary) ||
      !desc::unpack(d, prim::kPrimitiveRestart, &restart) || !desc::unpack(d, prim::kJobTaskSplit, &split) ||
      !desc::unpack(d, prim::kBaseVertexOffset, &base) || !desc::unpack(d, prim::kPrimitiveRestartIndex, &restart_index) ||
      !desc::unpack(d, prim::kIndexCount, &count) || !desc::unpack(d, prim::kIndices, &indices)) [[unlikely]]
    return false;
  PrimitiveFields f;
  bool found = false;
  for (uint32_t i = 0; i < sizeof(kModesV6); ++i) {
    uint32_t value = 0;
    if (draw_mode_value(arch, static_cast<DrawMode>(i), &value) && value == mode) {
      f.mode = static_cast<DrawMode>(i);
      found = true;
      break;
    }
  }
  if (!found) [[unlikely]] return false;
  f.index_bytes = type == desc::common::index_type::kUINT8 ? 1 : type == desc::common::index_type::kUINT16 ? 2 : type == desc::common::index_type::kUINT32 ? 4 : 0;
  if (type != desc::common::index_type::kNone && f.index_bytes == 0) [[unlikely]] return false;
  f.point_size = psa == desc::common::point_size_array_format::kFP16   ? PointSizeSource::ArrayFp16
                 : psa == desc::common::point_size_array_format::kFP32 ? PointSizeSource::ArrayFp32
                                                                       : PointSizeSource::Fixed;
  f.restart = restart == desc::common::primitive_restart::kImplicit   ? RestartMode::Implicit
              : restart == desc::common::primitive_restart::kExplicit ? RestartMode::Explicit
                                                                      : RestartMode::None;
  f.first_provoking_vertex = first != 0;
  f.low_depth_cull = low != 0;
  f.high_depth_cull = high != 0;
  f.secondary_shader = secondary != 0;
  f.job_task_split = static_cast<uint32_t>(split);
  f.base_vertex = static_cast<int32_t>(static_cast<uint32_t>(base));
  f.restart_index = static_cast<uint32_t>(restart_index);
  f.count = static_cast<uint32_t>(count);
  f.indices = indices;
  *out = f;
  return true;
}

bool write_primitive_size(ByteView d, PointSizeSource source, const PrimitiveSize& size) {
  if (d.size() < psz::kSize) [[unlikely]] return false;
  const bool array = source != PointSizeSource::Fixed;
  if (array && size.size_array == 0) [[unlikely]] return false;
  d.first(psz::kSize).fill(0);
  return array ? desc::pack(d, psz::kSizeArray, size.size_array) : desc::pack(d, psz::kFixedSized, size.fixed_size_bits);
}

bool write_compute_job(ByteView job, const JobHeader& header, const InvocationFields& invocation, uint32_t job_task_split, ConstByteView draw) {
  namespace cj = desc::common::compute_job;
  if (job.size() < kComputeJobBytes || draw.size() != kDrawBytes) [[unlikely]] return false;
  if (header.type != jt::kCompute && header.type != jt::kVertex) [[unlikely]] return false;
  if (job_task_split >= (1u << cjp::kJobTaskSplit.width)) [[unlikely]] return false;
  const ByteView j = job.first(kComputeJobBytes);
  j.fill(0);
  if (!write_job_header(j, header)) [[unlikely]] return false;
  bool ok = write_invocation(j.subview(cj::kInvocation, desc::common::invocation::kSize), invocation);
  ok &= desc::pack(j.subview(cj::kParameters, cjp::kSize), cjp::kJobTaskSplit, job_task_split);
  ok &= copy_draw(j, cj::kDraw, draw);
  if (!ok) [[unlikely]] j.fill(0);
  return ok;
}

bool write_tiler_job(ByteView job, JobHeader header, uint32_t arch, const InvocationFields& invocation, const PrimitiveFields& primitive,
                     const PrimitiveSize& size, uint64_t tiler_context, ConstByteView draw) {
  namespace tj = desc::common::tiler_job;
  header.type = jt::kTiler;
  if (job.size() < kTilerJobBytes || draw.size() != kDrawBytes) [[unlikely]] return false;
  if (tiler_context == 0 || (tiler_context & (desc::common::tiler_context::kAlign - 1)) != 0) [[unlikely]] return false;
  const ByteView j = job.first(kTilerJobBytes);
  j.fill(0);
  bool ok = write_job_header(j, header);
  ok = ok && write_invocation(j.subview(tj::kInvocation, desc::common::invocation::kSize), invocation);
  ok = ok && write_primitive(j.subview(tj::kPrimitive, prim::kSize), arch, primitive);
  ok = ok && write_primitive_size(j.subview(tj::kPrimitiveSize, psz::kSize), primitive.point_size, size);
  ok = ok && desc::pack(j.subview(tj::kTiler, desc::common::tiler_pointer::kSize), desc::common::tiler_pointer::kAddress, tiler_context);
  ok = ok && copy_draw(j, tj::kDraw, draw);
  if (!ok) [[unlikely]] j.fill(0);
  return ok;
}

bool write_indexed_vertex_job(ByteView job, JobHeader header, uint32_t arch, const InvocationFields& invocation, const PrimitiveFields& primitive,
                              const PrimitiveSize& size, uint64_t tiler_context, ConstByteView fragment_draw, ConstByteView vertex_draw) {
  namespace ij = desc::common::indexed_vertex_job;
  header.type = jt::kIndexedVertex;
  if (job.size() < kIndexedVertexJobBytes || fragment_draw.size() != kDrawBytes || vertex_draw.size() != kDrawBytes) [[unlikely]] return false;
  if (tiler_context == 0 || (tiler_context & (desc::common::tiler_context::kAlign - 1)) != 0) [[unlikely]] return false;
  const ByteView j = job.first(kIndexedVertexJobBytes);
  j.fill(0);
  bool ok = write_job_header(j, header);
  ok = ok && write_invocation(j.subview(ij::kInvocation, desc::common::invocation::kSize), invocation);
  ok = ok && write_primitive(j.subview(ij::kPrimitive, prim::kSize), arch, primitive);
  ok = ok && write_primitive_size(j.subview(ij::kPrimitiveSize, psz::kSize), primitive.point_size, size);
  ok = ok && desc::pack(j.subview(ij::kTiler, desc::common::tiler_pointer::kSize), desc::common::tiler_pointer::kAddress, tiler_context);
  ok = ok && copy_draw(j, ij::kFragmentDraw, fragment_draw);
  ok = ok && copy_draw(j, ij::kVertexDraw, vertex_draw);
  if (!ok) [[unlikely]] j.fill(0);
  return ok;
}

bool JobScoreboard::add(uint32_t type, uint16_t vertex_job, JobHeader* out) {
  if (type > jt::kIndexedVertex || type == jt::kFragment || type == jt::kNotStarted || type == jt::kGeometry || type == jt::kFused) [[unlikely]]
    return false;
  if (count_ >= kMaxJobs) [[unlikely]] return false;
  const uint16_t index = static_cast<uint16_t>(count_ + 1);
  if (vertex_job != 0) {
    // Only a tiler job reads a vertex job's output, and only one written earlier in this chain.
    if (type != jt::kTiler || vertex_job >= index) [[unlikely]] return false;
    if (((vertex_bits_[(vertex_job - 1) / 64] >> ((vertex_job - 1) % 64)) & 1) == 0) [[unlikely]] return false;
  }
  JobHeader h;
  h.type = type;
  h.index = index;
  h.barrier = type == jt::kCompute;
  h.dependency1 = vertex_job;
  const bool uses_tiler = type == jt::kTiler || type == jt::kIndexedVertex;
  if (uses_tiler) {
    h.dependency2 = last_tiler_;
    last_tiler_ = index;
  }
  if (type == jt::kVertex) vertex_bits_[(index - 1) / 64] |= uint64_t{1} << ((index - 1) % 64);
  count_ = index;
  *out = h;
  return true;
}

JobHeader fragment_job_header() {
  JobHeader h;
  h.type = jt::kFragment;
  h.index = 1;
  return h;
}

}  // namespace hardware::mali_bifrost
