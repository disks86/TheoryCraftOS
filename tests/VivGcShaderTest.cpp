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

// Shader loading, uniforms and linking (GCSeries.md section 11, VivGcShader.hpp) through the front-end model: the placement per core
// class, every row of the loading table with its range and steering states, code longer than one LOAD_STATE, the uniform memories and
// limits, the HALTI5 prefetch, the output buffering and load balancing formulas worked by hand, and the link states of a vertex/fragment
// pair on a pre-HALTI5 and a HALTI5 core, with every refusal.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeVivGcStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcShader.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using drivertest::FakeVivGcStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

VivGc3dCaps core(int8_t halti, uint32_t instructions, bool icache = false) {
  VivGc3dCaps c;
  c.halti = halti;
  c.instruction_count = instructions;
  c.register_max = 64;
  c.num_constants = halti >= 1 ? 576 : 168;
  c.vs_uniforms = halti >= 1 ? 512 : 168;
  c.ps_uniforms = halti >= 1 ? 512 : 64;
  c.vs_outputs = 16;
  c.max_varyings = 12;
  c.vertex_output_buffer_size = 512;
  c.vertex_cache_size = 16;
  c.shader_core_count = 2;
  if (icache) c.features.set(MesaFeature::InstructionCache);
  return c;
}

std::vector<uint32_t> code(uint32_t instructions, uint32_t tag) {
  std::vector<uint32_t> words(instructions * 4);
  for (uint32_t i = 0; i < words.size(); ++i) words[i] = tag + i;
  return words;
}

// The value of SH_CONTROL in force at the write with index `index`.
uint32_t steering_at(const FakeVivGcStream& s, int index) {
  uint32_t value = 0;
  for (int i = 0; i < index; ++i)
    if (s.fe.writes[i].first == reg::kShControl) value = s.fe.writes[i].second;
  return value;
}

void test_placement() {
  CHECK(choose_shader_placement(core(5, 512), 10, 10).value() == ShaderPlacement::Halti5Memory);
  CHECK(choose_shader_placement(core(3, 512, true), 300, 200).value() == ShaderPlacement::ICacheStates);
  CHECK(choose_shader_placement(core(3, 512, true), 300, 300).value() == ShaderPlacement::ICacheMemory);
  CHECK(choose_shader_placement(core(3, 4096, true), 600, 600).value() == ShaderPlacement::ICacheMemory);   // over SH_INST_MEM
  CHECK(choose_shader_placement(core(1, 512), 300, 200).value() == ShaderPlacement::UnifiedStates);
  CHECK(!choose_shader_placement(core(1, 512), 300, 300).has_value());
  CHECK(choose_shader_placement(core(0, 256), 256, 256).value() == ShaderPlacement::SeparateStates);
  CHECK(!choose_shader_placement(core(0, 256), 257, 1).has_value());
  CHECK(!choose_shader_placement(core(0, 256), 0, 1).has_value());
}

