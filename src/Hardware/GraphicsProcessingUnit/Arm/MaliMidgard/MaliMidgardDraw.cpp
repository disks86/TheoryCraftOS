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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMath.hpp"

namespace hardware::mali_midgard::draw {

namespace I = desc::Invocation;
namespace P = desc::Primitive;
namespace JT = desc::enums::JobType;

static_assert(desc::v4::ComputeJob::kInvocation == 32 && desc::v4::ComputeJob::kParameters == 40 && desc::v4::ComputeJob::kDraw == 64);
static_assert(desc::v5::ComputeJob::kDraw == 64 && desc::TilerJob::kPrimitive == 40 && desc::TilerJob::kPrimitiveSize == 184);
static_assert(desc::v4::Draw::kBytes == kDrawWords * 4 && desc::v5::Draw::kBytes == kDrawWords * 4);
static_assert(desc::v4::ComputeJob::kComputePadding + desc::v4::ComputePadding::kBytes == kComputeJobWordsV4 * 4);
static_assert(desc::TilerJob::kPrimitiveSize + desc::PrimitiveSize::kBytes == kTilerJobWords * 4);

namespace {

constexpr uint64_t kVaLimit = uint64_t{1} << 48;
constexpr uint32_t kInvocationWord = desc::TilerJob::kInvocation / 4;     // 8
constexpr uint32_t kParametersWord = desc::v4::ComputeJob::kParameters / 4; // 10
constexpr uint32_t kPrimitiveWord = desc::TilerJob::kPrimitive / 4;       // 10
constexpr uint32_t kDrawWord = desc::TilerJob::kDraw / 4;                 // 16
constexpr uint32_t kPrimitiveSizeWord = desc::TilerJob::kPrimitiveSize / 4;   // 46

bool address_ok(uint64_t address, uint64_t alignment) { return address < kVaLimit && (address & (alignment - 1)) == 0; }

// The v4 and v5 Draw descriptors share every field but v5's "exclude filtered perf counters" (checked below), so one packer serves both.
constexpr bool same(desc::DescriptorField a, desc::DescriptorField b) { return a.word == b.word && a.shift == b.shift && a.bits == b.bits; }
#define MALI_MIDGARD_SAME_DRAW_FIELD(name) static_assert(same(desc::v4::Draw::name, desc::v5::Draw::name))
MALI_MIDGARD_SAME_DRAW_FIELD(kFourComponentsPerVertex);
MALI_MIDGARD_SAME_DRAW_FIELD(kDrawDescriptorIs64b);
MALI_MIDGARD_SAME_DRAW_FIELD(kTextureDescriptorIs64b);
MALI_MIDGARD_SAME_DRAW_FIELD(kOcclusionQuery);
MALI_MIDGARD_SAME_DRAW_FIELD(kFrontFaceCcw);
MALI_MIDGARD_SAME_DRAW_FIELD(kCullFrontFace);
MALI_MIDGARD_SAME_DRAW_FIELD(kCullBackFace);
MALI_MIDGARD_SAME_DRAW_FIELD(kFlatShadingVertex);
MALI_MIDGARD_SAME_DRAW_FIELD(kPrimitiveBarrier);
MALI_MIDGARD_SAME_DRAW_FIELD(kCleanFragmentWrite);
MALI_MIDGARD_SAME_DRAW_FIELD(kInstanceSize);
MALI_MIDGARD_SAME_DRAW_FIELD(kInstancePrimitiveSize);
MALI_MIDGARD_SAME_DRAW_FIELD(kOffsetStart);
MALI_MIDGARD_SAME_DRAW_FIELD(kPrimitiveIndexBase);
MALI_MIDGARD_SAME_DRAW_FIELD(kPosition);
MALI_MIDGARD_SAME_DRAW_FIELD(kUniformBuffers);
MALI_MIDGARD_SAME_DRAW_FIELD(kTextures);
MALI_MIDGARD_SAME_DRAW_FIELD(kSamplers);
MALI_MIDGARD_SAME_DRAW_FIELD(kPushUniforms);
MALI_MIDGARD_SAME_DRAW_FIELD(kState);
MALI_MIDGARD_SAME_DRAW_FIELD(kAttributeBuffers);
MALI_MIDGARD_SAME_DRAW_FIELD(kAttributes);
MALI_MIDGARD_SAME_DRAW_FIELD(kVaryingBuffers);
MALI_MIDGARD_SAME_DRAW_FIELD(kVaryings);
MALI_MIDGARD_SAME_DRAW_FIELD(kViewport);
MALI_MIDGARD_SAME_DRAW_FIELD(kOcclusion);
MALI_MIDGARD_SAME_DRAW_FIELD(kThreadStorage);
#undef MALI_MIDGARD_SAME_DRAW_FIELD
namespace D = desc::v4::Draw;

bool pack_draw(Words w, const DrawDescriptor& d) {
  const Optional<uint8_t> instance = encode_padded(d.instance_size);
  const Optional<uint8_t> primitive = encode_padded(d.instance_primitive_size);
  if (!instance.has_value() || !primitive.has_value()) [[unlikely]] return false;
  bool ok = pack(w, D::kFourComponentsPerVertex, 1);
  ok &= pack(w, D::kDrawDescriptorIs64b, 1);
  ok &= pack(w, D::kTextureDescriptorIs64b, 1);
  ok &= pack(w, D::kOcclusionQuery, d.occlusion_mode);
  ok &= pack(w, D::kFrontFaceCcw, d.front_face_ccw);
  ok &= pack(w, D::kCullFrontFace, d.cull_front_face);
  ok &= pack(w, D::kCullBackFace, d.cull_back_face);
  ok &= pack(w, D::kFlatShadingVertex, d.flat_shading_vertex);
  ok &= pack(w, D::kPrimitiveBarrier, d.primitive_barrier);
  ok &= pack(w, D::kCleanFragmentWrite, d.clean_fragment_write);
  ok &= pack(w, D::kInstanceSize, instance.value());
  ok &= pack(w, D::kInstancePrimitiveSize, primitive.value());
  ok &= pack_signed(w, D::kOffsetStart, d.offset_start);
  ok &= pack_signed(w, D::kPrimitiveIndexBase, d.primitive_index_base);
  ok &= pack(w, D::kPosition, d.position);
  ok &= pack(w, D::kUniformBuffers, d.uniform_buffers);
  ok &= pack(w, D::kTextures, d.textures);
  ok &= pack(w, D::kSamplers, d.samplers);
  ok &= pack(w, D::kPushUniforms, d.push_uniforms);
  ok &= pack(w, D::kState, d.state);
  ok &= pack(w, D::kAttributeBuffers, d.attribute_buffers);
  ok &= pack(w, D::kAttributes, d.attributes);
  ok &= pack(w, D::kVaryingBuffers, d.varying_buffers);
  ok &= pack(w, D::kVaryings, d.varyings);
  ok &= pack(w, D::kViewport, d.viewport);
  ok &= pack(w, D::kOcclusion, d.occlusion);
  ok &= pack(w, D::kThreadStorage, d.thread_storage);
  return ok;
}

}  // namespace

Optional<uint8_t> encode_padded(uint32_t value) {
  if (value == 0) [[unlikely]] return {};
  const uint32_t shift = static_cast<uint32_t>(__builtin_ctz(value));
  const uint32_t odd_part = value >> shift;   // 2 * odd + 1
  if (odd_part > 15) [[unlikely]] return {};
  return static_cast<uint8_t>(shift | (((odd_part - 1) / 2) << 5));
}

uint32_t padded_vertex_count(uint32_t vertex_count) {
  if (vertex_count < 10) return vertex_count;
  if (vertex_count < 20) return (vertex_count + 1) & ~1u;
  const uint32_t n = math::floor_log2(vertex_count) + 1 - 4;
  const uint32_t nibble = (vertex_count >> n) & 0xF;
  uint64_t padded = 0;
  switch ((nibble >> 1) & 3) {
    case 0: padded = (nibble & 1) == 0 ? uint64_t{9} << n : uint64_t{5} << (n + 1); break;
    case 1: padded = uint64_t{3} << (n + 2); break;
    case 2: padded = uint64_t{7} << (n + 1); break;
    default: padded = uint64_t{1} << (n + 4); break;
  }
  return padded > 0xFFFF'FFFFu ? 0 : static_cast<uint32_t>(padded);
}

Optional<Invocation> compute_invocation(uint32_t size_x, uint32_t size_y, uint32_t size_z, uint32_t count_x, uint32_t count_y,
                                        uint32_t count_z) {
  const uint32_t values[6] = {size_x, size_y, size_z, count_x, count_y, count_z};
  uint8_t starts[6] = {};
  uint64_t packed = 0;
  uint32_t shift = 0;
  for (uint32_t i = 0; i < 6; ++i) {
    if (values[i] == 0) [[unlikely]] return {};
    starts[i] = static_cast<uint8_t>(shift);
    packed |= static_cast<uint64_t>(values[i] - 1) << shift;
    shift += math::ceil_log2(values[i]);
    if (shift > 32) [[unlikely]] return {};
  }
  Invocation inv;
  inv.invocations = static_cast<uint32_t>(packed);
  inv.size_y_shift = starts[1];
  inv.size_z_shift = starts[2];
  inv.workgroups_x_shift = starts[3];
  inv.workgroups_y_shift = starts[4];
  inv.workgroups_z_shift = starts[5];
  inv.thread_group_split = starts[3];
  // The 5-bit size shifts cannot hold 32; a size Y or Z starting at bit 32 means the sizes alone used every bit.
  if (inv.size_y_shift > 31 || inv.size_z_shift > 31) [[unlikely]] return {};
  return inv;
}

Optional<Invocation> vertex_invocation(uint32_t vertex_count, uint32_t instance_count) {
  if (vertex_count == 0) [[unlikely]] return {};
  if (instance_count <= 1) {
    Invocation inv;
    inv.invocations = vertex_count - 1;
    inv.workgroups_z_shift = 32;
    inv.thread_group_split = kThreadGroupSplitMinEfficient;
    return inv;
  }
  const uint32_t padded = padded_vertex_count(vertex_count);
  if (padded == 0) [[unlikely]] return {};
  Optional<Invocation> inv = compute_invocation(1, 1, 1, 1, padded, instance_count);
  if (!inv.has_value()) [[unlikely]] return {};
  inv.value().thread_group_split = kThreadGroupSplitMinEfficient;
  return inv;
}

Optional<uint32_t> compute_job_task_split(uint32_t size_x, uint32_t size_y, uint32_t size_z) {
  if (size_x == 0 || size_y == 0 || size_z == 0) [[unlikely]] return {};
  const uint32_t split = math::ceil_log2(uint64_t{size_x} + 1) + math::ceil_log2(uint64_t{size_y} + 1) + math::ceil_log2(uint64_t{size_z} + 1);
  if (split > 15) [[unlikely]] return {};
  return split;
}

bool encode_invocation(Words words, const Invocation& inv) {
  if (words.size() < 2) [[unlikely]] return false;
  uint32_t w[2] = {};
  Words v(w, 2);
  bool ok = pack(v, I::kInvocations, inv.invocations);
  ok &= pack(v, I::kSizeYShift, inv.size_y_shift);
  ok &= pack(v, I::kSizeZShift, inv.size_z_shift);
  ok &= pack(v, I::kWorkgroupsXShift, inv.workgroups_x_shift);
  ok &= pack(v, I::kWorkgroupsYShift, inv.workgroups_y_shift);
  ok &= pack(v, I::kWorkgroupsZShift, inv.workgroups_z_shift);
  ok &= pack(v, I::kThreadGroupSplit, inv.thread_group_split);
  if (!ok) [[unlikely]] return false;
  words[0] = w[0];
  words[1] = w[1];
  return true;
}

bool decode_invocation(ConstWords words, Invocation* out) {
  uint64_t f[7] = {};
  bool ok = unpack(words, I::kInvocations, &f[0]);
  ok &= unpack(words, I::kSizeYShift, &f[1]);
  ok &= unpack(words, I::kSizeZShift, &f[2]);
  ok &= unpack(words, I::kWorkgroupsXShift, &f[3]);
  ok &= unpack(words, I::kWorkgroupsYShift, &f[4]);
  ok &= unpack(words, I::kWorkgroupsZShift, &f[5]);
  ok &= unpack(words, I::kThreadGroupSplit, &f[6]);
  if (!ok) [[unlikely]] return false;
  out->invocations = static_cast<uint32_t>(f[0]);
  out->size_y_shift = static_cast<uint8_t>(f[1]);
  out->size_z_shift = static_cast<uint8_t>(f[2]);
  out->workgroups_x_shift = static_cast<uint8_t>(f[3]);
  out->workgroups_y_shift = static_cast<uint8_t>(f[4]);
  out->workgroups_z_shift = static_cast<uint8_t>(f[5]);
  out->thread_group_split = static_cast<uint8_t>(f[6]);
  return true;
}

bool valid_draw(uint8_t architecture, const DrawDescriptor& d) {
  if (architecture != 4 && architecture != 5) [[unlikely]] return false;
  if (!encode_padded(d.instance_size).has_value() || !encode_padded(d.instance_primitive_size).has_value()) [[unlikely]] return false;
  if (d.occlusion_mode != desc::enums::OcclusionMode::kDisabled && d.occlusion_mode != desc::enums::OcclusionMode::kPredicate &&
      d.occlusion_mode != desc::enums::OcclusionMode::kCounter) [[unlikely]] return false;
  if ((d.occlusion_mode != desc::enums::OcclusionMode::kDisabled) != (d.occlusion != 0)) [[unlikely]] return false;
  if (d.flat_shading_vertex > 1) [[unlikely]] return false;
  if (d.exclude_filtered_perf_counters && architecture == 4) [[unlikely]] return false;
  bool ok = address_ok(d.state, desc::v4::RendererState::kAlignment);
  ok &= address_ok(d.attribute_buffers, desc::AttributeBuffer::kAlignment);
  ok &= address_ok(d.varying_buffers, desc::AttributeBuffer::kAlignment);
  ok &= address_ok(d.attributes, desc::Attribute::kAlignment);
  ok &= address_ok(d.varyings, desc::Attribute::kAlignment);
  ok &= address_ok(d.uniform_buffers, desc::UniformBuffer::kAlignment);
  ok &= address_ok(d.samplers, desc::Sampler::kAlignment);
  ok &= address_ok(d.viewport, desc::Viewport::kAlignment);
  ok &= address_ok(d.textures, 8);
  ok &= address_ok(d.occlusion, 8);
  ok &= address_ok(d.position, 16);       // fp32 vec4 per vertex (11.4)
  ok &= address_ok(d.push_uniforms, 16);  // vec4 units (11.1)
  // v4: the SFBD itself (64-byte aligned); v5: the MFBD pointer with its tag in bits [5:0] (11.8), whose bit 0 is always set.
  ok &= architecture == 4 ? address_ok(d.thread_storage, 64) : (d.thread_storage < kVaLimit && (d.thread_storage == 0 || (d.thread_storage & 1) != 0));
  return ok;
}

bool encode_draw(Words words, uint8_t architecture, const DrawDescriptor& d) {
  if (words.size() < kDrawWords || !valid_draw(architecture, d)) [[unlikely]] return false;
  uint32_t w[kDrawWords] = {};
  Words v(w, kDrawWords);
  bool ok = pack_draw(v, d);
  if (architecture == 5) ok &= pack(v, desc::v5::Draw::kExcludeFilteredPerfCounters, d.exclude_filtered_perf_counters);
  if (!ok) [[unlikely]] return false;
  return words.first(kDrawWords).copy_from(ConstWords(w, kDrawWords));
}

bool valid_primitive(const PrimitiveState& p) {
  namespace DM = desc::enums::DrawMode;
  namespace IT = desc::enums::IndexType;
  namespace PR = desc::enums::PrimitiveRestart;
  const bool mode_ok = (p.draw_mode >= DM::kPoints && p.draw_mode <= DM::kLineLoop) || (p.draw_mode >= DM::kTriangles && p.draw_mode <= DM::kParallelogram);
  if (!mode_ok || p.index_type > IT::kUint32 || p.index_count == 0) [[unlikely]] return false;
  if ((p.index_type == IT::kNone) != (p.indices == 0)) [[unlikely]] return false;
  const uint64_t index_bytes = p.index_type == IT::kNone ? 1 : uint64_t{1} << (p.index_type - 1);
  if (!address_ok(p.indices, index_bytes)) [[unlikely]] return false;
  if (p.primitive_restart != PR::kNone && p.primitive_restart != PR::kImplicit && p.primitive_restart != PR::kExplicit) [[unlikely]] return false;
  if (p.primitive_restart != PR::kNone && p.index_type == IT::kNone) [[unlikely]] return false;
  if (p.primitive_restart != PR::kExplicit && p.primitive_restart_index != 0) [[unlikely]] return false;
  if (p.point_size_array_format != desc::enums::PointSizeArrayFormat::kNone && p.point_size_array_format != desc::enums::PointSizeArrayFormat::kFp16)
      [[unlikely]] return false;   // the per-vertex point size is a buffer of fp16 values (11.4)
  if (p.point_size_array_format != desc::enums::PointSizeArrayFormat::kNone && p.draw_mode != DM::kPoints) [[unlikely]] return false;
  return true;
}

bool encode_primitive(Words words, const PrimitiveState& p) {
  if (words.size() < desc::Primitive::kBytes / 4 || !valid_primitive(p)) [[unlikely]] return false;
  uint32_t w[desc::Primitive::kBytes / 4] = {};
  Words v(w, desc::Primitive::kBytes / 4);
  bool ok = pack(v, P::kDrawMode, p.draw_mode);
  ok &= pack(v, P::kIndexType, p.index_type);
  ok &= pack(v, P::kPointSizeArrayFormat, p.point_size_array_format);
  ok &= pack(v, P::kFirstProvokingVertex, is_line_mode(p.draw_mode) ? 1 : p.first_provoking_vertex);
  ok &= pack(v, P::kLowDepthCull, p.low_depth_cull);
  ok &= pack(v, P::kHighDepthCull, p.high_depth_cull);
  ok &= pack(v, P::kPrimitiveRestart, p.primitive_restart);
  ok &= pack(v, P::kJobTaskSplit, kTilerJobTaskSplit);
  ok &= pack_signed(v, P::kBaseVertexOffset, p.base_vertex_offset);
  ok &= pack(v, P::kPrimitiveRestartIndex, p.primitive_restart_index);
  ok &= pack(v, P::kIndexCount, p.index_count - 1);
  ok &= pack(v, P::kIndices, p.indices);
  if (!ok) [[unlikely]] return false;
  return words.first(desc::Primitive::kBytes / 4).copy_from(ConstWords(w, desc::Primitive::kBytes / 4));
}

bool encode_shader_job_payload(Words job, uint8_t architecture, const Invocation& invocation, uint32_t job_task_split,
                               const DrawDescriptor& draw) {
  if (architecture != 4 && architecture != 5) [[unlikely]] return false;
  const uint32_t words = compute_job_words(architecture);
  if (job.size() < words || job_task_split > 15 || !valid_draw(architecture, draw)) [[unlikely]] return false;
  uint32_t w[kComputeJobWordsV4] = {};
  Words v(w, words);
  bool ok = encode_invocation(v.subview(kInvocationWord, 2), invocation);
  ok &= pack(v.subview(kParametersWord, desc::ComputeJobParameters::kBytes / 4), desc::ComputeJobParameters::kJobTaskSplit, job_task_split);
  ok &= encode_draw(v.subview(kDrawWord, kDrawWords), architecture, draw);
  if (!ok) [[unlikely]] return false;
  return job.subview(jobs::kHeaderWords, words - jobs::kHeaderWords).copy_from(ConstWords(w + jobs::kHeaderWords, words - jobs::kHeaderWords));
}

bool encode_tiler_job_payload(Words job, uint8_t architecture, const Invocation& invocation, const PrimitiveState& primitive,
                              const DrawDescriptor& draw, const PrimitiveSize& size) {
  if (job.size() < kTilerJobWords || !valid_draw(architecture, draw) || draw.position == 0) [[unlikely]] return false;
  const bool array = primitive.point_size_array_format != desc::enums::PointSizeArrayFormat::kNone;
  if (array != (size.size_array != 0) || !address_ok(size.size_array, 2)) [[unlikely]] return false;
  uint32_t w[kTilerJobWords] = {};
  Words v(w, kTilerJobWords);
  bool ok = encode_invocation(v.subview(kInvocationWord, 2), invocation);
  ok &= encode_primitive(v.subview(kPrimitiveWord, desc::Primitive::kBytes / 4), primitive);
  ok &= encode_draw(v.subview(kDrawWord, kDrawWords), architecture, draw);
  Words size_words = v.subview(kPrimitiveSizeWord, desc::PrimitiveSize::kBytes / 4);
  ok &= array ? pack(size_words, desc::PrimitiveSize::kSizeArray, size.size_array)
              : pack(size_words, desc::PrimitiveSize::kFixedSized, size.fixed_size_bits);
  if (!ok) [[unlikely]] return false;
  return job.subview(jobs::kHeaderWords, kTilerJobWords - jobs::kHeaderWords)
      .copy_from(ConstWords(w + jobs::kHeaderWords, kTilerJobWords - jobs::kHeaderWords));
}

bool encode_compute_job(Words job, uint8_t architecture, jobs::JobHeader header, const Invocation& invocation, uint32_t job_task_split,
                        const DrawDescriptor& draw) {
  header.type = JT::kCompute;
  header.barrier = true;
  if (!jobs::valid_header(header)) [[unlikely]] return false;
  return encode_shader_job_payload(job, architecture, invocation, job_task_split, draw) && jobs::encode_header(job, header);
}

bool encode_vertex_job(Words job, uint8_t architecture, jobs::JobHeader header, const Invocation& invocation, const DrawDescriptor& draw) {
  header.type = JT::kVertex;
  if (!jobs::valid_header(header)) [[unlikely]] return false;
  return encode_shader_job_payload(job, architecture, invocation, kVertexJobTaskSplit, draw) && jobs::encode_header(job, header);
}

bool encode_tiler_job(Words job, uint8_t architecture, jobs::JobHeader header, const Invocation& invocation, const PrimitiveState& primitive,
                      const DrawDescriptor& draw, const PrimitiveSize& size) {
  header.type = JT::kTiler;
  if (!jobs::valid_header(header)) [[unlikely]] return false;
  return encode_tiler_job_payload(job, architecture, invocation, primitive, draw, size) && jobs::encode_header(job, header);
}

}  // namespace hardware::mali_midgard::draw
