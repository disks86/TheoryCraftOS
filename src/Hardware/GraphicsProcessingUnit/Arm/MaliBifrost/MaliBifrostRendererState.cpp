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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRendererState.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostVm.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostBackend.hpp"

namespace hardware::mali_bifrost {

namespace {

namespace bt = mali_isa::bifrost_target;
// The fields both layouts share sit at the same bits (v7 adds the message preloads): the v7 names serve both.
namespace rs = desc::v7::renderer_state;
static_assert(desc::v6::renderer_state::kPreload.bit == rs::kPreload.bit && desc::v6::renderer_state::kStencilBack.bit == rs::kStencilBack.bit &&
              desc::v6::renderer_state::kProperties.bit == rs::kProperties.bit && desc::v6::renderer_state::kMultisampleMisc.bit == rs::kMultisampleMisc.bit);
namespace sh = desc::common::shader;
namespace pre = desc::common::preload;
namespace msm = desc::common::multisample_misc;
namespace smm = desc::common::stencil_mask_misc;
namespace st = desc::common::stencil;
namespace dr = desc::common::draw;
namespace vp = desc::common::viewport;
namespace ub = desc::common::uniform_buffer;
namespace pk = desc::common::pixel_kill;
namespace ds = desc::common::depth_source;
namespace sra = desc::v7::shader_register_allocation;

constexpr uint32_t kUniformCountMask = 0x7Fu << 15;     // Preload bits 21:15
constexpr uint32_t kWaitBitsMask = 3u << 30;             // v7 properties bits 31:30
constexpr uint32_t kFloat4 = 3, kFloat1 = 0;             // graphics::VertexFormat Float4, Float1

constexpr bool aligned(uint64_t value, uint64_t alignment) { return (value & (alignment - 1)) == 0; }
constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

bool valid_stencil(const StencilFace& f) { return f.compare <= 7 && f.fail <= 7 && f.depth_fail <= 7 && f.pass <= 7; }

// The stencil word of one face.
bool pack_stencil(ByteView word, const StencilFace& f) {
  return desc::pack(word, st::kReferenceValue, f.reference) && desc::pack(word, st::kMask, f.read_mask) && desc::pack(word, st::kCompareFunction, f.compare) &&
         desc::pack(word, st::kStencilFail, f.fail) && desc::pack(word, st::kDepthFail, f.depth_fail) && desc::pack(word, st::kDepthPass, f.pass);
}

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}

// The properties word (v6 or v7 layout).
bool pack_properties(ByteView word, const RendererStateRequest& r, const FragmentRules& rules) {
  const ShaderProgram* program = r.program;
  const bool fragment = r.stage == ProgramStage::Fragment;
  if (r.arch == 6) {
    namespace p = desc::v6::renderer_properties;
    bool ok = desc::pack(word, p::kUniformBufferCount, r.uniform_buffers);
    if (fragment)
      ok = ok && desc::pack(word, p::kDepthSource, rules.depth_source) && desc::pack(word, p::kShaderModifiesCoverage, rules.shader_modifies_coverage) &&
           desc::pack(word, p::kAllowForwardPixelToKill, rules.allow_forward_pixel_to_kill) &&
           desc::pack(word, p::kAllowForwardPixelToBeKilled, rules.allow_forward_pixel_to_be_killed) &&
           desc::pack(word, p::kPixelKillOperation, rules.pixel_kill) && desc::pack(word, p::kZSUpdateOperation, rules.zs_update) &&
           desc::pack(word, p::kPointSpriteCoordOriginMaxY, r.point_sprite_origin_max_y);
    return ok;
  }
  namespace p = desc::v7::renderer_properties;
  const uint32_t allocation = program && program->registers_32 ? sra::k32PerThread : sra::k64PerThread;
  const uint32_t waits = program ? program->wait_bits : 0;
  bool ok = desc::pack(word, p::kUniformBufferCount, r.uniform_buffers) && desc::pack(word, p::kShaderRegisterAllocation, allocation) &&
            desc::pack(word, p::kShaderWaitDependency6, (waits >> 30) & 1) && desc::pack(word, p::kShaderWaitDependency7, (waits >> 31) & 1);
  if (fragment)
    ok = ok && desc::pack(word, p::kDepthSource, rules.depth_source) && desc::pack(word, p::kShaderModifiesCoverage, rules.shader_modifies_coverage) &&
         desc::pack(word, p::kAllowForwardPixelToKill, rules.allow_forward_pixel_to_kill) &&
         desc::pack(word, p::kAllowForwardPixelToBeKilled, rules.allow_forward_pixel_to_be_killed) &&
         desc::pack(word, p::kPixelKillOperation, rules.pixel_kill) && desc::pack(word, p::kZSUpdateOperation, rules.zs_update) &&
         desc::pack(word, p::kPointSpriteCoordOriginMaxY, r.point_sprite_origin_max_y);
  return ok;
}

}  // namespace