void test_loading() {
  const std::vector<uint32_t> vs = code(3, 0x100), ps = code(2, 0x200);
  {
    // <= 256: VS_INST_MEM and PS_INST_MEM directly, no steering.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_shader_code(w, core(0, 256), ShaderPlacement::SeparateStates, {ArrayView<const uint32_t>(vs.data(), vs.size()), 0},
                           {ArrayView<const uint32_t>(ps.data(), ps.size()), 0}));
    CHECK(s.run(w));
    for (uint32_t i = 0; i < 12; ++i) CHECK(s.fe.state[reg::kVsInstMem.at(i)] == 0x100 + i);
    for (uint32_t i = 0; i < 8; ++i) CHECK(s.fe.state[reg::kPsInstMem.at(i)] == 0x200 + i);
    CHECK(s.find(reg::kShControl) < 0);
  }
  {
    // Unified: ranges, PS at 0xC000 + 16 x vs, steered.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_shader_code(w, core(1, 512), ShaderPlacement::UnifiedStates, {ArrayView<const uint32_t>(vs.data(), vs.size()), 0},
                           {ArrayView<const uint32_t>(ps.data(), ps.size()), 0}));
    CHECK(s.run(w));
    CHECK(s.fe.state[reg::kVsRange] == (2u << 16) && s.fe.state[reg::kPsRange] == (3u | (4u << 16)));
    CHECK(s.fe.state[0xC000] == 0x100 && s.fe.state[0xC000 + 48] == 0x200 && s.fe.state[0xC000 + 48 + 28] == 0x207);
    CHECK(steering_at(s, s.find(0xC000)) == 0 && steering_at(s, s.find(0xC000 + 48)) == 1);
    CHECK(s.fe.state[reg::kShControl] == 0);
  }
  {
    // Instruction cache, in states: the flush of both first, NEWRANGEs, PS through the mirror.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_shader_code(w, core(3, 512, true), ShaderPlacement::ICacheStates, {ArrayView<const uint32_t>(vs.data(), vs.size()), 0},
                           {ArrayView<const uint32_t>(ps.data(), ps.size()), 0}));
    CHECK(s.run(w));
    CHECK(s.fe.writes[0] == std::make_pair(reg::kShIcacheControl, 0x30u));
    CHECK(s.fe.state[reg::kVsNewrangeLow] == 0 && s.fe.state[reg::kVsNewrangeHigh] == 2);
    CHECK(s.fe.state[reg::kPsNewrangeLow] == 3 && s.fe.state[reg::kPsNewrangeHigh] == 4);
    CHECK(s.fe.state[0xC000] == 0x100 && s.fe.state[0x8000 + 48] == 0x200 && steering_at(s, s.find(0x8000 + 48)) == 1);
  }
  {
    // Instruction cache, memory: addresses, ENABLE with each flush.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_shader_code(w, core(3, 512, true), ShaderPlacement::ICacheMemory, {ArrayView<const uint32_t>(vs.data(), vs.size()), 0x1000},
                           {ArrayView<const uint32_t>(ps.data(), ps.size()), 0x2040}));
    CHECK(s.run(w));
    CHECK(s.fe.writes_to(reg::kShIcacheControl) == std::vector<uint32_t>({0x11, 0x21}));
    CHECK(s.fe.state[reg::kVsInstAddr] == 0x1000 && s.fe.state[reg::kPsInstAddr] == 0x2040 && s.fe.state[reg::kPsNewrangeHigh] == 1);
    CHECK(s.find(reg::kShInstMem.at(0)) < 0);
  }
  {
    // HALTI5: the whole sequence of the table, in order.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_shader_code(w, core(5, 512), ShaderPlacement::Halti5Memory, {ArrayView<const uint32_t>(vs.data(), vs.size()), 0x1000},
                           {ArrayView<const uint32_t>(ps.data(), ps.size()), 0x2000}));
    CHECK(s.run(w));
    const std::vector<std::pair<uint32_t, uint32_t>> want = {
        {reg::kVsNewrangeLow, 0}, {reg::kVsHalti5RangeHigh, 3}, {reg::kVsInstAddr, 0x1000}, {reg::kShConfig, 2}, {reg::kShIcacheControl, 1},
        {reg::kVsIcacheCount, 2}, {reg::kPsNewrangeLow, 0}, {reg::kPsHalti5RangeHigh, 2}, {reg::kPsInstAddr, 0x2000}, {reg::kShConfig, 2},
        {reg::kShIcacheControl, 1}, {reg::kPsIcacheCount, 1}};
    CHECK(s.fe.writes == want);
    FakeVivGcStream s2;
    VivGcCommandWriter w2 = s2.writer();
    CHECK(emit_shader_prefetch(w2, core(5, 512)) && s2.run(w2));
    CHECK(s2.fe.writes[0] == std::make_pair(reg::kVsIcachePrefetch, 0u) && s2.fe.writes[1] == std::make_pair(reg::kPsIcachePrefetch, 0u));
    CHECK(s2.fe.writes[2] == std::make_pair(reg::kGlSemaphoreToken, 0x0705u) && s2.fe.writes[3] == std::make_pair(reg::kGlStallToken, 0x0705u));
    VivGcCommandWriter w3 = s2.writer();
    CHECK(emit_shader_prefetch(w3, core(4, 512)) && w3.position() == 0);
  }
  {
    // Code longer than one LOAD_STATE (300 instructions = 1200 words) arrives whole.
    const std::vector<uint32_t> big = code(300, 0x10000);
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_shader_code(w, core(3, 512, true), ShaderPlacement::ICacheStates, {ArrayView<const uint32_t>(big.data(), big.size()), 0},
                           {ArrayView<const uint32_t>(ps.data(), ps.size()), 0}));
    CHECK(s.run(w));
    bool whole = true;
    for (uint32_t i = 0; i < 1200; ++i) whole &= s.fe.state[0xC000 + 4 * i] == 0x10000 + i;
    CHECK(whole && s.fe.state[0x8000 + 16 * 300] == 0x200);
  }
  // Refusals.
  FakeVivGcStream s;
  const std::vector<uint32_t> odd(6, 1);
  VivGcCommandWriter w1 = s.writer();
  CHECK(!emit_shader_code(w1, core(0, 256), ShaderPlacement::SeparateStates, {ArrayView<const uint32_t>(odd.data(), odd.size()), 0},
                          {ArrayView<const uint32_t>(ps.data(), ps.size()), 0}));
  VivGcCommandWriter w2 = s.writer();
  CHECK(!emit_shader_code(w2, core(5, 512), ShaderPlacement::Halti5Memory, {ArrayView<const uint32_t>(vs.data(), vs.size()), 0x1010},
                          {ArrayView<const uint32_t>(ps.data(), ps.size()), 0x2000}));   // not 64-byte aligned
  VivGcCommandWriter w3 = s.writer();
  CHECK(!emit_shader_code(w3, core(5, 512), ShaderPlacement::Halti5Memory, {ArrayView<const uint32_t>(vs.data(), vs.size()), 0},
                          {ArrayView<const uint32_t>(ps.data(), ps.size()), 0x2000}));
  VivGcCommandWriter w4 = s.writer();
  CHECK(!emit_shader_code(w4, core(0, 256), ShaderPlacement::UnifiedStates, {ArrayView<const uint32_t>(vs.data(), vs.size()), 0},
                          {ArrayView<const uint32_t>(ps.data(), ps.size()), 0}));   // the core has no unified memory
  VivGcCommandWriter w5 = s.writer();
  CHECK(!emit_shader_code(w5, core(3, 512, true), ShaderPlacement::ICacheMemory, {ArrayView<const uint32_t>(vs.data(), vs.size()), 0},
                          {ArrayView<const uint32_t>(ps.data(), ps.size()), 0x40}));
  VivGcCommandWriter w6 = s.writer();
  CHECK(!emit_shader_code(w6, core(0, 256), ShaderPlacement::SeparateStates, {ArrayView<const uint32_t>(), 0},
                          {ArrayView<const uint32_t>(ps.data(), ps.size()), 0}));
}

