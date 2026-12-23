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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

using namespace reg;

constexpr uint32_t kSeparateStateInstructions = 256;   // VS_INST_MEM / PS_INST_MEM: 1024 words each
constexpr uint32_t kSharedStateInstructions = 1024;    // SH_INST_MEM: 4096 words
constexpr uint32_t kChunkWords = 1020;                 // the largest whole number of vec4s / instructions in one LOAD_STATE
constexpr uint32_t kPsInputUnk8 = 31;
constexpr uint32_t kShSpecialsUnknown = 0x7F7F0000;    // unknown bits the vendor driver sets (status file, gaps)
constexpr uint32_t kNoPointCoord = 0x7F;
constexpr uint32_t kPaAttributesColor = 0x200, kPaAttributesOther = 0x2F1;   // status file, gaps

bool refuse(VivGcCommandWriter& w) {
  w.fail();
  return false;
}

// Writes `words` to consecutive states from `offset`, in LOAD_STATEs of at most kChunkWords words.
void load_chunked(VivGcCommandWriter& w, uint32_t offset, ArrayView<const uint32_t> words) {
  for (uint64_t done = 0; done < words.size();) {
    const uint64_t left = words.size() - done;
    const uint64_t n = left < kChunkWords ? left : kChunkWords;
    w.load_states(offset + static_cast<uint32_t>(done) * 4, words.subview(done, n));
    done += n;
  }
}

// HALTI < 5 cores with a shared range select the unit that receives writes with SH_CONTROL.
constexpr bool steered(const VivGc3dCaps& caps) { return !caps.halti_at_least(5); }

uint32_t max_render_targets(const VivGc3dCaps& caps) { return caps.halti_at_least(2) ? 8 : caps.halti_at_least(0) ? 4 : 1; }

}  // namespace

const char* shader_placement_name(ShaderPlacement placement) {
  switch (placement) {
    case ShaderPlacement::SeparateStates: return "separate state memories";
    case ShaderPlacement::UnifiedStates: return "unified state memory";
    case ShaderPlacement::ICacheStates: return "instruction cache, code in states";
    case ShaderPlacement::ICacheMemory: return "instruction cache, code in memory";
    case ShaderPlacement::Halti5Memory: return "HALTI5 instruction cache";
  }
  return "unknown";
}

Optional<ShaderPlacement> choose_shader_placement(const VivGc3dCaps& caps, uint32_t vs_instructions, uint32_t ps_instructions) {
  if (vs_instructions == 0 || ps_instructions == 0) [[unlikely]] return {};
  if (caps.halti_at_least(5)) return ShaderPlacement::Halti5Memory;
  const uint64_t total = uint64_t{vs_instructions} + ps_instructions;
  if (caps.has(MesaFeature::InstructionCache)) {
    const uint64_t states = caps.instruction_count < kSharedStateInstructions ? caps.instruction_count : kSharedStateInstructions;
    return total <= states ? ShaderPlacement::ICacheStates : ShaderPlacement::ICacheMemory;
  }
  if (caps.instruction_count > kSeparateStateInstructions) {
    const uint64_t states = caps.instruction_count < kSharedStateInstructions ? caps.instruction_count : kSharedStateInstructions;
    if (total > states) [[unlikely]] return {};
    return ShaderPlacement::UnifiedStates;
  }
  if (vs_instructions > caps.instruction_count || ps_instructions > caps.instruction_count) [[unlikely]] return {};
  return ShaderPlacement::SeparateStates;
}

