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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmScratch.hpp"

namespace hardware::mali_valhall_jm::state {

namespace {

using formats::PixelFormat;
using detail::is_power_of_two;
using detail::log2_floor;
template <uint32_t Bytes>
using Scratch = detail::Scratch<Bytes>;

constexpr uint32_t kVertexPacketPositionBytes = 1024;   // 64 vertices x 16-byte positions at the start of a packet
constexpr uint32_t kPositionBytes = 16;
constexpr uint32_t kMaxStride16 = 0xFFFF;
constexpr uint32_t kMaxBlendTargets = 8;
constexpr uint32_t kMaxScissor = 0xFFFF;

// Draw modes the enumeration has (0 None excluded: a draw needs one).
constexpr bool valid_draw_mode(uint32_t mode) {
  return (mode >= desc::DrawMode::kPoints && mode <= desc::DrawMode::kLineLoop) ||
         (mode >= desc::DrawMode::kTriangles && mode <= desc::DrawMode::kQuads);
}
constexpr bool is_line_mode(uint32_t mode) { return mode >= desc::DrawMode::kLines && mode <= desc::DrawMode::kLineLoop; }

// Index bytes per index type (0 none).
constexpr uint32_t kIndexBytes[4] = {0, 1, 2, 4};

bool stencil_face_ok(const StencilFace& face) {
  return face.compare <= desc::Func::kAlways && face.fail <= desc::StencilOp::kDecrSat && face.depth_fail <= desc::StencilOp::kDecrSat &&
         face.depth_pass <= desc::StencilOp::kDecrSat;
}
constexpr bool face_writes(const StencilFace& face) {
  return face.write_mask != 0 &&
         (face.fail != desc::StencilOp::kKeep || face.depth_fail != desc::StencilOp::kKeep || face.depth_pass != desc::StencilOp::kKeep);
}

}  // namespace

// --- Attributes

Optional<NpotDivisor> npot_divisor(uint32_t divisor) {
  if (divisor == 0) [[unlikely]] return {};
  const uint32_t r = log2_floor(divisor);
  // f0 = 2^(32 + r) + d / 2 < 2^64 (r <= 31); fi = f0 / d lies in [2^31, 2^32] since 2^r <= d < 2^(r + 1).
  const uint64_t f0 = (uint64_t{1} << (32 + r)) + divisor / 2;
  const uint64_t fi = f0 / divisor;
  const uint64_t ff = f0 - fi * divisor;
  NpotDivisor out;
  out.d = static_cast<uint32_t>(fi - (uint64_t{1} << 31));
  out.r = r;
  out.e = ff > divisor / 2;
  return out;
}

StateError write_attribute(ByteView out, const AttributeDesc& attribute) {
  if (out.size() < kAttributeBytes) [[unlikely]] return StateError::NoSpace;
  const formats::FormatInfo& info = formats::info(attribute.format);
  if (attribute.format == PixelFormat::kNONE || (info.bindings & formats::kVertex) == 0 || info.kind != formats::Kind::Plain) [[unlikely]] {
    return StateError::BadArguments;
  }
  uint32_t type = desc::AttributeType::kN1d;
  uint32_t stride = attribute.stride;
  uint32_t divisor_r = 0, divisor_d = 0, divisor_e = 0;
  if (attribute.per_instance) {
    if (attribute.divisor == 0) {
      type = desc::AttributeType::kN1dPotDivisor;   // every instance reads element 0
      stride = 0;
    } else if (is_power_of_two(attribute.divisor)) {
      type = desc::AttributeType::kN1dPotDivisor;
      divisor_r = static_cast<uint32_t>(__builtin_ctz(attribute.divisor));
    } else {
      const Optional<NpotDivisor> npot = npot_divisor(attribute.divisor);
      if (!npot) [[unlikely]] return StateError::BadArguments;
      type = desc::AttributeType::kN1dNpotDivisor;
      divisor_r = npot->r;
      divisor_d = npot->d;
      divisor_e = npot->e ? 1 : 0;
    }
  }
  Scratch<kAttributeBytes> s;
  bool ok = s.put(desc::Attribute::kType, desc::DescriptorType::kAttribute);
  ok &= s.put(desc::Attribute::kAttributeType, type);
  ok &= s.put(desc::Attribute::kOffsetEnable, 1);
  ok &= s.put(desc::Attribute::kFormat, info.word);
  ok &= s.put(desc::Attribute::kTable, kTableAttributeBuffer);
  ok &= s.put(desc::Attribute::kFrequency, attribute.per_instance ? desc::AttributeFrequency::kInstance : desc::AttributeFrequency::kVertex);
  ok &= s.put(desc::Attribute::kDivisorR, divisor_r);
  ok &= s.put(desc::Attribute::kDivisorE, divisor_e);
  ok &= s.put(desc::Attribute::kOffset, static_cast<uint32_t>(attribute.offset));
  ok &= s.put(desc::Attribute::kBufferIndex, attribute.buffer_index);
  ok &= s.put(desc::Attribute::kStride, stride);
  ok &= s.put(desc::Attribute::kDivisorD, divisor_d);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

Optional<VertexAllocation> vertex_allocation(uint32_t varying_bytes) {
  VertexAllocation allocation;
  if (varying_bytes == 0) return allocation;
  if (varying_bytes > kMaxStride16 - kPositionBytes) [[unlikely]] return {};
  allocation.packet_stride = varying_bytes + kPositionBytes;
  allocation.attribute_stride = varying_bytes;
  return allocation;
}

StateError write_varying(ByteView out, PixelFormat format, uint32_t slot_offset, uint32_t varying_bytes) {
  if (out.size() < kAttributeBytes) [[unlikely]] return StateError::NoSpace;
  const formats::FormatInfo& info = formats::info(format);
  if (format == PixelFormat::kNONE || info.kind != formats::Kind::Plain || info.block_bytes == 0) [[unlikely]] return StateError::BadArguments;
  const Optional<VertexAllocation> allocation = vertex_allocation(varying_bytes);
  if (!allocation || varying_bytes == 0 || slot_offset > varying_bytes || info.block_bytes > varying_bytes - slot_offset) [[unlikely]] {
    return StateError::BadArguments;
  }
  Scratch<kAttributeBytes> s;
  bool ok = s.put(desc::Attribute::kType, desc::DescriptorType::kAttribute);
  ok &= s.put(desc::Attribute::kAttributeType, desc::AttributeType::kVertexPacket);
  ok &= s.put(desc::Attribute::kFormat, info.word);
  ok &= s.put(desc::Attribute::kTable, kTableVertexPacket);
  ok &= s.put(desc::Attribute::kFrequency, desc::AttributeFrequency::kVertex);
  ok &= s.put(desc::Attribute::kOffset, kVertexPacketPositionBytes + slot_offset);
  ok &= s.put(desc::Attribute::kBufferIndex, 0);
  ok &= s.put(desc::Attribute::kAttributeStride, allocation->attribute_stride);
  ok &= s.put(desc::Attribute::kPacketStride, allocation->packet_stride);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

// --- Depth/stencil

bool depth_stencil_always_passes(const DepthStencilState& state) {
  const bool depth = !state.depth_test || state.depth_function == desc::Func::kAlways;
  const bool stencil = !state.stencil_test || (state.front.compare == desc::Func::kAlways && state.back.compare == desc::Func::kAlways);
  return depth && stencil;
}

bool depth_stencil_writes(const DepthStencilState& state) {
  const bool depth = state.depth_test && state.depth_write;
  const bool stencil = state.stencil_test && (face_writes(state.front) || face_writes(state.back));
  return depth || stencil;
}

StateError write_depth_stencil(ByteView out, const DepthStencilState& state) {
  if (out.size() < kDepthStencilBytes) [[unlikely]] return StateError::NoSpace;
  if (state.depth_function > desc::Func::kAlways || !stencil_face_ok(state.front) || !stencil_face_ok(state.back)) [[unlikely]] {
    return StateError::BadArguments;
  }
  if (state.depth_clamp_mode != desc::DepthClampMode::kN01 && state.depth_clamp_mode != desc::DepthClampMode::kBounds) [[unlikely]] {
    return StateError::BadArguments;
  }
  // Without the stencil test every fragment passes and nothing is written; without the depth test the function is ALWAYS and depth is not written.
  const StencilFace off{};
  const StencilFace& front = state.stencil_test ? state.front : off;
  const StencilFace& back = state.stencil_test ? state.back : off;
  Scratch<kDepthStencilBytes> s;
  bool ok = s.put(desc::DepthStencil::kType, desc::DescriptorType::kDepthStencil);
  ok &= s.put(desc::DepthStencil::kFrontCompareFunction, front.compare);
  ok &= s.put(desc::DepthStencil::kFrontStencilFail, front.fail);
  ok &= s.put(desc::DepthStencil::kFrontDepthFail, front.depth_fail);
  ok &= s.put(desc::DepthStencil::kFrontDepthPass, front.depth_pass);
  ok &= s.put(desc::DepthStencil::kBackCompareFunction, back.compare);
  ok &= s.put(desc::DepthStencil::kBackStencilFail, back.fail);
  ok &= s.put(desc::DepthStencil::kBackDepthFail, back.depth_fail);
  ok &= s.put(desc::DepthStencil::kBackDepthPass, back.depth_pass);
  ok &= s.put(desc::DepthStencil::kStencilFromShader, state.shader_writes_stencil ? 1 : 0);
  ok &= s.put(desc::DepthStencil::kStencilTestEnable, state.stencil_test ? 1 : 0);
  ok &= s.put(desc::DepthStencil::kFrontWriteMask, state.stencil_test ? front.write_mask : 0);
  ok &= s.put(desc::DepthStencil::kBackWriteMask, state.stencil_test ? back.write_mask : 0);
  ok &= s.put(desc::DepthStencil::kFrontValueMask, front.value_mask);
  ok &= s.put(desc::DepthStencil::kBackValueMask, back.value_mask);
  ok &= s.put(desc::DepthStencil::kFrontReferenceValue, front.reference);
  ok &= s.put(desc::DepthStencil::kBackReferenceValue, back.reference);
  ok &= s.put(desc::DepthStencil::kDepthCullEnable, state.depth_test ? 1 : 0);
  ok &= s.put(desc::DepthStencil::kDepthClampMode, state.depth_clamp_mode);
  ok &= s.put(desc::DepthStencil::kDepthSource, state.shader_writes_depth ? desc::DepthSource::kShader : desc::DepthSource::kFixedFunction);
  ok &= s.put(desc::DepthStencil::kDepthWriteEnable, (state.depth_test && state.depth_write) ? 1 : 0);
  ok &= s.put(desc::DepthStencil::kDepthBiasEnable, state.depth_bias ? 1 : 0);
  ok &= s.put(desc::DepthStencil::kDepthFunction, state.depth_test ? state.depth_function : desc::Func::kAlways);
  ok &= s.put(desc::DepthStencil::kDepthUnits, state.depth_bias ? state.depth_units : 0);
  ok &= s.put(desc::DepthStencil::kDepthFactor, state.depth_bias ? state.depth_factor : 0);
  ok &= s.put(desc::DepthStencil::kDepthBiasClamp, state.depth_bias ? state.depth_bias_clamp : 0);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

// --- Pixel kill

PixelKill select_pixel_kill(const PixelKillInputs& inputs) {
  PixelKill out;
  const FragmentInfo& fs = inputs.fragment;
  if (!fs.present) return out;   // force early both ways, forward pixel kill both ways
  const bool writes_zs = fs.writes_depth || fs.writes_stencil;
  out.shader_modifies_coverage = fs.writes_sample_mask || fs.can_discard || inputs.alpha_to_coverage;
  const bool coverage_changes = fs.writes_sample_mask || fs.can_discard;
  if (fs.early_fragment_tests) {
    out.kill = desc::PixelKill::kForceEarly;
    out.update = desc::PixelKill::kForceEarly;
  } else {
    const uint32_t early = inputs.zs_always_passes ? desc::PixelKill::kWeakEarly : desc::PixelKill::kForceEarly;
    const bool late_update = writes_zs || inputs.alpha_to_coverage || (coverage_changes && (inputs.zs_writes || inputs.occlusion_query)) ||
                             fs.reads_zs_tile_buffer;
    const bool late_kill = writes_zs || fs.side_effects;
    out.update = late_update ? desc::PixelKill::kForceLate : early;
    out.kill = late_kill ? desc::PixelKill::kForceLate : early;
  }
  out.allow_forward_pixel_to_be_killed = !fs.side_effects;
  out.allow_forward_pixel_to_kill = inputs.blend_opaque && !out.shader_modifies_coverage && !writes_zs && !fs.side_effects &&
                                    !fs.reads_zs_tile_buffer && !fs.reads_colour_tile_buffer;
  return out;
}

// --- Draw record

StateError write_draw(ByteView out, const DrawDesc& draw) {
  if (out.size() < kDrawBytes) [[unlikely]] return StateError::NoSpace;
  const bool kill_ok = draw.kill.kill == desc::PixelKill::kForceEarly || draw.kill.kill == desc::PixelKill::kWeakEarly ||
                       draw.kill.kill == desc::PixelKill::kForceLate;
  const bool update_ok = draw.kill.update == desc::PixelKill::kForceEarly || draw.kill.update == desc::PixelKill::kWeakEarly ||
                         draw.kill.update == desc::PixelKill::kForceLate;
  if (!kill_ok || !update_ok || draw.blend_count > kMaxBlendTargets) [[unlikely]] return StateError::BadArguments;
  const bool occlusion_ok = draw.occlusion_mode == desc::OcclusionMode::kDisabled || draw.occlusion_mode == desc::OcclusionMode::kPredicate ||
                            draw.occlusion_mode == desc::OcclusionMode::kCounter;
  if (!occlusion_ok || (draw.occlusion_mode != desc::OcclusionMode::kDisabled && draw.occlusion == 0)) [[unlikely]] {
    return StateError::BadArguments;
  }
  if (draw.depth_stencil == 0 || (draw.blend_count != 0 && draw.blend == 0)) [[unlikely]] return StateError::BadArguments;
  if ((draw.depth_stencil & (desc::DepthStencil::kAlign - 1)) != 0 || (draw.blend & (desc::Blend::kAlign - 1)) != 0 ||
      (draw.occlusion & 7) != 0) [[unlikely]] {
    return StateError::Misaligned;
  }
  if (!draw.vertex_packet && (draw.vertex_array == 0 || (draw.vertex_array & 63) != 0)) [[unlikely]] return StateError::Misaligned;
  Scratch<kDrawBytes> s;
  constexpr uint32_t kFlags0 = 0, kFlags1 = 4, kVertexArray = 8;   // byte offsets of the embedded words
  bool ok = s.put_at(kFlags0, desc::DcdFlags0::kAllowForwardPixelToKill, draw.kill.allow_forward_pixel_to_kill ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kAllowForwardPixelToBeKilled, draw.kill.allow_forward_pixel_to_be_killed ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kPixelKillOperation, draw.kill.kill);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kZsUpdateOperation, draw.kill.update);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kAllowPrimitiveReorder, draw.allow_primitive_reorder ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kOverdrawAlpha0, draw.overdraw_alpha0 ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kOverdrawAlpha1, draw.overdraw_alpha1 ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kCleanFragmentWrite, draw.clean_fragment_write ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kPrimitiveBarrier, draw.primitive_barrier ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kEvaluatePerSample, draw.evaluate_per_sample ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kAlignedLineEnds, draw.aligned_line_ends ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kOcclusionQuery, draw.occlusion_mode);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kFrontFaceCcw, draw.front_face_ccw ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kCullFrontFace, draw.cull_front ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kCullBackFace, draw.cull_back ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kMultisampleEnable, draw.multisample ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kShaderModifiesCoverage, (draw.kill.shader_modifies_coverage || draw.alpha_to_coverage) ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kAlphaToCoverageInvert, draw.alpha_to_coverage_invert ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kAlphaToCoverage, draw.alpha_to_coverage ? 1 : 0);
  ok &= s.put_at(kFlags0, desc::DcdFlags0::kScissorToBoundingBox, draw.scissor_to_bounding_box ? 1 : 0);
  ok &= s.put_at(kFlags1, desc::DcdFlags1::kSampleMask, draw.sample_mask);
  ok &= s.put_at(kFlags1, desc::DcdFlags1::kRenderTargetMask, draw.render_target_mask);
  ok &= s.put_at(kVertexArray, desc::VertexArray::kPacket, draw.vertex_packet ? 1 : 0);
  if (!draw.vertex_packet) {
    ok &= s.put_at(kVertexArray, desc::VertexArray::kPointer, draw.vertex_array);
    ok &= s.put_at(kVertexArray, desc::VertexArray::kVertexPacketStride, draw.vertex_packet_stride);
    ok &= s.put_at(kVertexArray, desc::VertexArray::kVertexAttributeStride, draw.vertex_attribute_stride);
  }
  ok &= s.put(desc::Draw::kMinimumZ, draw.minimum_z);
  ok &= s.put(desc::Draw::kMaximumZ, draw.maximum_z);
  ok &= s.put(desc::Draw::kDepthStencil, draw.depth_stencil);
  ok &= s.put(desc::Draw::kBlendCount, draw.blend_count);
  ok &= s.put(desc::Draw::kBlend, draw.blend);
  ok &= s.put(desc::Draw::kOcclusion, draw.occlusion);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  if (draw.has_fragment_shader) {
    const uint32_t environment = desc::Draw::kShader.bit / 8;
    const StateError error = write_shader_environment(s.view().subview(environment, desc::ShaderEnvironment::kBytes), draw.fragment);
    if (error != StateError::None) [[unlikely]] return error;
  }
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

// --- Malloc vertex job

ChainError add_malloc_vertex_job(MaliValhallJmChainBuilder& chain, const MallocVertexJobDesc& job, const JobOptions& options,
                                 uint64_t* job_address) {
  namespace Layout = desc::MallocVertexJobLayout;
  if (!valid_draw_mode(job.draw_mode) || job.index_type > desc::IndexType::kUint32 || job.index_count == 0 || job.instance_count == 0)
      [[unlikely]] {
    return ChainError::BadArguments;
  }
  const uint32_t index_bytes = kIndexBytes[job.index_type];
  if (index_bytes != 0 && (job.indices == 0 || (job.indices & (index_bytes - 1)) != 0)) [[unlikely]] return ChainError::BadArguments;
  if (index_bytes == 0 && (job.indices != 0 || job.primitive_restart)) [[unlikely]] return ChainError::BadArguments;
  if (job.tiler == 0 || (job.tiler & (desc::TilerContext::kAlign - 1)) != 0) [[unlikely]] return ChainError::BadArguments;
  if (job.idvs_programs == 0 || (job.idvs_programs & (desc::ShaderProgram::kAlign - 1)) != 0 ||
      job.idvs_programs > ~uint64_t{0} - 3 * kShaderProgramBytes) [[unlikely]] {
    return ChainError::BadArguments;
  }
  if (job.scissor.min_x > job.scissor.max_x || job.scissor.min_y > job.scissor.max_y || job.scissor.max_x > kMaxScissor ||
      job.scissor.max_y > kMaxScissor) [[unlikely]] {
    return ChainError::BadArguments;
  }
  if (!job.varying_shader && job.varying_bytes != 0) [[unlikely]] return ChainError::BadArguments;
  const Optional<VertexAllocation> allocation = vertex_allocation(job.varying_shader ? job.varying_bytes : 0);
  if (!allocation) [[unlikely]] return ChainError::BadArguments;
  if (!job.draw.vertex_packet) [[unlikely]] return ChainError::BadArguments;   // an IDVS draw reads the vertex packet

  // The whole payload is built aside (the header is the chain's).
  constexpr uint32_t kPayloadBytes = Layout::kBytes - Layout::kHeaderBytes;
  constexpr uint32_t kBase = Layout::kHeaderBytes;   // payload offsets are record offsets minus the header
  Scratch<kPayloadBytes> s;
  const uint32_t primitive = Layout::kPrimitiveOffset - kBase;
  const bool points = job.draw_mode == desc::DrawMode::kPoints;
  bool ok = s.put_at(primitive, desc::Primitive::kDrawMode, job.draw_mode);
  ok &= s.put_at(primitive, desc::Primitive::kIndexType, job.index_type);
  ok &= s.put_at(primitive, desc::Primitive::kPointSizeArrayFormat,
                 job.writes_point_size ? desc::PointSizeArrayFormat::kFp16 : desc::PointSizeArrayFormat::kNone);
  ok &= s.put_at(primitive, desc::Primitive::kAllowRotatingPrimitives, (is_line_mode(job.draw_mode) || job.flat_shading) ? 0 : 1);
  ok &= s.put_at(primitive, desc::Primitive::kLowDepthCull, job.depth_clip ? 1 : 0);
  ok &= s.put_at(primitive, desc::Primitive::kHighDepthCull, job.depth_clip ? 1 : 0);
  ok &= s.put_at(primitive, desc::Primitive::kSecondaryShader, job.varying_shader ? 1 : 0);
  ok &= s.put_at(primitive, desc::Primitive::kPrimitiveRestart, job.primitive_restart ? 1 : 0);
  ok &= s.put_at(primitive, desc::Primitive::kBaseVertexOffset, static_cast<uint32_t>(job.base_vertex));
  ok &= s.put_at(primitive, desc::Primitive::kInstanceOffset, job.first_instance);
  ok &= s.put_at(primitive, desc::Primitive::kIndexCount, job.index_count);
  ok &= s.put_at(Layout::kInstanceCountOffset - kBase, desc::Count::kCount, job.instance_count);
  ok &= s.put_at(Layout::kAllocationOffset - kBase, desc::Allocation::kVertexPacketStride, allocation->packet_stride);
  ok &= s.put_at(Layout::kAllocationOffset - kBase, desc::Allocation::kVertexAttributeStride, allocation->attribute_stride);
  ok &= s.put_at(Layout::kTilerOffset - kBase, desc::TilerPointer::kAddress, job.tiler);
  ok &= s.put_at(Layout::kScissorOffset - kBase, desc::Scissor::kScissorMinimumX, job.scissor.min_x);
  ok &= s.put_at(Layout::kScissorOffset - kBase, desc::Scissor::kScissorMinimumY, job.scissor.min_y);
  ok &= s.put_at(Layout::kScissorOffset - kBase, desc::Scissor::kScissorMaximumX, job.scissor.max_x);
  ok &= s.put_at(Layout::kScissorOffset - kBase, desc::Scissor::kScissorMaximumY, job.scissor.max_y);
  // The size comes from the packet when the shader writes it; else the fixed point size or line width.
  ok &= s.put_at(Layout::kPrimitiveSizeOffset - kBase, desc::PrimitiveSize::kFixedSized, job.writes_point_size ? 0 : job.fixed_primitive_size);
  ok &= s.put_at(Layout::kIndicesOffset - kBase, desc::Indices::kAddress, job.indices);
  if (!ok) [[unlikely]] return ChainError::BadArguments;
  if (write_draw(s.view().subview(Layout::kDrawOffset - kBase, Layout::kDrawBytes), job.draw) != StateError::None) [[unlikely]] {
    return ChainError::BadArguments;
  }
  ShaderEnvironmentDesc position = job.vertex;
  position.shader = job.idvs_programs + (points ? 0 : kShaderProgramBytes);
  if (write_shader_environment(s.view().subview(Layout::kPositionOffset - kBase, Layout::kPositionBytes), position) != StateError::None) [[unlikely]] {
    return ChainError::BadArguments;
  }
  if (job.varying_shader) {
    ShaderEnvironmentDesc varying = job.vertex;
    varying.shader = job.idvs_programs + 2 * kShaderProgramBytes;
    if (write_shader_environment(s.view().subview(Layout::kVaryingOffset - kBase, Layout::kVaryingBytes), varying) != StateError::None)
        [[unlikely]] {
      return ChainError::BadArguments;
    }
  }
  ByteView payload;
  const ChainError error = chain.add(desc::JobType::kMallocVertex, kPayloadBytes, options, &payload, job_address);
  if (error != ChainError::None) [[unlikely]] return error;
  return s.commit(payload) ? ChainError::None : ChainError::NoSpace;
}

ChainError add_fullscreen_job(MaliValhallJmChainBuilder& chain, const FullscreenJobDesc& job, const JobOptions& options, uint64_t* job_address) {
  namespace Layout = desc::FullscreenJobLayout;
  if (!valid_draw_mode(job.draw_mode) || job.vertex_count == 0 || job.vertex_count > kFullscreenVertices) [[unlikely]] {
    return ChainError::BadArguments;
  }
  if (job.draw == 0 || (job.draw & (desc::Draw::kAlign - 1)) != 0) [[unlikely]] return ChainError::BadArguments;
  if (job.tiler == 0 || (job.tiler & (desc::TilerContext::kAlign - 1)) != 0) [[unlikely]] return ChainError::BadArguments;
  if (job.scissor.min_x > job.scissor.max_x || job.scissor.min_y > job.scissor.max_y || job.scissor.max_x > kMaxScissor ||
      job.scissor.max_y > kMaxScissor) [[unlikely]] {
    return ChainError::BadArguments;
  }
  constexpr uint32_t kPayloadBytes = Layout::kBytes - Layout::kHeaderBytes;
  constexpr uint32_t kBase = Layout::kHeaderBytes;
  Scratch<kPayloadBytes> s;
  const uint32_t primitive = Layout::kPrimitiveOffset - kBase;
  bool ok = s.put_at(primitive, desc::Primitive::kDrawMode, job.draw_mode);
  ok &= s.put_at(primitive, desc::Primitive::kIndexType, desc::IndexType::kNone);
  ok &= s.put_at(primitive, desc::Primitive::kLowDepthCull, job.depth_clip ? 1 : 0);
  ok &= s.put_at(primitive, desc::Primitive::kHighDepthCull, job.depth_clip ? 1 : 0);
  ok &= s.put_at(primitive, desc::Primitive::kScissorArrayEnable, 0);   // 11.5: the scissor array is disabled
  ok &= s.put_at(primitive, desc::Primitive::kIndexCount, job.vertex_count);
  ok &= s.put_at(Layout::kDcdOffset - kBase, desc::DcdPointer::kAddress, job.draw);
  ok &= s.put_at(Layout::kTilerOffset - kBase, desc::TilerPointer::kAddress, job.tiler);
  ok &= s.put_at(Layout::kScissorOffset - kBase, desc::Scissor::kScissorMinimumX, job.scissor.min_x);
  ok &= s.put_at(Layout::kScissorOffset - kBase, desc::Scissor::kScissorMinimumY, job.scissor.min_y);
  ok &= s.put_at(Layout::kScissorOffset - kBase, desc::Scissor::kScissorMaximumX, job.scissor.max_x);
  ok &= s.put_at(Layout::kScissorOffset - kBase, desc::Scissor::kScissorMaximumY, job.scissor.max_y);
  if (!ok) [[unlikely]] return ChainError::BadArguments;
  ByteView payload;
  const ChainError error = chain.add(desc::JobType::kFullscreen, kPayloadBytes, options, &payload, job_address);
  if (error != ChainError::None) [[unlikely]] return error;
  return s.commit(payload) ? ChainError::None : ChainError::NoSpace;
}

StateError write_fullscreen_vertices(ByteView out, ArrayView<const FullscreenVertex> vertices) {
  if (out.size() < kFullscreenVertexArrayBytes || vertices.size() > kFullscreenVertices) [[unlikely]] return StateError::BadArguments;
  ByteView array = out.first(kFullscreenVertexArrayBytes);
  array.fill(0);
  uint32_t index = 0;
  for (const FullscreenVertex& vertex : vertices) {
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t position = index * kPositionBytes + c * 4;
      const uint32_t texcoord = kFullscreenTexcoordOffset + index * kPositionBytes + c * 4;
      for (uint32_t b = 0; b < 4; ++b) {
        array[position + b] = static_cast<uint8_t>(vertex.position[c] >> (8 * b));
        array[texcoord + b] = static_cast<uint8_t>(vertex.texcoord[c] >> (8 * b));
      }
    }
    ++index;
  }
  return StateError::None;
}

}  // namespace hardware::mali_valhall_jm::state