void test_uniforms() {
  const std::vector<uint32_t> vsu = code(2, 0x500), psu = code(1, 0x700);   // 2 and 1 vec4 (4 words each)
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_uniforms(w, core(0, 256), ArrayView<const uint32_t>(vsu.data(), vsu.size()), ArrayView<const uint32_t>(psu.data(), psu.size())));
    CHECK(s.run(w));
    CHECK(s.fe.state[reg::kVsUniforms.at(7)] == 0x507 && s.fe.state[reg::kPsUniforms.at(3)] == 0x703 && s.find(reg::kShControl) < 0);
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_uniforms(w, core(2, 512), ArrayView<const uint32_t>(vsu.data(), vsu.size()), ArrayView<const uint32_t>(psu.data(), psu.size())));
    CHECK(s.run(w));
    CHECK(s.fe.state[reg::kVsUniformBase] == 0 && s.fe.state[reg::kPsUniformBase] == 2);
    CHECK(s.fe.state[0x30000] == 0x500 && s.fe.state[0x30000 + 32] == 0x700);
    CHECK(steering_at(s, s.find(0x30000)) == 0 && steering_at(s, s.find(0x30000 + 32)) == 0x10 && s.fe.state[reg::kShControl] == 0);
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_uniforms(w, core(5, 512), ArrayView<const uint32_t>(vsu.data(), vsu.size()), ArrayView<const uint32_t>(psu.data(), psu.size())));
    CHECK(s.run(w));
    CHECK(s.fe.state[0x34000] == 0x500 && s.fe.state[0x36000 + 32] == 0x700 && s.find(reg::kShControl) < 0);
  }
  {
    // 600 vec4 (2400 words) in several LOAD_STATEs: arrives whole on a core with that many constants.
    VivGc3dCaps c = core(5, 512);
    c.vs_uniforms = 1000;
    c.num_constants = 1000;
    const std::vector<uint32_t> many = code(300, 0x9000);   // 1200 words = 300 vec4
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_uniforms(w, c, ArrayView<const uint32_t>(many.data(), many.size()), ArrayView<const uint32_t>()) && s.run(w));
    bool whole = true;
    for (uint32_t i = 0; i < 1200; ++i) whole &= s.fe.state[0x34000 + 4 * i] == 0x9000 + i;
    CHECK(whole);
  }
  FakeVivGcStream s;
  const std::vector<uint32_t> big(169 * 4, 0), odd(5, 0), ps65(65 * 4, 0);
  VivGcCommandWriter w1 = s.writer();
  CHECK(!emit_uniforms(w1, core(0, 256), ArrayView<const uint32_t>(big.data(), big.size()), ArrayView<const uint32_t>()));
  VivGcCommandWriter w2 = s.writer();
  CHECK(!emit_uniforms(w2, core(0, 256), ArrayView<const uint32_t>(), ArrayView<const uint32_t>(ps65.data(), ps65.size())));
  VivGcCommandWriter w3 = s.writer();
  CHECK(!emit_uniforms(w3, core(2, 512), ArrayView<const uint32_t>(odd.data(), odd.size()), ArrayView<const uint32_t>()));
  VivGc3dCaps tight = core(2, 512);
  tight.num_constants = 3;
  VivGcCommandWriter w4 = s.writer();
  CHECK(!emit_uniforms(w4, tight, ArrayView<const uint32_t>(vsu.data(), vsu.size()), ArrayView<const uint32_t>(vsu.data(), vsu.size())));
}