bool emit_shader_code(VivGcCommandWriter& w, const VivGc3dCaps& caps, ShaderPlacement placement, const VivGcShaderCode& vs,
                      const VivGcShaderCode& ps) {
  if (vs.words.empty() || ps.words.empty() || (vs.words.size() % kShaderInstructionWords) != 0 ||
      (ps.words.size() % kShaderInstructionWords) != 0) [[unlikely]] {
    return refuse(w);
  }
  const uint64_t vs_count = vs.words.size() / kShaderInstructionWords, ps_count = ps.words.size() / kShaderInstructionWords;
  if (vs_count > 0xFFFF || ps_count > 0xFFFF) [[unlikely]] return refuse(w);
  const uint32_t nvs = static_cast<uint32_t>(vs_count), nps = static_cast<uint32_t>(ps_count);
  const bool memory = placement == ShaderPlacement::ICacheMemory || placement == ShaderPlacement::Halti5Memory;
  if (memory && (vs.address == 0 || ps.address == 0 || (vs.address % kShaderCodeAlignment) != 0 ||
                 (ps.address % kShaderCodeAlignment) != 0)) [[unlikely]] {
    return refuse(w);
  }
  // The placement must be one this core has, and the code must fit it.
  const Optional<ShaderPlacement> fits = choose_shader_placement(caps, nvs, nps);
  const bool icache = caps.has(MesaFeature::InstructionCache) && !caps.halti_at_least(5);
  const bool allowed = fits.has_value() && (*fits == placement || (icache && placement == ShaderPlacement::ICacheMemory));
  if (!allowed) [[unlikely]] return refuse(w);

  switch (placement) {
    case ShaderPlacement::Halti5Memory:
      w.load_state(kVsNewrangeLow, 0);
      w.load_state(kVsHalti5RangeHigh, nvs);
      w.load_state(kVsInstAddr, vs.address);
      w.load_state(kShConfig, kShConfig_RtneRounding.mask());
      w.load_state(kShIcacheControl, kShIcacheControl_Enable.mask());
      w.load_state(kVsIcacheCount, nvs - 1);
      w.load_state(kPsNewrangeLow, 0);
      w.load_state(kPsHalti5RangeHigh, nps);
      w.load_state(kPsInstAddr, ps.address);
      w.load_state(kShConfig, kShConfig_RtneRounding.mask());
      w.load_state(kShIcacheControl, kShIcacheControl_Enable.mask());
      w.load_state(kPsIcacheCount, nps - 1);
      break;
    case ShaderPlacement::ICacheMemory:
      w.load_state(kVsNewrangeLow, 0);
      w.load_state(kVsNewrangeHigh, nvs - 1);
      w.load_state(kShIcacheControl, kShIcacheControl_Enable.mask() | kShIcacheControl_FlushVs.mask());
      w.load_state(kVsInstAddr, vs.address);
      w.load_state(kPsNewrangeLow, 0);
      w.load_state(kPsNewrangeHigh, nps - 1);
      w.load_state(kShIcacheControl, kShIcacheControl_Enable.mask() | kShIcacheControl_FlushPs.mask());
      w.load_state(kPsInstAddr, ps.address);
      break;
    case ShaderPlacement::ICacheStates:
      // Flushing both turns the cache off; the code then runs from the states.
      w.load_state(kShIcacheControl, kShIcacheControl_FlushPs.mask() | kShIcacheControl_FlushVs.mask());
      w.load_state(kVsNewrangeLow, 0);
      w.load_state(kVsNewrangeHigh, nvs - 1);
      w.load_state(kPsNewrangeLow, nvs);
      w.load_state(kPsNewrangeHigh, nvs + nps - 1);
      if (steered(caps)) w.load_state(kShControl, 0);
      load_chunked(w, kShInstMem.at(0), vs.words);
      if (steered(caps)) w.load_state(kShControl, kShControl_PsCode.mask());
      // The mirror at 0x8000 aliases 0xC000 upwards: the PS follows the VS in the shared memory.
      load_chunked(w, kShInstMemMirror.at(0) + 16 * nvs, ps.words);
      if (steered(caps)) w.load_state(kShControl, 0);
      break;
    case ShaderPlacement::UnifiedStates:
      w.load_state(kVsRange, kVsRange_Low.place(0) | kVsRange_High.place(nvs - 1));
      w.load_state(kPsRange, kPsRange_Low.place(nvs) | kPsRange_High.place(nvs + nps - 1));
      if (steered(caps)) w.load_state(kShControl, 0);
      load_chunked(w, kShInstMem.at(0), vs.words);
      if (steered(caps)) w.load_state(kShControl, kShControl_PsCode.mask());
      load_chunked(w, kShInstMem.at(0) + 16 * nvs, ps.words);
      if (steered(caps)) w.load_state(kShControl, 0);
      break;
    case ShaderPlacement::SeparateStates:
      load_chunked(w, kVsInstMem.at(0), vs.words);
      load_chunked(w, kPsInstMem.at(0), ps.words);
      break;
  }
  return w.ok();
}