bool ShaderProgram::discards() const { return (flags & bt::kFlagDiscards) != 0; }
bool ShaderProgram::writes_depth() const { return (flags & bt::kFlagWritesDepth) != 0; }
bool ShaderProgram::blends() const { return (flags & bt::kFlagBlend) != 0; }
bool ShaderProgram::writes_point_size() const { return (flags & bt::kFlagPointSize) != 0; }

const char* program_error_name(ProgramError error) {
  switch (error) {
    case ProgramError::None: return "none";
    case ProgramError::WrongStage: return "wrong stage";
    case ProgramError::WrongGpu: return "compiled for another GPU";
    case ProgramError::BadMetadata: return "bad metadata";
    case ProgramError::BadPlacement: return "bad placement";
  }
  return "?";
}

ProgramError program_from_metadata(uint32_t gpu_id, const gpu::ShaderMetadata& md, uint64_t code_va, ShaderProgram* out) {
  ShaderProgram p;
  if (md.stage == gpu::ShaderBackendStage::Vertex) {
    p.stage = ProgramStage::Vertex;
  } else if (md.stage == gpu::ShaderBackendStage::Fragment) {
    p.stage = ProgramStage::Fragment;
  } else [[unlikely]] {
    return ProgramError::WrongStage;
  }
  // The product (GPU_ID[31:16]) and the architecture the instruction tables were chosen for.
  const uint32_t arch = gpu_id >> 28;
  if ((md.target[bt::kGpuId] >> 16) != (gpu_id >> 16) || (md.target[bt::kArchitecture] >> 4) != arch || (arch != 6 && arch != 7)) [[unlikely]]
    return ProgramError::WrongGpu;
  p.arch = arch;
  p.preload = md.target[bt::kPreloadBits];
  p.fau_slots = md.target[bt::kFauSlots];
  p.flags = md.target[bt::kFlags];
  p.wait_bits = md.target[bt::kRendererStateWaitBits];
  p.registers_32 = (p.flags & bt::kFlag32Registers) != 0;
  p.varying_records = md.target[bt::kVaryingRecords];
  p.attribute_count = md.target[bt::kAttributeCount];
  p.attributes_used = md.attributes_used;
  p.samplers_used = md.samplers_used;
  const bool bad = (p.preload & ~((1u << 15) - 1)) != 0 || p.fau_slots > kMaxFauSlots || (p.wait_bits & ~kWaitBitsMask) != 0 ||
                   (arch == 6 && (p.wait_bits != 0 || p.registers_32)) || p.varying_records > kVaryingRecordCount ||
                   p.attribute_count > mali_isa::bifrost_link::kMaxAttributes || (p.attributes_used >> mali_isa::bifrost_link::kMaxAttributes) != 0 ||
                   md.uniform_count > uint64_t{p.fau_slots} * 2 || md.code_alignment == 0 || (md.code_alignment & (md.code_alignment - 1)) != 0;
  if (bad) [[unlikely]] return ProgramError::BadMetadata;
  const uint32_t alignment = md.code_alignment > kShaderCodeAlignment ? md.code_alignment : kShaderCodeAlignment;
  if (code_va == 0 || !aligned(code_va, alignment) || md.code_bytes == 0 || !exec_placement_ok(code_va, md.code_bytes)) [[unlikely]]
    return ProgramError::BadPlacement;
  p.code_va = code_va;
  p.code_bytes = md.code_bytes;
  *out = p;
  return ProgramError::None;
}

