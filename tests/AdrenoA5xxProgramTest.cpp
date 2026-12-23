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

// Host test of the A5xx shader program state (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Shaders"): a VS and an FS compiled by the ir3 unit for
// an A530, their placement in the 64 shared instruction units (both, the FS alone, the VS alone, neither), the stage registers and the
// CP_LOAD_STATE4 preloads, the constant offsets in units of 4 vec4, private memory, the varying linkage (VS outputs to FS locations, unfed FS
// locations at r0.x, position and point size after the FS inputs, flat and point-sprite modes, clip distances), the FS system values and
// outputs, the vertex fetch registers, the stream-out programme, the compute program with HLSQ_CS_CNTL_0, and every refused input.
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Layout.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::FakeAdrenoA5xxStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena;

adreno_ir3::ChipInfo a530() { return ir3_chip(0x05030002).value(); }

bool compile(const char* text, gpu::ShaderBinary& out) {
  gpu::ShaderSource src;
  src.stage = text[0] == 'F' ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  src.text = StringView(text);
  return compile_shader(g_arena, a530(), src, gpu::ShaderOptions(), out) == ProgramError::None;
}

uint32_t field(uint32_t value, uint32_t shift, uint32_t bits) { return (value >> shift) & ((bits >= 32 ? 0u : (1u << bits)) - 1u); }

constexpr uint32_t kVsAddress = 0x40001000, kFsAddress = 0x40002000;

const char* kVsText =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], PSIZE\n"
    "0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[1]\n2: MOV OUT[2].x, IN[0].wwww\n3: END\n";
// GENERIC[1] has no VS output: its four locations must point at r0.x.
const char* kFsText =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], CONSTANT\nDCL OUT[0], COLOR\n"
    "0: ADD OUT[0], IN[0], IN[1]\n1: END\n";

void test_ir3_chip() {
  CHECK(ir3_chip(0x05030002).has_value());
  CHECK(ir3_chip(0x05040001).has_value());
  CHECK(ir3_chip(0x05000500).has_value());
  CHECK(!ir3_chip(0x06030001).has_value());   // an A630: another generation
  CHECK(!ir3_chip(0x09090909).has_value());
  CHECK_EQ(a530().gpu_id, 530);
}

void test_placement() {
  InstructionPlacement p = place_instructions(10, 20);
  CHECK(p.vs_preloaded && p.fs_preloaded);
  CHECK_EQ(p.vs_offset, 0);
  CHECK_EQ(p.fs_offset, 44);
  p = place_instructions(32, 32);   // exactly 64
  CHECK(p.vs_preloaded && p.fs_preloaded);
  CHECK_EQ(p.fs_offset, 32);
  p = place_instructions(40, 40);   // over 64: the FS stays
  CHECK(!p.vs_preloaded && p.fs_preloaded);
  CHECK_EQ(p.fs_offset, 24);
  p = place_instructions(40, 70);   // the FS cannot fit: the VS stays
  CHECK(p.vs_preloaded && !p.fs_preloaded);
  p = place_instructions(70, 70);
  CHECK(!p.vs_preloaded && !p.fs_preloaded);
  p = place_instructions(1, 64);    // FS alone fills the memory
  CHECK(!p.vs_preloaded && p.fs_preloaded);
  CHECK_EQ(p.fs_offset, 0);
  CHECK(compute_preloaded(32));
  CHECK(!compute_preloaded(33));
}

struct Compiled {
  gpu::ShaderBinary vs{g_arena}, fs{g_arena};
  StageState vs_state, fs_state;
  Linkage linkage;
  FragmentSystemValues values;
  FragmentOutputs outputs;
};

bool build(Compiled& c, const LinkOptions& options = LinkOptions()) {
  if (!compile(kVsText, c.vs) || !compile(kFsText, c.fs)) return false;
  const adreno_ir3::ChipInfo chip = a530();
  if (stage_from_binary(chip, c.vs, kVsAddress, &c.vs_state) != ProgramError::None) return false;
  if (stage_from_binary(chip, c.fs, kFsAddress, &c.fs_state) != ProgramError::None) return false;
  VertexOutput vo[16];
  FragmentInput fi[16];
  const Optional<uint32_t> nv = vertex_outputs_of(c.vs, ArrayView<VertexOutput>(vo, 16));
  const Optional<uint32_t> nf = fragment_inputs_of(c.fs, ArrayView<FragmentInput>(fi, 16));
  if (!nv.has_value() || !nf.has_value()) return false;
  if (link_varyings(chip, ArrayView<const VertexOutput>(vo, *nv), ArrayView<const FragmentInput>(fi, *nf), options, &c.linkage) != ProgramError::None)
    return false;
  c.outputs.render_targets = 1;
  c.outputs.formats[0].color_format = enums::a5xx_color_fmt::kRb5R8g8b8a8Unorm;
  return fragment_state_of(c.fs, &c.values, &c.outputs) == ProgramError::None;
}