void test_formulas() {
  // Budget: usc 128, l1 64, no tessellation: needed = 120, share 32 (64 x 32 <= 3840), attrib = 128 - 64 = 64, budget min(62, 31) = 31.
  VivGc3dCaps c = core(5, 512);
  c.usc_max_pages = 128, c.l1_cache_size = 64, c.result_window_max_size = 128, c.shader_core_count = 4;
  CHECK(halti5_vs_usc_budget(c) == 31);
  // usc 40, l1 64: needed 32, share: 64 x 16 = 1024 <= 1024 -> 16, attrib 40 - 32 = 8, budget 6.
  VivGc3dCaps d = c;
  d.usc_max_pages = 40;
  CHECK(halti5_vs_usc_budget(d) == 6);
  // Tessellation: attrib 42 >= usc 40 -> needed 2; share: 64 x 1 = 64 <= 64 -> 1; attrib 40 - 2 = 38; budget 31.
  d.features.set(MesaFeature::TessellationShaders);
  CHECK(halti5_vs_usc_budget(d) == 31);
  // usc 0 (no vendor entry): needed 2, l1 0 -> share 32, attrib 0 -> budget 31.
  CHECK(halti5_vs_usc_budget(core(5, 512)) == 31);
  // Budget 31, 4 outputs: room 124, wide 163, narrow 98; window min(163, 128) = 128; size 4 x min(4, 98) = 16.
  const Optional<Halti5OutputBuffering> b = halti5_output_buffering(c, 4);
  CHECK(b.has_value() && b->output_count == (4u | ((4u * 16) << 8)) && b->cache_config == (32u | (16u << 12) | (128u << 20)));
  // 31 outputs: room 16, wide 19, narrow 11: window clamp(11, 3, 31) = 11, size 16.
  const Optional<Halti5OutputBuffering> b2 = halti5_output_buffering(c, 31);
  CHECK(b2.has_value() && (b2->cache_config >> 20) == 11);
  // Budget 6, 32 outputs: room 3, narrow 1 -> window 3; budget 6 with 100 outputs: room 0 -> narrow -1: refused.
  VivGc3dCaps e = core(5, 512);
  e.usc_max_pages = 40, e.l1_cache_size = 64, e.result_window_max_size = 128;
  const Optional<Halti5OutputBuffering> b3 = halti5_output_buffering(e, 32);
  CHECK(b3.has_value() && (b3->cache_config >> 20) == 3 && ((b3->cache_config >> 12) & 0x7F) == 4);
  CHECK(!halti5_output_buffering(e, 100).has_value() && !halti5_output_buffering(e, 0).has_value());
  // Load balancing: 3 outputs -> half 2; vob 512, cache 16: b = (20480 / (512 - 64) + 9) / 10 = (45 + 9) / 10 = 5;
  // a = (5 + 256 / (2 x 2)) / 2 = 34.
  CHECK(vs_load_balancing(core(0, 256), 3).value() == (34u | (5u << 8) | (0x3Fu << 16) | (0x0Fu << 24)));
  VivGc3dCaps small = core(0, 256);
  small.vertex_output_buffer_size = 64;
  CHECK(!vs_load_balancing(small, 3).has_value());
}