bool pack_push_uniforms(ArrayView<const gpu::ShaderUniform> uniforms, uint32_t fau_slots, ConstByteView constants, ByteView out) {
  const uint64_t bytes = uint64_t{fau_slots} * 8;
  if (out.size() < bytes || uniforms.size() > uint64_t{fau_slots} * 2) [[unlikely]] return false;
  ByteView area = out.first(bytes);
  area.fill(0);
  for (uint64_t i = 0; i < uniforms.size(); ++i) {
    const gpu::ShaderUniform& u = uniforms[i];
    uint32_t word = 0;
    if (u.kind == gpu::ShaderUniform::Kind::Literal) {
      word = u.bits;
    } else if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      if (u.component > 3) [[unlikely]] return false;
      const uint64_t at = uint64_t{u.index} * 16 + uint64_t{u.component} * 4;
      word = at <= constants.size() && constants.size() - at >= 4 ? load32(constants, at) : 0;   // rows past the block read 0
    } else [[unlikely]] {
      return false;
    }
    for (uint32_t k = 0; k < 4; ++k) area[i * 4 + k] = static_cast<uint8_t>(word >> (8 * k));
  }
  return true;
}

const char* state_error_name(StateError error) {
  switch (error) {
    case StateError::None: return "none";
    case StateError::BadRequest: return "bad request";
    case StateError::NeedsBlendShader: return "needs a blend shader";
    case StateError::BadBlend: return "bad blend";
    case StateError::ShortOutput: return "short output";
  }
  return "?";
}

FragmentRules fragment_rules(const RendererStateRequest& r) {
  FragmentRules rules;
  const ShaderProgram* program = r.program;
  if (!program) {
    // Section 11 "Renderer state notes": no fragment shader.
    rules.shader_modifies_coverage = true;
    rules.allow_forward_pixel_to_kill = rules.allow_forward_pixel_to_be_killed = true;
    rules.zs_update = pk::kForceEarly;
    rules.pixel_kill = pk::kForceEarly;
    rules.depth_source = ds::kFixedFunction;
    return rules;
  }
  // A program that can drop or move fragments after the depth test would have run (discard, its own depth, alpha-to-coverage) needs the late test and
  // late update; everything else is tested early. Forward pixel kill: a fragment may kill those under it only when it is opaque and tested early (every
  // target written whole, none reading the destination); it may be killed when nothing it does outlives it (no depth of its own).
  const bool late = program->discards() || program->writes_depth() || r.alpha_to_coverage;
  bool opaque = true;
  for (const BlendTarget& t : r.targets) {
    if (!t.format) continue;
    opaque = opaque && !blend_reads_destination(t) && (t.state.write_mask & 0xF) == 0xF;
  }
  rules.pixel_kill = late ? pk::kForceLate : pk::kStrongEarly;
  rules.zs_update = late ? pk::kForceLate : pk::kStrongEarly;
  rules.shader_modifies_coverage = program->discards() || r.alpha_to_coverage;
  rules.allow_forward_pixel_to_kill = !late && opaque;
  rules.allow_forward_pixel_to_be_killed = !program->writes_depth();
  rules.depth_source = program->writes_depth() ? ds::kShader : ds::kFixedFunction;
  return rules;
}

bool write_shader_descriptor(ByteView out, uint64_t code_va, uint32_t samplers, uint32_t textures, uint32_t attributes, uint32_t varyings) {
  if (out.size() < sh::kSize || samplers > 0xFFFF || textures > 0xFFFF || attributes > 0xFFFF || varyings > 0xFFFF) [[unlikely]] return false;
  uint8_t staging[sh::kSize] = {};
  ByteView s(staging, sh::kSize);
  const bool ok = desc::pack(s, sh::kShader, code_va) && desc::pack(s, sh::kSamplerCount, samplers) && desc::pack(s, sh::kTextureCount, textures) &&
                  desc::pack(s, sh::kAttributeCount, attributes) && desc::pack(s, sh::kVaryingCount, varyings);
  return ok && out.first(sh::kSize).copy_from(ConstByteView(staging, sh::kSize));
}

