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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Shaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"

namespace hardware::intel_gen6 {

namespace st = intel_eu::shader_target;
using gcn::TgsiSemantic;

namespace {

constexpr uint32_t kVueSlotsPerUnit = kUrbUnitBytes / 16;   // 8 vec4 slots per 128-byte unit
constexpr uint32_t kMaxScratch = 2u << 20;

// The count of a bit set's range: highest set bit + 1 (0 for none).
constexpr uint32_t bit_span(uint32_t bits) { return bits == 0 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(bits)); }

}  // namespace

const char* gen6_link_error_name(Gen6LinkError error) {
  static constexpr const char* kNames[] = {"none", "not Gen6 kernels", "more than 16 pixel inputs", "the VUE exceeds five URB units",
                                           "a VUE slot beyond the kernel's VUE", "a scratch size the stage cannot take"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

uint32_t gen6_scratch_size(uint32_t bytes) {
  if (bytes == 0) return 0;
  if (bytes > kMaxScratch) [[unlikely]] return 0xFFFFFFFFu;
  uint32_t size = 1024;
  while (size < bytes) size <<= 1;   // at most 11 steps: bytes <= 2 MiB
  return size;
}

gpu::ShaderError compile_gen6_shader(allocators::IAllocator& allocator, const gpu::ShaderSource& source, gpu::ShaderBinary& out,
                                     uint32_t color_targets) {
  if (color_targets == 0 || color_targets > 8) [[unlikely]] return gpu::ShaderError::Unsupported;
  intel_eu::ShaderBackendConfig config;
  config.fragment_simd = kGen6FragmentSimd;
  const intel_eu::IntelEuShaderBackend backend(allocator, intel_eu::default_device_traits(intel_eu::Generation::Gen6), config);
  gpu::ShaderOptions options;
  options.color_targets = color_targets;
  return backend.compile(source, options, out);
}

Gen6LinkError link_gen6_kernels(const gpu::ShaderMetadata& vertex, const gpu::ShaderMetadata& fragment, Gen6Link* out) {
  const uint32_t* vt = vertex.target;
  const uint32_t* ft = fragment.target;
  const uint32_t gen6 = static_cast<uint32_t>(intel_eu::Generation::Gen6);
  if (vertex.stage != gpu::ShaderBackendStage::Vertex || fragment.stage != gpu::ShaderBackendStage::Fragment || vt[st::kGeneration] != gen6 ||
      ft[st::kGeneration] != gen6 || vt[st::kDispatchSimd] != 4 || ft[st::kDispatchSimd] != kGen6FragmentSimd) [[unlikely]]
    return Gen6LinkError::NotGen6;
  Gen6Link link;
  // --- the vertex kernel (11.4 3DSTATE_VS, 11.5).
  Gen6VertexKernel& v = link.vs;
  v.constant_registers = vt[st::kConstantRegisters];
  v.urb_grf_start = vt[st::kInputStart];
  v.elements = vt[st::kVertexElements];
  v.sgv_element = vt[st::kSgvElement];
  v.vertex_id_component = vt[st::kVertexIdComponent];
  v.instance_id_component = vt[st::kInstanceIdComponent];
  v.vue_slots = vt[st::kVueSlots];
  v.samplers = bit_span(vertex.samplers_used);
  // One register per element (two vertices of one element each), two slots per read-length unit; at least one unit.
  v.urb_read_length = v.elements == 0 ? 1u : (v.elements + 1u) / 2u;
  // The fetcher writes the vertex into the entry the kernel then writes its VUE into (assumption, status file): the larger of the two.
  const uint32_t slots = v.elements > v.vue_slots ? v.elements : v.vue_slots;
  v.entry_units = (slots + kVueSlotsPerUnit - 1u) / kVueSlotsPerUnit;
  v.entry_units = v.entry_units == 0 ? 1u : v.entry_units;
  if (v.entry_units > kUrbMaxEntrySize) [[unlikely]] return Gen6LinkError::VueTooLarge;
  v.scratch_bytes = gen6_scratch_size(vt[st::kScratchBytes]);
  if (v.scratch_bytes == 0xFFFFFFFFu) [[unlikely]] return Gen6LinkError::Scratch;
  if (v.constant_registers != 0 && v.urb_grf_start != 1u + v.constant_registers) [[unlikely]] return Gen6LinkError::NotGen6;

  // --- the pixel kernel (11.4 3DSTATE_WM).
  const Gen6LinkError pixel = read_gen6_pixel_kernel(fragment, &link.ps);
  if (pixel != Gen6LinkError::None) [[unlikely]] return pixel;
  const Gen6PixelKernel& p = link.ps;

  // --- the SF inputs: setup input k is the fragment input whose location is k.
  link.input_count = p.setup_inputs;
  bool placed[16] = {};
  for (uint32_t i = 0; i < fragment.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fragment.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;   // POSITION, FACE, unused
    if (in.location >= p.setup_inputs) [[unlikely]] return Gen6LinkError::NotGen6;
    SfInput& s = link.inputs[in.location];
    s = SfInput{};
    s.flat = in.flat;
    s.source = SfInput::Source::Missing;   // 11.4: an input the vertex pipeline does not produce is overridden
    for (uint32_t o = 0; o < vertex.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
      const gpu::ShaderLink& vo = vertex.outputs[o];
      if (vo.location == gpu::ShaderLink::kNoLocation || vo.semantic != in.semantic || vo.semantic_index != in.semantic_index) continue;
      if (vo.location >= v.vue_slots) [[unlikely]] return Gen6LinkError::BadSlot;
      s.source = SfInput::Source::Vue;
      s.slot = vo.location;
      break;
    }
    placed[in.location] = true;
  }
  for (uint32_t k = 0; k < link.input_count; ++k)
    if (!placed[k]) [[unlikely]] return Gen6LinkError::NotGen6;
  if (!plan_sf_inputs(ArrayView<const SfInput>(link.inputs, link.input_count), &link.plan)) [[unlikely]] return Gen6LinkError::BadSlot;
  *out = link;
  return Gen6LinkError::None;
}

Gen6LinkError read_gen6_pixel_kernel(const gpu::ShaderMetadata& fragment, Gen6PixelKernel* out) {
  const uint32_t* ft = fragment.target;
  if (fragment.stage != gpu::ShaderBackendStage::Fragment || ft[st::kGeneration] != static_cast<uint32_t>(intel_eu::Generation::Gen6) ||
      ft[st::kDispatchSimd] != kGen6FragmentSimd) [[unlikely]]
    return Gen6LinkError::NotGen6;
  Gen6PixelKernel p;
  p.grf_start = ft[st::kConstantStart];
  p.constant_registers = ft[st::kConstantRegisters];
  p.setup_inputs = ft[st::kSetupInputs];
  p.barycentric_modes = ft[st::kBarycentricModes];
  p.source_depth = ft[st::kSourceDepth] != 0;
  p.source_w = ft[st::kSourceW] != 0;
  p.kills = ft[st::kKills] != 0;
  p.computed_depth = ft[st::kComputedDepth] != 0;
  p.render_target_mask = ft[st::kRenderTargetMask];
  p.texture_base = ft[st::kTextureBindingBase];
  p.samplers = bit_span(fragment.samplers_used);
  p.scratch_bytes = gen6_scratch_size(ft[st::kScratchBytes]);
  if (p.scratch_bytes == 0xFFFFFFFFu) [[unlikely]] return Gen6LinkError::Scratch;
  // The setup data follows the constants (the windower delivers them from the dispatch GRF start, 11.4).
  if (ft[st::kInputStart] != p.grf_start + p.constant_registers && p.setup_inputs != 0) [[unlikely]] return Gen6LinkError::NotGen6;
  if (p.setup_inputs > 16) [[unlikely]] return Gen6LinkError::TooManyInputs;

  *out = p;
  return Gen6LinkError::None;
}

}  // namespace hardware::intel_gen6