void test_link() {
  VivGcVsInterface vs;
  vs.instructions = 10;
  vs.temps = 6;
  vs.input_count = 2;
  vs.input_registers[0] = 0, vs.input_registers[1] = 1;
  vs.position_register = 2;
  vs.point_size_register = 5;
  const VivGcVarying varyings[] = {
      {3, 4, true, false, false, Interpolation::Smooth},
      {4, 2, false, false, true, Interpolation::Flat},
      {kNoRegister, 2, false, true, false, Interpolation::Smooth},
  };
  VivGcPsInterface ps;
  ps.instructions = 5;
  ps.temps = 2;
  ps.render_targets = 2;
  ps.color_registers[0] = 1, ps.color_registers[1] = 3;
  ps.saturate_mask = 0x1;
  ps.output_mode[1] = uint8_t(reg::kColorOutputModeUif32);
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_shader_link(w, core(0, 256), ShaderPlacement::SeparateStates, vs, ArrayView<const VivGcVarying>(varyings), ps, false));
    CHECK(s.run(w));
    CHECK(s.fe.state[reg::kVsInputCount] == (2u | (1u << 8)));
    CHECK(s.fe.state[reg::kVsTempRegisterControl] == 6 && s.fe.state[reg::kVsOutputCount] == 5);
    CHECK(s.fe.state[reg::kVsOutput.at(0)] == (2u | (3u << 8) | (4u << 16) | (0u << 24)) && s.fe.state[reg::kVsOutput.at(1)] == 5);
    CHECK(s.fe.state[reg::kVsInput.at(0)] == (0u | (1u << 8)));
    CHECK(s.fe.state[reg::kVsLoadBalancing] == vs_load_balancing(core(0, 256), 5).value());
    CHECK(s.fe.state[reg::kVsStartPc] == 0 && s.fe.state[reg::kVsEndPc] == 10 && s.fe.state[reg::kPsEndPc] == 5);
    // Varyings: 8 components (NUM 8), 4 | 2 << 4 | 2 << 8, component use colour x4, generic x2, point coord x/y.
    CHECK(s.fe.state[reg::kGlVaryingTotalComponents] == 8 && s.fe.state[reg::kGlVaryingNumComponents] == 0x224);
    CHECK(s.fe.state[reg::kGlVaryingComponentUse.at(0)] == (0x55u | (0u << 8) | (2u << 12) | (3u << 14)));
    CHECK(s.fe.state[reg::kPaShaderAttributes.at(0)] == 0x200 && s.fe.state[reg::kPaShaderAttributes.at(1)] == 0x2F1);
    CHECK(s.fe.state[reg::kRaControl] == 3 && s.fe.state[reg::kPaAttributeElementCount] == (3u << 8));
    // PS: outputs, inputs (3 varyings + position), temps max(2, 4), control: saturate RT0, RT_COUNT 1, output mode of RT1.
    CHECK(s.fe.state[reg::kPsOutputReg] == (1u | (3u << 8)) && s.fe.state.count(reg::kPsOutputReg2) == 0);
    CHECK(s.fe.state[reg::kPsInputCount] == (4u | (31u << 8)) && s.fe.state[reg::kPsTempRegisterControl] == 4);
    CHECK(s.fe.state[reg::kPsControl] == (2u | (1u << 8)) && s.fe.state[reg::kPsControlExt] == (2u << 4));
    CHECK(s.fe.state.count(reg::kVsHalti5OutputCount) == 0);
    // MSAA: one more input and temporary.
    FakeVivGcStream m;
    VivGcCommandWriter wm = m.writer();
    CHECK(emit_shader_link(wm, core(0, 256), ShaderPlacement::SeparateStates, vs, ArrayView<const VivGcVarying>(varyings), ps, true));
    CHECK(m.run(wm) && m.fe.state[reg::kPsInputCount] == (5u | (31u << 8)) && m.fe.state[reg::kPsTempRegisterControl] == 5);
  }
  {
    VivGc3dCaps c = core(5, 512);
    c.usc_max_pages = 128, c.l1_cache_size = 64, c.result_window_max_size = 128, c.shader_core_count = 4;
    VivGcVsInterface v5 = vs;
    v5.vertex_instance_id = true;
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_shader_link(w, c, ShaderPlacement::Halti5Memory, v5, ArrayView<const VivGcVarying>(varyings), ps, false));
    CHECK(s.run(w));
    CHECK(s.fe.state[reg::kVsInputCount] == (3u | (1u << 8) | (1u << 31)));
    CHECK(s.fe.state[reg::kVsHalti5OutputCount] == halti5_output_buffering(c, 5)->output_count);
    CHECK(s.fe.state[reg::kVsVertexCacheConfig] == halti5_output_buffering(c, 5)->cache_config);
    CHECK(s.fe.state[reg::kVsHalti5Output.at(1)] == 5 && s.fe.state.count(reg::kVsOutput.at(0)) == 0);
    CHECK(s.fe.state[reg::kPaVaryingNumComponents.at(0)] == 0x224 && s.fe.state[reg::kPsVaryingNumComponents.at(0)] == 0x224);
    CHECK(s.fe.state[reg::kPaVsOutputCount] == 5);
    // Specials: point size out at 4 x 4 = 16, point coordinate at component 6.
    CHECK(s.fe.state[reg::kGlHalti5ShSpecials] == (0x7F7F0000u | 16u | (6u << 8)));
    // Semantics: smooth x4, flat+centroid (2 | 4 = 6) x2, smooth x2.
    CHECK(s.fe.state[reg::kGlHalti5ShaderAttributes.at(0)] == 0x00660000u);
    CHECK(s.fe.state.count(reg::kGlVaryingNumComponents) == 0 && s.fe.state.count(reg::kPaShaderAttributes.at(0)) == 0);
    CHECK(s.fe.state.count(reg::kVsStartPc) == 0 && s.fe.state.count(reg::kPsStartPc) == 0);
    CHECK(s.fe.state[reg::kPsOutputReg2] == 0);
  }
  // Refusals.
  FakeVivGcStream s;
  VivGcVsInterface bad = vs;
  bad.vertex_instance_id = true;
  VivGcCommandWriter w1 = s.writer();
  CHECK(!emit_shader_link(w1, core(4, 512), ShaderPlacement::UnifiedStates, bad, ArrayView<const VivGcVarying>(varyings), ps, false));
  VivGcPsInterface many = ps;
  many.render_targets = 5;
  VivGcCommandWriter w2 = s.writer();
  CHECK(!emit_shader_link(w2, core(0, 256), ShaderPlacement::SeparateStates, vs, ArrayView<const VivGcVarying>(varyings), many, false));
  VivGcVarying wide[] = {{3, 5, false, false, false, Interpolation::Smooth}};
  VivGcCommandWriter w3 = s.writer();
  CHECK(!emit_shader_link(w3, core(0, 256), ShaderPlacement::SeparateStates, vs, ArrayView<const VivGcVarying>(wide), ps, false));
  VivGcVarying thirteen[13] = {};
  VivGcCommandWriter w4 = s.writer();
  CHECK(!emit_shader_link(w4, core(0, 256), ShaderPlacement::SeparateStates, vs, ArrayView<const VivGcVarying>(thirteen), ps, false));
  VivGcVsInterface high = vs;
  high.temps = 65;
  VivGcCommandWriter w5 = s.writer();
  CHECK(!emit_shader_link(w5, core(0, 256), ShaderPlacement::SeparateStates, high, ArrayView<const VivGcVarying>(varyings), ps, false));
  VivGcVsInterface inputs = vs;
  inputs.input_count = 17;
  VivGcCommandWriter w6 = s.writer();
  CHECK(!emit_shader_link(w6, core(0, 256), ShaderPlacement::SeparateStates, inputs, ArrayView<const VivGcVarying>(varyings), ps, false));
  VivGc3dCaps tiny = core(0, 256);
  tiny.vertex_output_buffer_size = 32;
  VivGcCommandWriter w7 = s.writer();
  CHECK(!emit_shader_link(w7, tiny, ShaderPlacement::SeparateStates, vs, ArrayView<const VivGcVarying>(varyings), ps, false));
}

}  // namespace

int main() {
  test_placement();
  test_loading();
  test_uniforms();
  test_formulas();
  test_link();
  if (g_failed) {
    printf("VivGcShaderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcShaderTest: all passed\n");
  return 0;
}