StateError write_renderer_state(ByteView out, const RendererStateRequest& r) {
  const bool fragment = r.stage == ProgramStage::Fragment;
  const ShaderProgram* program = r.program;
  const bool bad = (r.arch != 6 && r.arch != 7) || (!fragment && !program) || (program && (program->stage != r.stage || program->arch != r.arch)) ||
                   r.uniform_buffers > 0xFF || r.targets.size() > 8 || (!fragment && !r.targets.empty()) ||
                   !valid_stencil(r.depth_stencil.front) || !valid_stencil(r.depth_stencil.back) || r.depth_stencil.depth_function > 7 ||
                   !(r.samples == 1 || r.samples == 4 || r.samples == 8 || r.samples == 16) || (program && program->fau_slots > kUniformCountLimit);
  if (bad) [[unlikely]] return StateError::BadRequest;
  const uint64_t bytes = renderer_state_bytes(static_cast<uint32_t>(r.targets.size()));
  if (out.size() < bytes) [[unlikely]] return StateError::ShortOutput;
  for (uint64_t i = 0; i < r.targets.size(); ++i)
    if (r.targets[i].rt_index != i) [[unlikely]] return StateError::BadRequest;

  uint8_t staging[kRendererStateBytes] = {};
  ByteView s(staging, kRendererStateBytes);
  if (!write_shader_descriptor(s, program ? program->code_va : 0, r.samplers, r.textures, r.attributes, r.varyings)) [[unlikely]]
    return StateError::BadRequest;
  const FragmentRules rules = fragment ? fragment_rules(r) : FragmentRules();
  uint8_t word[4] = {};
  ByteView w(word, 4);
  auto put = [&](const desc::DescField& field) -> bool {
    const bool ok = desc::pack(s, field, load32(ConstByteView(word, 4), 0));
    w.fill(0);
    return ok;
  };
  bool ok = pack_properties(w, r, rules) && put(rs::kProperties);
  if (fragment) {
    const DepthStencilState& d = r.depth_stencil;
    ok = ok && desc::pack(s, rs::kDepthUnits, r.bias.units_bits) && desc::pack(s, rs::kDepthFactor, r.bias.factor_bits) &&
         desc::pack(s, rs::kDepthBiasClamp, r.bias.clamp_bits);
    // Multisample and depth: without a depth test it always passes and nothing is written.
    ok = ok && desc::pack(w, msm::kSampleMask, r.sample_mask) && desc::pack(w, msm::kMultisampleEnable, r.samples > 1) &&
         desc::pack(w, msm::kDepthFunction, d.depth_test ? d.depth_function : desc::common::func::kAlways) &&
         desc::pack(w, msm::kDepthWriteMask, d.depth_test && d.depth_write) && desc::pack(w, msm::kFixedFunctionNearDiscard, d.clip_near) &&
         desc::pack(w, msm::kFixedFunctionFarDiscard, d.clip_far) && desc::pack(w, msm::kOverdrawAlpha0, !program) &&
         desc::pack(w, msm::kOverdrawAlpha1, !program) && put(rs::kMultisampleMisc);
    ok = ok && desc::pack(w, smm::kStencilMaskFront, d.stencil ? d.front.write_mask : 0) &&
         desc::pack(w, smm::kStencilMaskBack, d.stencil ? d.back.write_mask : 0) && desc::pack(w, smm::kStencilEnable, d.stencil) &&
         desc::pack(w, smm::kAlphaToCoverage, r.alpha_to_coverage) && desc::pack(w, smm::kAlphaTestCompareFunction, desc::common::func::kAlways) &&
         desc::pack(w, smm::kFrontFacingDepthBias, r.bias.front) && desc::pack(w, smm::kBackFacingDepthBias, r.bias.back) && put(rs::kStencilMaskMisc);
    ok = ok && pack_stencil(w, d.front) && put(rs::kStencilFront) && pack_stencil(w, d.back) && put(rs::kStencilBack);
  }
  if (program) {
    ok = ok && desc::pack(s, rs::kPreload, (program->preload & ~kUniformCountMask) | program->fau_slots << 15);
  }
  if (!ok) [[unlikely]] return StateError::BadRequest;

  // The blend descriptors after it, one per target.
  ByteView all = out.first(bytes);
  all.fill(0);
  for (uint64_t i = 0; i < r.targets.size(); ++i) {
    const BlendMode mode = write_blend(r.arch, all.subview(kRendererStateBytes + i * kBlendBytes, kBlendBytes), r.targets[i]);
    if (mode == BlendMode::NeedsShader) [[unlikely]] {
      all.fill(0);
      return StateError::NeedsBlendShader;
    }
    if (mode == BlendMode::Invalid) [[unlikely]] {
      all.fill(0);
      return StateError::BadBlend;
    }
  }
  return all.first(kRendererStateBytes).copy_from(ConstByteView(staging, kRendererStateBytes)) ? StateError::None : StateError::ShortOutput;
}