void test_compiled_program() {
  Compiled c;
  CHECK(build(c));
  const adreno_ir3::ChipInfo chip = a530();
  // The stage facts from the metadata.
  CHECK(c.vs_state.present);
  CHECK_EQ(c.vs_state.instrlen, c.vs.metadata.target[adreno_ir3::kTargetInstrlen]);
  CHECK(c.vs_state.instrlen >= 1);
  CHECK_EQ(c.vs_state.full_footprint, c.vs.metadata.target[adreno_ir3::kTargetFullFootprint]);
  CHECK_EQ(c.fs_state.address, kFsAddress);
  // Linkage: GENERIC[0] at 0-3 from the VS register, GENERIC[1] at 4-7 from r0.x, position at 8, point size at 12.
  const Linkage& l = c.linkage;
  CHECK_EQ(l.fs_components, 8);
  CHECK_EQ(l.read_mask[0], 0xFF);
  CHECK_EQ(l.entry_count, 1 + 4 + 1 + 1);
  VertexOutput vo[16];
  const uint32_t nv = vertex_outputs_of(c.vs, ArrayView<VertexOutput>(vo, 16)).value();
  uint8_t generic0 = 0, position = 0, psize = 0;
  for (uint32_t o = 0; o < nv; ++o) {
    if (vo[o].kind == OutputKind::Varying) generic0 = vo[o].regid;
    if (vo[o].kind == OutputKind::Position) position = vo[o].regid;
    if (vo[o].kind == OutputKind::PointSize) psize = vo[o].regid;
  }
  CHECK_EQ(l.entries[0].regid, generic0);
  CHECK_EQ(l.entries[0].location, 0);
  CHECK_EQ(l.entries[0].mask, 0xF);
  for (uint32_t k = 0; k < 4; ++k) {
    CHECK_EQ(l.entries[1 + k].regid, 0);   // r0.x
    CHECK_EQ(l.entries[1 + k].mask, 1);
    CHECK_EQ(l.entries[1 + k].location, 4 + k);
  }
  CHECK_EQ(l.position_location, 8);
  CHECK_EQ(l.entries[5].regid, position);
  CHECK_EQ(l.point_size_location, 12);
  CHECK_EQ(l.entries[6].regid, psize);
  CHECK_EQ(l.entries[6].mask, 1);
  CHECK_EQ(l.stride, 13);
  for (uint32_t loc = 4; loc < 8; ++loc) CHECK_EQ(l.interp[loc], enums::a5xx_varying_interp_mode::kInterpFlat);
  CHECK_EQ(l.interp[0], enums::a5xx_varying_interp_mode::kInterpSmooth);
  // FS system values and outputs.
  CHECK_EQ(c.values.ij_persp_pixel, c.fs.metadata.target[adreno_ir3::kTargetIjPerspPixel]);
  CHECK_EQ(c.outputs.color_regid[0], c.fs.metadata.outputs[0].location);
  CHECK_EQ(c.outputs.color_regid[1], kNoRegister);
  CHECK_EQ(c.outputs.depth, kNoRegister);

  List<uint32_t> words(g_arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  GraphicsProgram p;
  p.vs = c.vs_state;
  p.vs.constlen = 8;
  p.fs = c.fs_state;
  p.fs.constlen = 4;
  p.linkage = &c.linkage;
  p.fs_values = c.values;
  p.fs_outputs = c.outputs;
  CHECK(emit_graphics_program(chip, out, p) == ProgramError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  // Both stages fit: VS at unit 0, FS at 64 - length, both preloaded from their objects.
  const uint32_t vs_len = p.vs.instrlen, fs_len = p.fs.instrlen;
  CHECK_EQ(s.value(reg::kHlsqVsConfig), 1u | (0u << 1) | (0u << 8));
  CHECK_EQ(s.value(reg::kSpVsConfig), s.value(reg::kHlsqVsConfig));
  CHECK_EQ(s.value(reg::kHlsqFsConfig), 1u | (2u << 1) | ((64 - fs_len) << 8));   // FS constants after the VS's 8 vec4 = 2 units
  CHECK_EQ(s.value(reg::kSpFsConfig), s.value(reg::kHlsqFsConfig));
  CHECK_EQ(s.value(reg::kHlsqVsCntl), vs_len << 1);
  CHECK_EQ(s.value(reg::kHlsqFsCntl), fs_len << 1);
  CHECK_EQ(s.value(reg::kHlsqVsConstlen), 2);
  CHECK_EQ(s.value(reg::kHlsqFsConstlen), 1);
  CHECK_EQ(s.value(reg::kHlsqVsInstrlen), vs_len);
  CHECK_EQ(s.value(reg::kHlsqFsInstrlen), fs_len);
  CHECK_EQ(s.value(reg::kSpVsObjStart), kVsAddress);
  CHECK_EQ(s.value(reg::kSpVsObjStart + 1), 0);
  CHECK_EQ(s.value(reg::kSpFsObjStart), kFsAddress);
  const uint32_t vs_ctrl = s.value(reg::kSpVsCtrlReg0);
  CHECK_EQ(vs_ctrl & 0x2, 0x2);
  CHECK_EQ(field(vs_ctrl, 2, 1), 1);    // BUFFER
  CHECK_EQ(field(vs_ctrl, 3, 1), 0);    // TWO_QUADS
  CHECK_EQ(field(vs_ctrl, 10, 6), p.vs.full_footprint);
  CHECK_EQ(field(vs_ctrl, 24, 8), p.vs.branch_stack);
  CHECK_EQ(vs_ctrl & 0x40000, 0);
  const uint32_t fs_ctrl = s.value(reg::kSpFsCtrlReg0);
  CHECK_EQ(fs_ctrl & 0x40002, 0x40002);
  CHECK_EQ(field(fs_ctrl, 16, 1), 1);   // VARYING
  CHECK_EQ(field(fs_ctrl, 20, 1), 0);   // no texture: no PIXLODENABLE
  CHECK_EQ(s.value(reg::kSpVsPvtMemParam), 0);
  CHECK_EQ(s.value(reg::kSpVsPvtMemSize), 0);
  // HS, DS, GS and CS disabled.
  CHECK_EQ(s.value(reg::kHlsqHsConfig), 0);
  CHECK_EQ(s.value(reg::kHlsqDsConfig), 0);
  CHECK_EQ(s.value(reg::kHlsqGsConfig), 0);
  CHECK_EQ(s.value(reg::kSpGsCtrlReg0), 0);
  CHECK_EQ(s.value(reg::kHlsqCsConfig), 0);
  CHECK_EQ(s.value(reg::kSpCsConfig), 0);
  // The two preloads: indirect, ST4_SHADER, SB4_VS_SHADER / SB4_FS_SHADER, NUM_UNIT = length, the high address dword.
  const auto loads = s.packets(op::kCpLoadState4);
  CHECK_EQ(loads.size(), 2);
  if (loads.size() == 2) {
    CHECK_EQ(loads[0]->payload.size(), 3);
    CHECK_EQ(field(loads[0]->payload[0], 16, 2), penum::a4xx_state_src::kSs4Indirect);
    CHECK_EQ(field(loads[0]->payload[0], 18, 4), penum::a4xx_state_block::kSb4VsShader);
    CHECK_EQ(field(loads[0]->payload[0], 22, 10), vs_len);
    CHECK_EQ(loads[0]->payload[1], kVsAddress);   // address bits 31:2, ST4_SHADER = 0
    CHECK_EQ(loads[0]->payload[2], 0);
    CHECK_EQ(field(loads[1]->payload[0], 18, 4), penum::a4xx_state_block::kSb4FsShader);
    CHECK_EQ(loads[1]->payload[1], kFsAddress);
  }
  // The output map: two entries per SP_VS_OUT_REG, four locations per SP_VS_VPC_DST_REG.
  CHECK_EQ(s.value(reg::kSpVsOutReg), generic0 | 0xFu << 8 | 0u << 16 | 1u << 24);
  CHECK_EQ(s.value(reg::kSpVsOutReg + 1), 0u | 1u << 8 | 0u << 16 | 1u << 24);   // r0.x for locations 5 and 6
  CHECK_EQ(s.value(reg::kSpVsOutReg + 2), 0u | 1u << 8 | uint32_t{position} << 16 | 0xFu << 24);
  CHECK_EQ(s.value(reg::kSpVsOutReg + 3), psize | 1u << 8);
  CHECK_EQ(s.writes(reg::kSpVsOutReg + 4), 0);
  CHECK_EQ(s.value(reg::kSpVsVpcDstReg), 0u | 4u << 8 | 5u << 16 | 6u << 24);
  CHECK_EQ(s.value(reg::kSpVsVpcDstReg + 1), 7u | 8u << 8 | 12u << 16);
  CHECK_EQ(s.value(reg::kSpPrimitiveCntl), 7);
  CHECK_EQ(s.value(reg::kVpcCntl0), 13u | 1u << 11 | 0x10000u);
  CHECK_EQ(s.value(reg::kVpcPack), 8u | 12u << 8);
  CHECK_EQ(s.value(reg::kVpcVarDisable), ~0xFFu);
  CHECK_EQ(s.value(reg::kVpcVarDisable + 3), 0xFFFFFFFFu);
  CHECK_EQ(s.value(reg::kVpcVaryingInterpMode), 0x5500u);
  CHECK_EQ(s.value(reg::kVpcVaryingInterpMode + 7), 0);
  CHECK_EQ(s.value(reg::kVpcVaryingPsReplMode), 0);
  CHECK_EQ(s.value(reg::kGrasVsClCntl), 0);
  CHECK_EQ(s.value(reg::kPcClipCntl), 0);
  // FS system values.
  CHECK_EQ(s.value(reg::kHlsqControl0Reg), 0x880);
  CHECK_EQ(s.value(reg::kHlsqControl1Reg), 63);
  CHECK_EQ(s.value(reg::kHlsqControl2Reg), 0xfcfcfcfcu);
  CHECK_EQ(s.value(reg::kHlsqControl3Reg), c.values.ij_persp_pixel | 0xfcfcfc00u);
  CHECK_EQ(s.value(reg::kHlsqControl4Reg), 0xfcfcfcfcu);
  CHECK_EQ(s.value(reg::kRbRenderControl0), 1);
  CHECK_EQ(s.value(reg::kGrasCntl), 1);
  CHECK_EQ(s.value(reg::kRbRenderControl1), 0);
  // FS outputs.
  CHECK_EQ(s.value(reg::kSpFsOutputCntl), 1u | 0xfcu << 5 | 0xfcu << 13);
  CHECK_EQ(s.value(reg::kSpFsOutputReg), c.outputs.color_regid[0]);
  CHECK_EQ(s.value(reg::kSpFsOutputReg + 1), 0xfc);
  CHECK_EQ(s.value(reg::kSpFsOutputReg + 7), 0xfc);
  CHECK_EQ(s.value(reg::kSpFsMrtReg), enums::a5xx_color_fmt::kRb5R8g8b8a8Unorm);
  CHECK_EQ(s.value(reg::kSpFsMrtReg + 1), 0);
  CHECK_EQ(s.value(reg::kRbFsOutputCntl), 1);
  // The closing writes, after the program.
  CHECK_EQ(s.value(reg::kHlsqUpdateCntl), 0x020fffff);
  CHECK_EQ(s.value(reg::kVpcGsSivCntl), 0xffff);
  CHECK_EQ(s.value(reg::kSpSpCntl), 0x10);
  CHECK(s.write_index(reg::kHlsqUpdateCntl) > s.packet_index(op::kCpLoadState4, 1));
  CHECK(s.write_index(reg::kHlsqUpdateCntl) > s.write_index(reg::kSpFsMrtReg));
}

StageState hand_stage(uint64_t address, uint32_t instrlen) {
  StageState s;
  s.present = true;
  s.address = address;
  s.instrlen = instrlen;
  s.full_footprint = 3;
  s.half_footprint = 1;
  s.branch_stack = 2;
  return s;
}

void test_placement_in_stream() {
  const adreno_ir3::ChipInfo chip = a530();
  Linkage l;
  GraphicsProgram p;
  p.linkage = &l;
  p.vs = hand_stage(kVsAddress, 40);
  p.fs = hand_stage(kFsAddress, 40);
  {
    List<uint32_t> words(g_arena);
    adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
    CHECK(emit_graphics_program(chip, out, p) == ProgramError::None);
    FakeAdrenoA5xxStream s;
    CHECK(s.decode(words.view()));
    // The VS runs from memory: INSTRLEN 0 in both registers, no BUFFER, offset 0; the FS is at 64 - 40.
    CHECK_EQ(s.value(reg::kHlsqVsCntl), 0);
    CHECK_EQ(s.value(reg::kHlsqVsInstrlen), 0);
    CHECK_EQ(field(s.value(reg::kSpVsCtrlReg0), 2, 1), 0);
    CHECK_EQ(field(s.value(reg::kHlsqVsConfig), 8, 7), 0);
    CHECK_EQ(s.value(reg::kSpVsObjStart), kVsAddress);
    CHECK_EQ(s.value(reg::kHlsqFsInstrlen), 40);
    CHECK_EQ(field(s.value(reg::kSpFsConfig), 8, 7), 24);
    CHECK_EQ(field(s.value(reg::kSpFsCtrlReg0), 2, 1), 1);
    const auto loads = s.packets(op::kCpLoadState4);
    CHECK_EQ(loads.size(), 1);
    if (loads.size() == 1) CHECK_EQ(field(loads[0]->payload[0], 18, 4), penum::a4xx_state_block::kSb4FsShader);
    // No varyings: VARYING clear, an empty map, everything disabled.
    CHECK_EQ(field(s.value(reg::kSpFsCtrlReg0), 16, 1), 0);
    CHECK_EQ(s.value(reg::kSpPrimitiveCntl), 0);
    CHECK_EQ(s.writes(reg::kSpVsOutReg), 0);
    CHECK_EQ(s.value(reg::kVpcVarDisable), 0xFFFFFFFFu);
    CHECK_EQ(s.value(reg::kVpcPack), 0xffu << 8);
  }
  {
    // Neither fits.
    p.vs.instrlen = 70;
    p.fs.instrlen = 65;
    List<uint32_t> words(g_arena);
    adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
    CHECK(emit_graphics_program(chip, out, p) == ProgramError::None);
    FakeAdrenoA5xxStream s;
    CHECK(s.decode(words.view()));
    CHECK_EQ(s.packets(op::kCpLoadState4).size(), 0);
    CHECK_EQ(s.value(reg::kHlsqFsInstrlen), 0);
    CHECK_EQ(s.value(reg::kSpFsObjStart), kFsAddress);
  }
  {
    // The code inline in the packet; four quads; private memory; textures.
    std::vector<uint32_t> code(32, 0);
    code[0] = 0x12345678;
    p.vs = hand_stage(kVsAddress, 1);
    p.vs.inline_code = ArrayView<const uint32_t>(code.data(), code.size());
    p.fs = hand_stage(kFsAddress, 2);
    p.fs.four_quads = true;
    p.fs.pixlod = true;
    p.fs.private_bytes_per_fiber = 100;
    p.fs.private_address = 0x50000000;
    List<uint32_t> words(g_arena);
    adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
    CHECK(emit_graphics_program(chip, out, p) == ProgramError::None);
    FakeAdrenoA5xxStream s;
    CHECK(s.decode(words.view()));
    const auto loads = s.packets(op::kCpLoadState4);
    CHECK_EQ(loads.size(), 2);
    if (loads.size() == 2) {
      CHECK_EQ(loads[0]->payload.size(), 3 + 32);
      CHECK_EQ(field(loads[0]->payload[0], 16, 2), penum::a4xx_state_src::kSs4Direct);
      CHECK_EQ(field(loads[0]->payload[0], 22, 10), 1);
      CHECK_EQ(loads[0]->payload[3], 0x12345678u);
    }
    CHECK_EQ(field(s.value(reg::kSpFsCtrlReg0), 3, 1), 1);    // FOUR_QUADS
    CHECK_EQ(field(s.value(reg::kSpFsCtrlReg0), 20, 1), 1);   // PIXLODENABLE
    CHECK_EQ(s.value(reg::kHlsqControl0Reg), 0x881);
    const adreno_ir3::PrivateMemory pm = adreno_ir3::private_memory(chip, 100, false).value();
    CHECK(pm.mem_size_per_item != 0 || pm.per_fiber_bytes != 0);
    CHECK_EQ(s.value(reg::kSpFsPvtMemParam), pm.mem_size_per_item | pm.stack_offset << 8);
    CHECK_EQ(s.value(reg::kSpFsPvtMemAddr), 0x50000000u);
    CHECK_EQ(s.value(reg::kSpFsPvtMemSize), pm.total_pvt_mem_size);
    CHECK_EQ(s.value(reg::kSpVsPvtMemAddr), 0);
  }
}

void test_refusals() {
  const adreno_ir3::ChipInfo chip = a530();
  Linkage l;
  GraphicsProgram good;
  good.linkage = &l;
  good.vs = hand_stage(kVsAddress, 4);
  good.fs = hand_stage(kFsAddress, 4);
  List<uint32_t> words(g_arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  auto refused = [&](const GraphicsProgram& p, ProgramError want) {
    CHECK(emit_graphics_program(chip, out, p) == want);
    CHECK_EQ(words.count(), 0);   // nothing written before the refusal
  };
  GraphicsProgram p = good;
  p.linkage = nullptr;
  refused(p, ProgramError::BadArgument);
  p = good;
  p.vs.present = false;
  refused(p, ProgramError::BadArgument);
  p = good;
  p.fs.address = kFsAddress + 16;
  refused(p, ProgramError::BadArgument);
  p = good;
  p.vs.instrlen = 0;
  refused(p, ProgramError::BadArgument);
  p = good;
  p.vs.instrlen = 0x400;
  refused(p, ProgramError::TooLarge);
  p = good;
  p.vs.full_footprint = 64;
  refused(p, ProgramError::BadArgument);
  p = good;
  p.vs.constlen = 6;
  refused(p, ProgramError::BadArgument);
  p = good;
  p.vs.constlen = 452;
  refused(p, ProgramError::TooLarge);
  p = good;
  p.vs.constlen = 448;
  p.fs.constlen = 68;   // 516 vec4 of the shared 512
  refused(p, ProgramError::TooLarge);
  p = good;
  p.fs.private_bytes_per_fiber = 64;   // no address
  refused(p, ProgramError::BadArgument);
  p = good;
  std::vector<uint32_t> short_code(31, 0);
  p.vs.inline_code = ArrayView<const uint32_t>(short_code.data(), short_code.size());
  refused(p, ProgramError::BadArgument);
  p = good;
  p.fs_values.face = 0xc8;   // a shared register
  refused(p, ProgramError::BadArgument);
  p = good;
  p.fs_values.frag_coord_mask = 0x4;   // z without the zw register
  refused(p, ProgramError::BadArgument);
  p = good;
  p.fs_values.ij_persp_pixel = 0xbf;   // r47.w: no room for j
  refused(p, ProgramError::BadArgument);
  p = good;
  p.fs_outputs.render_targets = 9;
  refused(p, ProgramError::BadArgument);
  p = good;
  p.fs_outputs.formats[0].sint = p.fs_outputs.formats[0].uint = true;
  refused(p, ProgramError::BadArgument);
  p = good;
  p.fs.private_bytes_per_fiber = 1u << 20;   // MEMSIZEPERITEM overflows
  p.fs.private_address = 0x50000000;
  refused(p, ProgramError::TooLarge);
  // A chip of another generation.
  const adreno_ir3::ChipInfo a630 = adreno_ir3::identify_gpu_id(630).value();
  CHECK(emit_graphics_program(a630, out, good) == ProgramError::BadArgument);
  CHECK_EQ(words.count(), 0);
  CHECK(emit_graphics_program(chip, out, good) == ProgramError::None);   // the same program is accepted for the A530
  // A full stream: the writer's failure is reported.
  List<uint32_t> tiny(g_arena);
  adreno_cs::StreamWriter failing(adreno_cs::Generation::A5xx, tiny);
  failing.reject(adreno_cs::WriterError::OutOfMemory);
  CHECK(emit_graphics_program(chip, failing, good) == ProgramError::Stream);
}

void test_binaries() {
  const adreno_ir3::ChipInfo chip = a530();
  gpu::ShaderBinary vs(g_arena), fs(g_arena);
  CHECK(compile(kVsText, vs));
  CHECK(compile(kFsText, fs));
  StageState st;
  CHECK(stage_from_binary(chip, vs, 0x1010, &st) == ProgramError::BadArgument);   // misaligned
  CHECK(stage_from_binary(chip, vs, 0, &st) == ProgramError::BadArgument);
  // A binary compiled for an A630.
  const adreno_ir3::ChipInfo a630 = adreno_ir3::identify_gpu_id(630).value();
  adreno_ir3::AdrenoIr3ShaderBackend backend(g_arena, a630);
  gpu::ShaderBinary other(g_arena);
  gpu::ShaderSource src;
  src.text = StringView(kVsText);
  CHECK(backend.compile(src, gpu::ShaderOptions(), other) == gpu::ShaderError::None);
  CHECK(stage_from_binary(chip, other, kVsAddress, &st) == ProgramError::BadArgument);
  CHECK(compile_shader(g_arena, a630, src, gpu::ShaderOptions(), other) == ProgramError::BadArgument);
  // The wrong stage for the readers, and room for too few entries.
  VertexOutput vo[2];
  FragmentInput fi[8];
  CHECK(!vertex_outputs_of(fs, ArrayView<VertexOutput>(vo, 2)).has_value());
  CHECK(!fragment_inputs_of(vs, ArrayView<FragmentInput>(fi, 8)).has_value());
  CHECK(!vertex_outputs_of(vs, ArrayView<VertexOutput>(vo, 2)).has_value());   // three outputs
  FragmentSystemValues v;
  FragmentOutputs o;
  CHECK(fragment_state_of(vs, &v, &o) == ProgramError::BadArgument);
  // Compile errors: a stage ir3 lacks, a parse error, an unsupported program.
  gpu::ShaderBinary bad(g_arena);
  gpu::ShaderSource cs;
  cs.stage = gpu::ShaderBackendStage::Compute;
  cs.text = StringView("COMP\n0: END\n");
  CHECK(compile_shader(g_arena, chip, cs, gpu::ShaderOptions(), bad) == ProgramError::Compile);
  CHECK(bad.message[0] != '\0');
  CHECK(!compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: FROB OUT[0], IN[0]\n1: END\n", bad));
  CHECK(!compile("FRAG\nDCL IN[0], FACE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", bad));
  // FS_COLOR0_WRITES_ALL_CBUFS: colour 0's registers feed every target.
  gpu::ShaderBinary all(g_arena);
  gpu::ShaderSource asrc;
  asrc.stage = gpu::ShaderBackendStage::Fragment;
  asrc.text = StringView("FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n");
  gpu::ShaderOptions three;
  three.color_targets = 3;
  CHECK(compile_shader(g_arena, chip, asrc, three, all) == ProgramError::None);
  o = FragmentOutputs();
  CHECK(fragment_state_of(all, &v, &o) == ProgramError::None);
  CHECK_EQ(o.color_regid[1], o.color_regid[0]);
  CHECK_EQ(o.color_regid[2], o.color_regid[0]);
  CHECK_EQ(o.color_regid[3], kNoRegister);
  // A texture-sampling FS sets PIXLODENABLE.
  gpu::ShaderBinary tex(g_arena);
  CHECK(compile("FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n", tex));
  CHECK(stage_from_binary(chip, tex, kFsAddress, &st) == ProgramError::None);
  CHECK(st.pixlod);
}

void test_linkage_modes() {
  const adreno_ir3::ChipInfo chip = a530();
  VertexOutput vs[5];
  vs[0].kind = OutputKind::Position;
  vs[0].regid = 0;
  vs[1].semantic = gcn::TgsiSemantic::Color;
  vs[1].regid = 4;
  vs[2].semantic = gcn::TgsiSemantic::Generic;
  vs[2].index = 2;
  vs[2].regid = 8;
  vs[3].kind = OutputKind::ClipDistance;
  vs[3].index = 0;
  vs[3].regid = 12;
  vs[3].mask = 0x3;
  vs[4].semantic = gcn::TgsiSemantic::Generic;
  vs[4].index = 5;   // read by no FS input: stream-out only
  vs[4].regid = 16;
  FragmentInput fs[2];
  fs[0].semantic = gcn::TgsiSemantic::Color;
  fs[0].location = 0;
  fs[1].semantic = gcn::TgsiSemantic::Generic;
  fs[1].index = 2;
  fs[1].location = 4;
  LinkOptions o;
  o.flat_shade_colors = true;
  o.sprite_coord_enable = 1u << 2;
  o.sprite_coord_upper_left = false;
  o.clip_plane_enable = 0x1;
  o.cull_distance_mask = 0x2;
  const StreamOutTarget targets[2] = {{4, 0, 4, 1, 16}, {2, 1, 2, 0, 0}};
  StreamOut so;
  so.targets = ArrayView<const StreamOutTarget>(targets, 2);
  so.strides[0] = 8;
  so.strides[1] = 32;
  o.stream_out = &so;
  Linkage l;
  CHECK(link_varyings(chip, ArrayView<const VertexOutput>(vs, 5), ArrayView<const FragmentInput>(fs, 2), o, &l) == ProgramError::None);
  for (uint32_t c = 0; c < 4; ++c) CHECK_EQ(l.interp[c], enums::a5xx_varying_interp_mode::kInterpFlat);
  CHECK_EQ(l.replace[4], 1);   // S
  CHECK_EQ(l.replace[5], 3);   // 1 - T
  CHECK_EQ(l.interp[6], enums::a5xx_varying_interp_mode::kInterpZero);
  CHECK_EQ(l.interp[7], enums::a5xx_varying_interp_mode::kInterpOne);
  CHECK_EQ(l.position_location, 8);
  CHECK_EQ(l.point_size_location, 0xff);
  CHECK_EQ(l.clip_location[0], 12);
  CHECK_EQ(l.clip_location[1], 0xff);
  CHECK_EQ(l.clip_mask, 1);
  CHECK_EQ(l.cull_mask, 2);
  // Stream-out: GENERIC[5] gets a location of its own (16), GENERIC[2].yz reuses the FS's location 4.
  CHECK_EQ(l.stream_targets, 2);
  CHECK_EQ(l.stream_location[0], 16);
  CHECK_EQ(l.stream_location[1], 5);
  CHECK_EQ(l.stride, 20);
  List<uint32_t> words(g_arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  GraphicsProgram p;
  p.vs = hand_stage(kVsAddress, 2);
  p.fs = hand_stage(kFsAddress, 2);
  p.linkage = &l;
  CHECK(emit_graphics_program(chip, out, p) == ProgramError::None);
  CHECK(emit_stream_out(out, l, so) == ProgramError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  CHECK_EQ(s.value(reg::kVpcVaryingInterpMode), 0x55u | 2u << 12 | 3u << 14);
  CHECK_EQ(s.value(reg::kVpcVaryingPsReplMode), 1u << 8 | 3u << 10);
  CHECK_EQ(s.value(reg::kGrasVsClCntl), 1u | 2u << 8);
  CHECK_EQ(s.value(reg::kVpcClipCntl), 3u | 12u << 8);
  CHECK_EQ(s.value(reg::kPcClipCntl), 3);
  const auto bunch = s.packets(op::kCpContextRegBunch);
  CHECK_EQ(bunch.size(), 1);
  if (bunch.size() == 1) {
    const std::vector<uint32_t>& b = bunch[0]->payload;
    // BUF_CNTL, 4 strides, WPTR reset, then VPC_SO_PROG entries 0 .. 9 (location 19 is the last).
    CHECK_EQ(b.size(), 2u * (1 + 4 + 1 + 10));
    if (b.size() == 2u * 16) {
      CHECK_EQ(b[0], reg::kVpcSoBufCntl);
      CHECK_EQ(b[1], 1u | 1u << 3 | 1u << 15);
      CHECK_EQ(b[2], reg::kVpcSoBufferStride);
      CHECK_EQ(b[3], 2);    // 8 bytes in dwords
      CHECK_EQ(b[4], reg::kVpcSoBufferStride + reg::kVpcSoArrayStride);
      CHECK_EQ(b[5], 8);
      CHECK_EQ(b[11], 1u << 16);   // VPC_SO_MAPPING_WPTR RESET
      CHECK_EQ(b[10], reg::kVpcSoMappingWptr);
      // Location 5 (B of entry 2): buffer 0, offset 0; location 6 (A of entry 3): buffer 0, offset 4.
      CHECK_EQ(b[12 + 2 * 2], reg::kVpcSoProg);
      CHECK_EQ(b[12 + 2 * 2 + 1], 1u << 23);
      CHECK_EQ(b[12 + 2 * 3 + 1], 1u << 11 | 1u << 2);
      // Locations 16-19 (entries 8, 9): buffer 1 from byte 16.
      CHECK_EQ(b[12 + 2 * 8 + 1], (1u << 11 | 1u << 0 | 4u << 2) | (1u << 23 | 1u << 12 | 5u << 14));
      CHECK_EQ(b[12 + 2 * 9 + 1], (1u << 11 | 1u << 0 | 6u << 2) | (1u << 23 | 1u << 12 | 7u << 14));
      CHECK_EQ(b[12 + 2 * 0 + 1], 0);
    }
  }
  // Refused linkage.
  Linkage bad;
  LinkOptions clip;
  clip.clip_plane_enable = 0x10;   // distance 4: no second clip output
  CHECK(link_varyings(chip, ArrayView<const VertexOutput>(vs, 5), ArrayView<const FragmentInput>(fs, 2), clip, &bad) == ProgramError::BadArgument);
  clip.clip_plane_enable = 0x4;    // distance 2: the output writes only 0-1
  CHECK(link_varyings(chip, ArrayView<const VertexOutput>(vs, 5), ArrayView<const FragmentInput>(fs, 2), clip, &bad) == ProgramError::BadArgument);
  FragmentInput far = fs[1];
  far.location = 125;
  CHECK(link_varyings(chip, ArrayView<const VertexOutput>(vs, 5), ArrayView<const FragmentInput>(&far, 1), LinkOptions(), &bad) == ProgramError::BadArgument);
  VertexOutput high = vs[2];
  high.regid = 0xbe;   // r47.z with four components
  CHECK(link_varyings(chip, ArrayView<const VertexOutput>(&high, 1), ArrayView<const FragmentInput>(fs, 2), LinkOptions(), &bad) == ProgramError::BadArgument);
  // Sixteen unfed vec4 inputs need 64 r0.x entries: more than the map holds.
  FragmentInput many[16];
  for (uint32_t i = 0; i < 16; ++i) {
    many[i].index = static_cast<uint8_t>(i);
    many[i].location = static_cast<uint8_t>(4 * i);
  }
  CHECK(link_varyings(chip, ArrayView<const VertexOutput>(vs, 1), ArrayView<const FragmentInput>(many, 16), LinkOptions(), &bad) == ProgramError::TooLarge);
  // Stream-out refusals.
  StreamOutTarget wrong[1] = {{4, 2, 3, 0, 0}};   // components 2-4
  StreamOut so2;
  so2.targets = ArrayView<const StreamOutTarget>(wrong, 1);
  so2.strides[0] = 16;
  LinkOptions with;
  with.stream_out = &so2;
  CHECK(link_varyings(chip, ArrayView<const VertexOutput>(vs, 5), ArrayView<const FragmentInput>(fs, 2), with, &bad) == ProgramError::BadArgument);
  wrong[0] = {3, 0, 4, 0, 0};   // the clip output writes x, y only
  CHECK(link_varyings(chip, ArrayView<const VertexOutput>(vs, 5), ArrayView<const FragmentInput>(fs, 2), with, &bad) == ProgramError::BadArgument);
  wrong[0] = {9, 0, 1, 0, 0};
  CHECK(link_varyings(chip, ArrayView<const VertexOutput>(vs, 5), ArrayView<const FragmentInput>(fs, 2), with, &bad) == ProgramError::BadArgument);
  wrong[0] = {4, 0, 1, 0, 0};
  CHECK(link_varyings(chip, ArrayView<const VertexOutput>(vs, 5), ArrayView<const FragmentInput>(fs, 2), with, &bad) == ProgramError::None);
  List<uint32_t> none(g_arena);
  adreno_cs::StreamWriter out2(adreno_cs::Generation::A5xx, none);
  CHECK(emit_stream_out(out2, bad, so) == ProgramError::BadArgument);    // a linkage of another target list
  so2.strides[0] = 0;
  CHECK(emit_stream_out(out2, bad, so2) == ProgramError::BadArgument);   // the buffer has no stride
  so2.strides[0] = 6;
  CHECK(emit_stream_out(out2, bad, so2) == ProgramError::BadArgument);   // not whole dwords
  so2.strides[0] = 16;
  wrong[0].byte_offset = 2048;
  CHECK(emit_stream_out(out2, bad, so2) == ProgramError::BadArgument);
  wrong[0].byte_offset = 2;
  CHECK(emit_stream_out(out2, bad, so2) == ProgramError::BadArgument);
  wrong[0].byte_offset = 0;
  wrong[0].buffer = 4;
  CHECK(emit_stream_out(out2, bad, so2) == ProgramError::BadArgument);
  CHECK_EQ(none.count(), 0);
}

void test_vertex_fetch() {
  const Optional<VertexFormat> f32 = vertex_format(StringView("R32G32B32A32_FLOAT"));
  CHECK(f32.has_value() && !f32->pure_integer);
  const Optional<VertexFormat> u8 = vertex_format(StringView("R8G8B8A8_UINT"));
  CHECK(u8.has_value() && u8->pure_integer);
  const Optional<VertexFormat> scaled = vertex_format(StringView("R8_USCALED"));
  CHECK(scaled.has_value() && !scaled->pure_integer && scaled->format == 0x05);
  CHECK(!vertex_format(StringView("Z16_UNORM")).has_value());   // no vertex form
  CHECK(!vertex_format(StringView("NOT_A_FORMAT")).has_value());

  const VertexBufferBinding buffers[2] = {{0x123400000ull, 4096, 32}, {0x80000000, 256, 4}};
  VertexElement el[3];
  el[0].buffer = 0;
  el[0].format = f32->format;
  el[0].swap = f32->swap;
  el[0].regid = 0;
  el[1].buffer = 0;
  el[1].offset = 16;
  el[1].format = u8->format;
  el[1].pure_integer = true;
  el[1].regid = 4;
  el[1].writemask = 0x3;
  el[2].buffer = 1;
  el[2].instanced = true;
  el[2].step_rate = 3;
  el[2].format = f32->format;
  el[2].regid = 8;
  VertexFetch f;
  f.buffers = ArrayView<const VertexBufferBinding>(buffers, 2);
  f.elements = ArrayView<const VertexElement>(el, 3);
  f.vertex_id = 12;
  f.instance_id = 13;
  List<uint32_t> words(g_arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  CHECK(emit_vertex_fetch(out, f) == ProgramError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  CHECK_EQ(s.value(reg::kVfdFetchBase), 0x23400000u);
  CHECK_EQ(s.value(reg::kVfdFetchBase + 1), 1);
  CHECK_EQ(s.value(reg::kVfdFetchSize), 4096);
  CHECK_EQ(s.value(reg::kVfdFetchStride), 32);
  CHECK_EQ(s.value(reg::kVfdFetchBase + 4), 0x80000000u);
  CHECK_EQ(s.value(reg::kVfdFetchStride + 4), 4);
  CHECK_EQ(s.value(reg::kVfdDecodeInstr), 0u | f32->format << 20 | f32->swap << 28 | 1u << 30 | 1u << 31);
  CHECK_EQ(s.value(reg::kVfdDecodeStepRate), 1);
  CHECK_EQ(s.value(reg::kVfdDecodeInstr + 2), 0u | 16u << 5 | u8->format << 20 | 1u << 30);
  CHECK_EQ(s.value(reg::kVfdDecodeInstr + 4), 1u | 1u << 17 | f32->format << 20 | 1u << 30 | 1u << 31);
  CHECK_EQ(s.value(reg::kVfdDecodeStepRate + 4), 3);
  CHECK_EQ(s.value(reg::kVfdDestCntlInstr), 0xFu);
  CHECK_EQ(s.value(reg::kVfdDestCntlInstr + 1), 0x3u | 4u << 4);
  CHECK_EQ(s.value(reg::kVfdDestCntlInstr + 2), 0xFu | 8u << 4);
  CHECK_EQ(s.value(reg::kVfdControl0), 3);
  CHECK_EQ(s.value(reg::kVfdControl1), 12u | 13u << 8 | 0xfc0000u);
  CHECK_EQ(s.value(reg::kVfdControl2), 0xfcfc);
  CHECK_EQ(s.value(reg::kVfdControl3), 0xfcfc);
  CHECK_EQ(s.value(reg::kVfdControl4), 0xfc);
  CHECK_EQ(s.value(reg::kVfdControl5), 0);
  // Refused.
  List<uint32_t> none(g_arena);
  adreno_cs::StreamWriter out2(adreno_cs::Generation::A5xx, none);
  VertexElement bad[1] = {el[0]};
  VertexFetch g = f;
  g.elements = ArrayView<const VertexElement>(bad, 1);
  bad[0].buffer = 2;
  CHECK(emit_vertex_fetch(out2, g) == ProgramError::BadArgument);
  bad[0] = el[0];
  bad[0].offset = 4096;
  CHECK(emit_vertex_fetch(out2, g) == ProgramError::BadArgument);
  bad[0] = el[2];
  bad[0].step_rate = 0;
  CHECK(emit_vertex_fetch(out2, g) == ProgramError::BadArgument);
  bad[0] = el[0];
  bad[0].writemask = 0;
  CHECK(emit_vertex_fetch(out2, g) == ProgramError::BadArgument);
  bad[0] = el[0];
  bad[0].regid = 0xbd;   // r47.y with four components
  CHECK(emit_vertex_fetch(out2, g) == ProgramError::BadArgument);
  bad[0] = el[0];
  bad[0].swap = 4;
  CHECK(emit_vertex_fetch(out2, g) == ProgramError::BadArgument);
  g = f;
  g.vertex_id = 0xc0;
  CHECK(emit_vertex_fetch(out2, g) == ProgramError::BadArgument);
  const VertexBufferBinding null_buffer[1] = {{0, 16, 4}};
  g = f;
  g.buffers = ArrayView<const VertexBufferBinding>(null_buffer, 1);
  g.elements = ArrayView<const VertexElement>(el, 1);
  CHECK(emit_vertex_fetch(out2, g) == ProgramError::BadArgument);
  std::vector<VertexElement> too_many(33, el[0]);
  g = f;
  g.elements = ArrayView<const VertexElement>(too_many.data(), too_many.size());
  CHECK(emit_vertex_fetch(out2, g) == ProgramError::TooLarge);
  CHECK_EQ(none.count(), 0);
}

void test_compute() {
  const adreno_ir3::ChipInfo chip = a530();
  ComputeProgram c;
  c.cs = hand_stage(0x60000000, 10);
  c.cs.constlen = 16;
  c.cs.ssbo = true;
  c.work_group_id = 0;
  c.local_id = 4;
  {
    List<uint32_t> words(g_arena);
    adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
    CHECK(emit_compute_program(chip, out, c) == ProgramError::None);
    FakeAdrenoA5xxStream s;
    CHECK(s.decode(words.view()));
    CHECK_EQ(s.value(reg::kHlsqCsConfig), 1);
    CHECK_EQ(s.value(reg::kSpCsConfig), 1);
    CHECK_EQ(s.value(reg::kHlsqCsCntl), 10u << 1 | 1u);
    CHECK_EQ(s.value(reg::kHlsqCsConstlen), 4);
    CHECK_EQ(s.value(reg::kHlsqCsInstrlen), 10);
    CHECK_EQ(field(s.value(reg::kSpCsCtrlReg0), 2, 1), 1);
    CHECK_EQ(s.value(reg::kSpCsObjStart), 0x60000000u);
    CHECK_EQ(s.value(reg::kHlsqCsCntl0), 0u | 0xfcu << 8 | 0xfcu << 16 | 4u << 24);
    CHECK_EQ(s.value(reg::kHlsqCsCntl1), 0);
    CHECK_EQ(s.value(reg::kHlsqControl0Reg), 0x880);
    const auto loads = s.packets(op::kCpLoadState4);
    CHECK_EQ(loads.size(), 1);
    if (loads.size() == 1) {
      CHECK_EQ(field(loads[0]->payload[0], 18, 4), penum::a4xx_state_block::kSb4CsShader);
      CHECK_EQ(field(loads[0]->payload[0], 22, 10), 10);
    }
    CHECK_EQ(s.value(reg::kHlsqUpdateCntl), 0x1f00000);
    CHECK(s.write_index(reg::kHlsqUpdateCntl) > s.packet_index(op::kCpLoadState4));
  }
  {
    // Longer than 32 units: from memory.
    ComputeProgram big = c;
    big.cs.instrlen = 33;
    big.cs.four_quads = true;
    List<uint32_t> words(g_arena);
    adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
    CHECK(emit_compute_program(chip, out, big) == ProgramError::None);
    FakeAdrenoA5xxStream s;
    CHECK(s.decode(words.view()));
    CHECK_EQ(s.packets(op::kCpLoadState4).size(), 0);
    CHECK_EQ(s.value(reg::kHlsqCsInstrlen), 0);
    CHECK_EQ(s.value(reg::kHlsqCsCntl), 1);
    CHECK_EQ(s.value(reg::kHlsqControl0Reg), 0x884);
  }
  List<uint32_t> none(g_arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, none);
  ComputeProgram bad = c;
  bad.cs.constlen = 196;
  CHECK(emit_compute_program(chip, out, bad) == ProgramError::TooLarge);
  bad = c;
  bad.local_id = 0xbe;   // r47.z: x, y, z do not fit
  CHECK(emit_compute_program(chip, out, bad) == ProgramError::BadArgument);
  bad = c;
  bad.cs.present = false;
  CHECK(emit_compute_program(chip, out, bad) == ProgramError::BadArgument);
  CHECK(emit_compute_program(adreno_ir3::identify_gpu_id(630).value(), out, c) == ProgramError::BadArgument);
  CHECK_EQ(none.count(), 0);
  CHECK(program_error_name(ProgramError::TooLarge)[0] == 't');
}

}  // namespace

int main() {
  test_ir3_chip();
  test_placement();
  test_compiled_program();
  test_placement_in_stream();
  test_refusals();
  test_binaries();
  test_linkage_modes();
  test_vertex_fetch();
  test_compute();
  if (g_failed != 0) {
    printf("AdrenoA5xxProgramTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxProgramTest: all passed\n");
  return 0;
}