bool emit_uniforms(VivGcCommandWriter& w, const VivGc3dCaps& caps, ArrayView<const uint32_t> vs_words, ArrayView<const uint32_t> ps_words) {
  if ((vs_words.size() % 4) != 0 || (ps_words.size() % 4) != 0) [[unlikely]] return refuse(w);
  const uint64_t vs_vec4 = vs_words.size() / 4, ps_vec4 = ps_words.size() / 4;
  if (vs_vec4 > caps.vs_uniforms || ps_vec4 > caps.ps_uniforms) [[unlikely]] return refuse(w);
  if (caps.halti_at_least(1)) {
    // One memory for both: the PS's vec4s follow the VS's.
    const Array1& memory_vs = caps.halti_at_least(5) ? kShHalti5UniformsMirror : kShUniforms;
    const Array1& memory_ps = caps.halti_at_least(5) ? kShHalti5Uniforms : kShUniforms;
    if (vs_vec4 + ps_vec4 > caps.num_constants || (vs_vec4 + ps_vec4) * 4 > kShUniforms.count) [[unlikely]] return refuse(w);
    const uint32_t vs_count = static_cast<uint32_t>(vs_vec4);
    w.load_state(kVsUniformBase, 0);
    w.load_state(kPsUniformBase, vs_count);
    if (steered(caps)) w.load_state(kShControl, 0);
    load_chunked(w, memory_vs.at(0), vs_words);
    if (steered(caps)) w.load_state(kShControl, kShControl_PsUniform.mask());
    if (!ps_words.empty()) load_chunked(w, memory_ps.at(0) + 16 * vs_count, ps_words);
    if (steered(caps)) w.load_state(kShControl, 0);
    return w.ok();
  }
  if (vs_words.size() > kVsUniforms.count || ps_words.size() > kPsUniforms.count) [[unlikely]] return refuse(w);
  load_chunked(w, kVsUniforms.at(0), vs_words);
  load_chunked(w, kPsUniforms.at(0), ps_words);
  return w.ok();
}

bool emit_shader_prefetch(VivGcCommandWriter& w, const VivGc3dCaps& caps) {
  if (!caps.halti_at_least(5)) return w.ok();
  w.load_state(kVsIcachePrefetch, 0);
  w.load_state(kPsIcachePrefetch, 0);
  w.semaphore_stall(cmd::Unit::Ra, cmd::Unit::Pe);
  return w.ok();
}

uint32_t halti5_vs_usc_budget(const VivGc3dCaps& caps) {
  const uint32_t usc = caps.usc_max_pages, l1 = caps.l1_cache_size;
  const uint32_t attrib = caps.has(MesaFeature::TessellationShaders) ? 42 : 8;
  const uint32_t needed = attrib < usc ? usc - attrib : 2;
  constexpr uint32_t kShares[] = {32, 24, 16, 8, 4, 2, 1, 0};
  uint32_t share = 0;
  for (uint32_t candidate : kShares) {
    if (uint64_t{l1} * candidate <= uint64_t{needed} * 32) {
      share = candidate;
      break;
    }
  }
  const uint32_t taken = l1 * share / 32;
  const int64_t attrib_size = int64_t(usc) - int64_t(taken);
  if (attrib_size < 2) return 31;
  return attrib_size - 2 < 31 ? uint32_t(attrib_size - 2) : 31;
}

