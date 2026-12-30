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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Shaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4SurfaceState.hpp"

namespace hardware::intel_gen4 {

namespace e = intel_eu;
namespace st = intel_eu::shader_target;

e::ShaderBackendConfig gen4_shader_config(uint8_t fragment_simd, const e::Gen4FragmentState& state) {
  e::ShaderBackendConfig c;
  c.fragment_simd = fragment_simd;
  c.gen4_fragment = state;
  return c;
}

gpu::ShaderError compile_gen4_shader(allocators::IAllocator& allocator, Group group, const gpu::ShaderSource& source,
                                     const e::ShaderBackendConfig& config, gpu::ShaderBinary& out, uint32_t color_targets) {
  const e::IntelEuShaderBackend backend(allocator, eu_device(group), config);
  if (!backend.supports(source.stage)) [[unlikely]] {
    out.message = "the Gen4/5 back end compiles vertex and fragment programs only";
    return gpu::ShaderError::Unsupported;
  }
  if (color_targets == 0 || color_targets > kMaxRenderTargets) [[unlikely]] {
    out.message = "1 to 8 colour targets";
    return gpu::ShaderError::Unsupported;
  }
  gpu::ShaderOptions options;
  options.color_targets = color_targets;
  return backend.compile(source, options, out);
}

bool gen4_scratch_size(uint32_t bytes, uint32_t* out) {
  if (bytes == 0) {
    *out = 0;
    return true;
  }
  if (bytes > (1024u << 11)) [[unlikely]] return false;
  uint32_t size = 1024;
  while (size < bytes) size <<= 1;
  *out = size;
  return true;
}

namespace {
bool kernel_of(Group group, const gpu::ShaderMetadata& m, gpu::ShaderBackendStage stage) {
  return m.stage == stage && m.target[st::kGeneration] == static_cast<uint32_t>(eu_generation(group));
}
}  // namespace

bool apply_vertex_kernel(Group group, const gpu::ShaderMetadata& m, VsStateDesc& d) {
  if (!kernel_of(group, m, gpu::ShaderBackendStage::Vertex) || m.target[st::kDispatchSimd] != 4) [[unlikely]] return false;
  uint32_t scratch = 0;
  if (!gen4_scratch_size(m.target[st::kScratchBytes], &scratch)) [[unlikely]] return false;
  const uint32_t registers = m.target[st::kRegistersUsed];
  if (registers == 0 || registers > 128) [[unlikely]] return false;
  d.kernel.grf_registers = registers;
  d.kernel.scratch_bytes = scratch;
  d.dispatch_grf = m.target[st::kConstantStart];
  d.vertex_read_length = (m.target[st::kVertexElements] + 1u) / 2u;
  d.vertex_read_length = d.vertex_read_length ? d.vertex_read_length : 1u;   // the field cannot be 0 (one row is read regardless)
  d.constant_read_length = m.target[st::kConstantRegisters];
  d.sampler_count = 0;
  d.binding_table_entries = m.samplers_used ? m.target[st::kTextureBindingBase] + (32u - static_cast<uint32_t>(__builtin_clz(m.samplers_used))) : 0u;
  return true;
}

bool apply_pixel_kernel(Group group, const gpu::ShaderMetadata& m, uint32_t offset, WmStateDesc& d) {
  if (!kernel_of(group, m, gpu::ShaderBackendStage::Fragment) || (offset & 63u) != 0) [[unlikely]] return false;
  const uint32_t simd = m.target[st::kDispatchSimd];
  if (simd != 8 && simd != 16) [[unlikely]] return false;
  uint32_t scratch = 0;
  if (!gen4_scratch_size(m.target[st::kScratchBytes], &scratch)) [[unlikely]] return false;
  const uint32_t registers = m.target[st::kRegistersUsed];
  if (registers == 0 || registers > 128) [[unlikely]] return false;
  // 965 and G4X dispatch one width per state (11.10); Ironlake takes SIMD8 and SIMD16 together.
  if (gen_index(group) != GenIndex::Ironlake && (d.kernels.has_simd8 || d.kernels.has_simd16 || d.kernels.has_simd32)) [[unlikely]] return false;
  if ((simd == 8 && d.kernels.has_simd8) || (simd == 16 && d.kernels.has_simd16)) [[unlikely]] return false;
  if (simd == 8) {
    d.kernels.has_simd8 = true;
    d.kernels.offset8 = offset;
    d.kernels.grf8 = registers;
  } else {
    d.kernels.has_simd16 = true;
    d.kernels.offset16 = offset;
    d.kernels.grf16 = registers;
  }
  if (simd == 8 || !d.kernels.has_simd8) d.kernels.dispatch_grf = m.target[st::kConstantStart];
  d.scratch_bytes = scratch > d.scratch_bytes ? scratch : d.scratch_bytes;
  d.constant_read_length = m.target[st::kConstantRegisters];
  const uint32_t samplers = m.samplers_used ? 32u - static_cast<uint32_t>(__builtin_clz(m.samplers_used)) : 0u;
  d.sampler_count = 0;   // a prefetch hint only; the reference leaves it 0 (11.6, 11.10)
  // Binding table: the render targets (entry 0 at least: a kernel without colours writes it, 11.11.3) and the textures after them.
  d.binding_table_entries = samplers ? m.target[st::kTextureBindingBase] + samplers : 1u + (m.color_outputs ? 31u - static_cast<uint32_t>(__builtin_clz(m.color_outputs)) : 0u);
  d.writes_color = m.target[st::kRenderTargetMask] != 0;
  d.discards = m.target[st::kKills] != 0;
  d.writes_depth_computed = m.target[st::kComputedDepth] != 0;
  d.uses_source_depth = m.target[st::kSourceDepth] != 0;
  return true;
}

const char* link_status_name(LinkStatus s) {
  constexpr const char* kNames[] = {"ok", "not a vertex kernel", "not a pixel kernel", "too many varyings"};
  return kNames[static_cast<uint8_t>(s) < 4 ? static_cast<uint8_t>(s) : 0];
}

LinkStatus link_setup(const gpu::ShaderMetadata& vs, const gpu::ShaderMetadata& fs, SfPrimitiveClass primitive, SfKernelDesc& out) {
  if (vs.stage != gpu::ShaderBackendStage::Vertex) [[unlikely]] return LinkStatus::NotVertex;
  if (fs.stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] return LinkStatus::NotFragment;
  const uint32_t vue_slots = vs.target[st::kVueSlots] < 3 ? 3u : vs.target[st::kVueSlots];
  if (vue_slots > kSfMaxVueSlots) [[unlikely]] return LinkStatus::TooManyVaryings;
  SfKernelDesc d;
  d.primitive = primitive;
  d.vue_slots = vue_slots;
  uint32_t out_slots = 3;
  for (uint32_t i = 0; i < fs.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fs.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation || in.location == 0) continue;   // not a setup input, or the position
    const uint32_t slot = 2u + in.location;
    if (slot >= kSfMaxVueSlots) [[unlikely]] return LinkStatus::TooManyVaryings;
    uint32_t source = vue_slots > 3 ? 3u : 2u;   // an input no output writes is undefined: any value will do
    for (uint32_t o = 0; o < vs.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
      const gpu::ShaderLink& v = vs.outputs[o];
      if (v.location != gpu::ShaderLink::kNoLocation && v.semantic == in.semantic && v.semantic_index == in.semantic_index) source = v.location;
    }
    if (source >= vue_slots) [[unlikely]] return LinkStatus::TooManyVaryings;
    // No varying in the VUE at all (source 2): the slot keeps source 0, which past the VUE the setup kernel fills with zero.
    d.source[slot] = source == 2 ? 0 : static_cast<uint8_t>(source);
    d.slots[slot] = in.flat ? SfInterpolation::Flat : SfInterpolation::Perspective;
    out_slots = slot + 1 > out_slots ? slot + 1 : out_slots;
  }
  d.output_slots = out_slots;   // slots no input reads keep source 0: their own VUE slot, or zero past the VUE
  out = d;
  return LinkStatus::Ok;
}

}  // namespace hardware::intel_gen4