bool write_draw(ByteView out, const DrawFields& f) {
  if (out.size() < dr::kSize) [[unlikely]] return false;
  const bool bad = f.state == 0 || !aligned(f.state, rs::kAlign) || f.thread_storage == 0 || !aligned(f.thread_storage, 64) ||
                   !aligned(f.textures, 32) || !aligned(f.samplers, 32) || !aligned(f.attribute_buffers, 16) || !aligned(f.varying_buffers, 16) ||
                   !aligned(f.attributes, 8) || !aligned(f.varyings, 8) || !aligned(f.uniform_buffers, 8) || !aligned(f.push_uniforms, 8) ||
                   !aligned(f.position, 16) || !aligned(f.viewport, vp::kAlign) || f.flat_shading_vertex > 1;
  if (bad) [[unlikely]] return false;
  uint32_t padded = 0;
  if (!desc::encode_padded(f.instance_size, &padded)) [[unlikely]] return false;
  uint8_t staging[dr::kSize] = {};
  ByteView d(staging, dr::kSize);
  const bool ok = desc::pack(d, dr::kFourComponentsPerVertex, 1) && desc::pack(d, dr::kDrawDescriptorIs64b, 1) &&
                  desc::pack(d, dr::kFrontFaceCCW, f.front_ccw) && desc::pack(d, dr::kCullFrontFace, f.cull_front) &&
                  desc::pack(d, dr::kCullBackFace, f.cull_back) && desc::pack(d, dr::kFlatShadingVertex, f.flat_shading_vertex) &&
                  desc::pack(d, dr::kInstanceSize, f.instance_size) && desc::pack(d, dr::kInstancePrimitiveSize, 1) &&
                  desc::pack(d, dr::kOffsetStart, static_cast<uint32_t>(f.offset_start)) && desc::pack(d, dr::kPosition, f.position) &&
                  desc::pack(d, dr::kUniformBuffers, f.uniform_buffers) && desc::pack(d, dr::kTextures, f.textures) &&
                  desc::pack(d, dr::kSamplers, f.samplers) && desc::pack(d, dr::kPushUniforms, f.push_uniforms) && desc::pack(d, dr::kState, f.state) &&
                  desc::pack(d, dr::kAttributeBuffers, f.attribute_buffers) && desc::pack(d, dr::kAttributes, f.attributes) &&
                  desc::pack(d, dr::kVaryingBuffers, f.varying_buffers) && desc::pack(d, dr::kVaryings, f.varyings) &&
                  desc::pack(d, dr::kViewport, f.viewport) && desc::pack(d, dr::kThreadStorage, f.thread_storage);
  return ok && out.first(dr::kSize).copy_from(ConstByteView(staging, dr::kSize));
}

uint32_t float_bits_of(uint32_t value) {
  if (value == 0) return 0;
  const uint32_t e = 31u - static_cast<uint32_t>(__builtin_clz(value));
  const uint32_t mantissa = e <= 23 ? (value << (23 - e)) & 0x7FFFFFu : (value >> (e - 23)) & 0x7FFFFFu;
  return (127u + e) << 23 | mantissa;
}

bool write_viewport(ByteView out, const ViewportFields& f) {
  if (out.size() < vp::kSize || f.scissor_max_x > 0xFFFF || f.scissor_max_y > 0xFFFF || f.scissor_min_x > f.scissor_max_x ||
      f.scissor_min_y > f.scissor_max_y) [[unlikely]]
    return false;
  uint8_t staging[vp::kSize] = {};
  ByteView v(staging, vp::kSize);
  const bool ok = desc::pack(v, vp::kMinimumX, f.min_x_bits) && desc::pack(v, vp::kMinimumY, f.min_y_bits) && desc::pack(v, vp::kMaximumX, f.max_x_bits) &&
                  desc::pack(v, vp::kMaximumY, f.max_y_bits) && desc::pack(v, vp::kMinimumZ, f.min_z_bits) && desc::pack(v, vp::kMaximumZ, f.max_z_bits) &&
                  desc::pack(v, vp::kScissorMinimumX, f.scissor_min_x) && desc::pack(v, vp::kScissorMinimumY, f.scissor_min_y) &&
                  desc::pack(v, vp::kScissorMaximumX, f.scissor_max_x) && desc::pack(v, vp::kScissorMaximumY, f.scissor_max_y);
  return ok && out.first(vp::kSize).copy_from(ConstByteView(staging, vp::kSize));
}