Optional<Halti5OutputBuffering> halti5_output_buffering(const VivGc3dCaps& caps, uint32_t outputs) {
  if (outputs == 0) [[unlikely]] return {};
  const int64_t budget = halti5_vs_usc_budget(caps);
  const int64_t maximum = caps.result_window_max_size;
  const int64_t room = 16 * budget / outputs;
  const int64_t wide = 4 * room / 3 - 2;
  const int64_t narrow = 4 * room / 5 - 1;
  if (narrow < 1) [[unlikely]] return {};
  int64_t window = 0;
  if (wide > 64) {
    window = wide < maximum ? wide : maximum;
  } else {
    const int64_t high = maximum < 31 ? maximum : 31;
    window = narrow < 3 ? 3 : narrow;
    window = window > high ? high : window;
  }
  const int64_t cores = caps.shader_core_count;
  const int64_t size = 4 * (cores < narrow ? cores : narrow);
  Halti5OutputBuffering out{};
  out.output_count = kVsHalti5OutputCount_Count.place(outputs) | kVsHalti5OutputCount_Size.place(uint32_t(outputs * size));
  out.cache_config = kVsVertexCacheConfig_AttribCacheSize.place(uint32_t(budget + 1)) |
                     kVsVertexCacheConfig_VertexBatchSize.place(uint32_t(size)) |
                     kVsVertexCacheConfig_ResultWindowSize.place(uint32_t(window));
  return out;
}

Optional<uint32_t> vs_load_balancing(const VivGc3dCaps& caps, uint32_t outputs) {
  const uint64_t half = outputs / 2 + 1;
  const uint64_t used = 2 * half * caps.vertex_cache_size;
  if (caps.vertex_output_buffer_size <= used || caps.shader_core_count == 0) [[unlikely]] return {};
  const uint64_t b = (20480 / (caps.vertex_output_buffer_size - used) + 9) / 10;
  const uint64_t a = (b + 256 / (caps.shader_core_count * half)) / 2;
  return kVsLoadBalancing_A.place(uint32_t(a < 255 ? a : 255)) | kVsLoadBalancing_B.place(uint32_t(b < 255 ? b : 255)) |
         kVsLoadBalancing_C.place(0x3F) | kVsLoadBalancing_D.place(0x0F);
}