bool write_uniform_buffer(ByteView out, uint64_t va, uint64_t bytes) {
  const uint64_t entries = (bytes + 15) / 16;
  if (out.size() < ub::kSize || va == 0 || !aligned(va, 16) || entries == 0 || entries > 4096 || bytes > UINT64_MAX - 15) [[unlikely]] return false;
  uint8_t staging[ub::kSize] = {};
  ByteView u(staging, ub::kSize);
  const bool ok = desc::pack(u, ub::kEntries, entries) && desc::pack(u, ub::kPointer, va);
  return ok && out.first(ub::kSize).copy_from(ConstByteView(staging, ub::kSize));
}

bool plan_varyings(uint32_t records, bool point_size, uint32_t vertices, VaryingLayout* out) {
  if (vertices == 0 || records > kVaryingRecordCount) [[unlikely]] return false;
  VaryingLayout l;
  const uint32_t used = records == 0 ? 1 : records;   // the position is always written
  l.linked = (used < kPointSizeVaryingRecord ? used : kPointSizeVaryingRecord) - 1;
  l.records = point_size ? kVaryingRecordCount : used;
  l.point_size = point_size;
  l.vertices = vertices;
  l.linked_stride = 16 * l.linked;
  l.buffer_count = l.records + 1;   // one plain record per attribute record, then the terminator
  l.position_offset = 0;
  uint64_t at = align_up(uint64_t{16} * vertices, kVaryingBufferAlignment);
  l.linked_offset = at;
  at = align_up(at + uint64_t{l.linked_stride} * vertices, kVaryingBufferAlignment);
  l.point_size_offset = at;
  if (point_size) at = align_up(at + uint64_t{4} * vertices, kVaryingBufferAlignment);
  l.bytes = at;
  // Every buffer's size must fit the 32-bit Size field.
  if (uint64_t{l.linked_stride} * vertices > UINT32_MAX || uint64_t{16} * vertices > UINT32_MAX || l.bytes > UINT32_MAX) [[unlikely]] return false;
  *out = l;
  return true;
}

AttributeError write_varyings(uint32_t arch, const VaryingLayout& l, uint64_t memory_va, ByteView buffer_records, ByteView attribute_records) {
  if (l.records == 0 || l.records > kVaryingRecordCount || l.vertices == 0 || !aligned(memory_va, kVaryingBufferAlignment) || memory_va == 0 ||
      l.linked + 1 > l.records || (l.point_size && l.records != kVaryingRecordCount)) [[unlikely]]
    return AttributeError::BadBuffer;
  if (uint64_t{l.linked_stride} != uint64_t{16} * l.linked || uint64_t{16} * l.vertices > UINT32_MAX ||
      uint64_t{l.linked_stride} * l.vertices > UINT32_MAX) [[unlikely]]
    return AttributeError::BadBuffer;
  uint32_t float4 = 0, float1 = 0;
  if (!vertex_format_word(arch, kFloat4, &float4) || !vertex_format_word(arch, kFloat1, &float1)) [[unlikely]] return AttributeError::BadImage;
  VertexBufferBinding buffers[3];
  buffers[0] = {memory_va + l.position_offset, 16 * l.vertices, 16};
  buffers[1] = {memory_va + l.linked_offset, l.linked_stride * l.vertices, l.linked_stride};
  buffers[2] = {memory_va + l.point_size_offset, 4 * l.vertices, 4};
  AttributeInput inputs[kVaryingRecordCount];
  for (uint32_t r = 0; r < l.records; ++r) {
    AttributeInput& in = inputs[r];
    in.format_word = float4;
    if (r == 0) {
      in.buffer = 0;
    } else if (r <= l.linked) {
      in.buffer = 1;
      in.offset = 16 * (r - 1);
    } else if (r == kPointSizeVaryingRecord) {
      in.buffer = 2;
      in.format_word = float1;
    } else {
      // Between the linked records and the point size: neither program uses it (reads zero).
      in.bound = false;
      in.format_word = constant_zero_format_word(arch);
    }
  }
  AttributeCounts counts;
  return write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 3), ArrayView<const AttributeInput>(inputs, l.records), AttributeDraw{},
                                 buffer_records, attribute_records, &counts);
}

}  // namespace hardware::mali_bifrost