bool emit_shader_link(VivGcCommandWriter& w, const VivGc3dCaps& caps, ShaderPlacement placement, const VivGcVsInterface& vs,
                      ArrayView<const VivGcVarying> varyings, const VivGcPsInterface& ps, bool msaa) {
  const bool halti5 = caps.halti_at_least(5);
  const uint64_t nvary = varyings.size();
  const bool psize = vs.point_size_register != kNoRegister;
  const uint32_t input_limit = halti5 ? kMaxVsInputs : 16;
  const uint32_t output_slots = halti5 ? 32 : 16;
  const uint32_t vary_limit = caps.max_varyings < kMaxVaryings ? caps.max_varyings : kMaxVaryings;
  const uint64_t outputs = 1 + nvary + (psize ? 1 : 0);   // position, one per varying, point size last
  const uint32_t rts = ps.render_targets == 0 ? 1 : ps.render_targets;
  if (nvary > vary_limit || vs.input_count > input_limit || outputs > output_slots || outputs > caps.vs_outputs ||
      rts > max_render_targets(caps) || (vs.vertex_instance_id && !halti5)) [[unlikely]] {
    return refuse(w);
  }
  if (vs.instructions == 0 || ps.instructions == 0 || vs.temps > caps.register_max || ps.temps > caps.register_max ||
      vs.position_register >= caps.register_max || (psize && vs.point_size_register >= caps.register_max)) [[unlikely]] {
    return refuse(w);
  }
  for (uint32_t i = 0; i < vs.input_count; ++i) {
    if (vs.input_registers[i] >= caps.register_max) [[unlikely]] return refuse(w);
  }
  for (uint32_t rt = 0; rt < rts; ++rt) {
    if (ps.color_registers[rt] >= caps.register_max || ps.output_mode[rt] > 7) [[unlikely]] return refuse(w);
  }
  // Varyings: components and their positions in the component list.
  uint32_t total_components = 0;
  int32_t point_coord_offset = -1;
  for (const VivGcVarying& v : varyings) {
    if (v.components == 0 || v.components > 4 || uint32_t(v.interpolation) > 2) [[unlikely]] return refuse(w);
    if (!v.point_coord && v.vs_register >= caps.register_max) [[unlikely]] return refuse(w);
    if (v.point_coord) point_coord_offset = int32_t(total_components);
    total_components += v.components;
  }
  if (total_components > (halti5 ? 128u : 64u)) [[unlikely]] return refuse(w);
  const uint32_t n = static_cast<uint32_t>(nvary);

  // --- Vertex shader.
  const uint32_t inputs = vs.input_count + (vs.vertex_instance_id ? 1 : 0);
  if (inputs > 0x1F) [[unlikely]] return refuse(w);
  w.load_state(kVsInputCount, kVsInputCount_Count.place(inputs) | kVsInputCount_Unk8.place((vs.input_count + 4 + 15) / 16) |
                                  (vs.vertex_instance_id ? kVsInputCount_IdEnable.mask() : 0));
  w.load_state(kVsTempRegisterControl, kVsTempRegisterControl_NumTemps.place(vs.temps));
  w.load_state(kVsOutputCount, kVsOutputCount_Count.place(uint32_t(outputs)));
  uint32_t out_words[8] = {};
  auto put_output = [&out_words](uint32_t slot, uint32_t reg8) { out_words[slot / 4] |= (reg8 & 0xFF) << (8 * (slot % 4)); };
  put_output(0, vs.position_register);
  for (uint32_t i = 0; i < n; ++i) put_output(1 + i, varyings[i].point_coord ? 0 : varyings[i].vs_register);
  if (psize) put_output(1 + n, vs.point_size_register);
  uint32_t in_words[8] = {};
  for (uint32_t i = 0; i < vs.input_count; ++i) in_words[i / 4] |= uint32_t(vs.input_registers[i]) << (8 * (i % 4));
  if (halti5) {
    const Optional<Halti5OutputBuffering> buffering = halti5_output_buffering(caps, uint32_t(outputs));
    if (!buffering.has_value()) [[unlikely]] return refuse(w);
    w.load_state(kVsHalti5OutputCount, buffering->output_count);
    w.load_state(kVsVertexCacheConfig, buffering->cache_config);
    w.load_states(kVsHalti5Output.at(0), ArrayView<const uint32_t>(out_words, 8));
    w.load_states(kVsHalti5Input.at(0), ArrayView<const uint32_t>(in_words, 8));
  } else {
    const Optional<uint32_t> balancing = vs_load_balancing(caps, uint32_t(outputs));
    if (!balancing.has_value()) [[unlikely]] return refuse(w);
    w.load_states(kVsOutput.at(0), ArrayView<const uint32_t>(out_words, 4));
    w.load_states(kVsInput.at(0), ArrayView<const uint32_t>(in_words, 4));
    w.load_state(kVsLoadBalancing, *balancing);
  }
  if (placement == ShaderPlacement::SeparateStates) {
    w.load_state(kVsStartPc, 0);
    w.load_state(kVsEndPc, vs.instructions);
  }

  // --- Varyings.
  uint32_t num_components[2] = {};
  uint32_t component_use[4] = {};
  uint32_t semantics[16] = {};
  uint32_t component = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const VivGcVarying& v = varyings[i];
    num_components[i / 8] |= uint32_t(v.components) << (4 * (i % 8));
    const uint32_t semantic = uint32_t(v.interpolation) | (v.centroid ? kVaryingLocationCentroid << 2 : 0);
    for (uint32_t c = 0; c < v.components; ++c, ++component) {
      uint32_t use = v.color ? kVaryingComponentUseColor : kVaryingComponentUseGeneric;
      if (v.point_coord && c == 0) use = kVaryingComponentUsePointcoordX;
      if (v.point_coord && c == 1) use = kVaryingComponentUsePointcoordY;
      if (halti5) {
        semantics[component / 8] |= semantic << (4 * (component % 8));
      } else {
        component_use[component / 16] |= use << (2 * (component % 16));
      }
    }
  }
  w.load_state(kGlVaryingTotalComponents, kGlVaryingTotalComponents_Num.place((total_components + 1) & ~1u));
  const bool last_2x = n > 0 && varyings[n - 1].components <= 2;
  w.load_state(kRaControl, kRaControl_Unk0.mask() | (last_2x ? kRaControl_LastVarying2x.mask() : 0));
  w.load_state(kPaAttributeElementCount, kPaAttributeElementCount_Count.place(n));
  if (halti5) {
    w.load_states(kPaVaryingNumComponents.at(0), ArrayView<const uint32_t>(num_components, 2));
    w.load_state(kPaVsOutputCount, uint32_t(outputs));
    w.load_states(kPsVaryingNumComponents.at(0), ArrayView<const uint32_t>(num_components, 2));
    const uint32_t psize_out = psize ? uint32_t(outputs - 1) * 4 : 0;
    const uint32_t pcoord_in = point_coord_offset >= 0 ? uint32_t(point_coord_offset) : kNoPointCoord;
    w.load_state(kGlHalti5ShSpecials, kShSpecialsUnknown | kGlHalti5ShSpecials_VsPsizeOut.place(psize_out) |
                                          kGlHalti5ShSpecials_PsPcoordIn.place(pcoord_in));
    const uint32_t attribute_words = (total_components + 7) / 8;
    if (attribute_words > 0) w.load_states(kGlHalti5ShaderAttributes.at(0), ArrayView<const uint32_t>(semantics, attribute_words));
  } else {
    if (n > 0) {
      uint32_t attributes[kMaxVaryings] = {};
      for (uint32_t i = 0; i < n; ++i) attributes[i] = varyings[i].color ? kPaAttributesColor : kPaAttributesOther;
      w.load_states(kPaShaderAttributes.at(0), ArrayView<const uint32_t>(attributes, n));
    }
    w.load_state(kGlVaryingNumComponents, num_components[0]);
    w.load_states(kGlVaryingComponentUse.at(0), ArrayView<const uint32_t>(component_use, 2));
    w.load_state(kGlVaryingNumComponents2, num_components[1]);
    w.load_state(kGlVaryingComponentUse2, component_use[2]);
    w.load_state(kGlVaryingComponentUse3, component_use[3]);
  }

  // --- Fragment shader.
  uint32_t output_reg = 0, output_reg2 = 0, control_ext = 0, saturate = 0;
  for (uint32_t rt = 0; rt < 8; ++rt) {
    const uint32_t reg7 = rt < rts ? ps.color_registers[rt] & 0x7F : 0;
    const bool sat = rt < rts && (ps.saturate_mask >> rt) & 1;
    if (rt < 4) {
      output_reg |= reg7 << (8 * rt);
      saturate |= sat ? kPsControl_SaturateRt0.mask() << rt : 0;
    } else {
      output_reg2 |= reg7 << (8 * (rt - 4)) | (sat ? 0x80u << (8 * (rt - 4)) : 0);
    }
    if (rt < rts) control_ext |= uint32_t(ps.output_mode[rt]) << (4 * rt);
  }
  const uint32_t extra = msaa ? 1 : 0;   // MSAA adds one input and one temporary
  const uint32_t ps_inputs = n + 1 + extra;
  const uint32_t ps_temps_a = ps.temps + extra, ps_temps_b = n + 1 + extra;
  if (ps_inputs > 0x1F) [[unlikely]] return refuse(w);
  w.load_state(kPsOutputReg, output_reg);
  if (caps.halti_at_least(2)) w.load_state(kPsOutputReg2, output_reg2);
  w.load_state(kPsInputCount, kPsInputCount_Count.place(ps_inputs) | kPsInputCount_Unk8.place(kPsInputUnk8));
  w.load_state(kPsTempRegisterControl, kPsTempRegisterControl_NumTemps.place(ps_temps_a > ps_temps_b ? ps_temps_a : ps_temps_b));
  w.load_state(kPsControl, saturate | kPsControl_RtCount.place(rts - 1));
  w.load_state(kPsControlExt, control_ext);
  if (placement == ShaderPlacement::SeparateStates) {
    w.load_state(kPsStartPc, 0);
    w.load_state(kPsEndPc, ps.instructions);
  }
  return w.ok();
}

}  // namespace hardware::viv_gc
