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

// Host test of the A3xx program state (AdrenoA3xxProgram) against docs/Hardware/Qualcomm/AdrenoA3xx.md 11.3 and 16: the BUFFER / CACHE decision in
// all four cases with the FS code offset, every program register worked out by hand from the field table for a linked pair (varyings by semantic,
// flat shading, an unwritten input read as 0.0, the packed slots), point sprites with both origins, the colour outputs per render-target format
// (alpha-only w, integer UINT/SINT, half precision, the FS output-format exceptions), dual-source blending, CONSTMODE and the FS constant offset,
// the emitted stream (registers and CP_LOAD_STATE in BUFFER mode, none in CACHE mode, VFD_PERFCOUNTER0_SELECT after each load), the binning-pass
// program, every refusal, and shaders compiled by the real ir3 compiler for an A320 linked end to end.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA3xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::A3xxStream;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;
using gcn::TgsiSemantic;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_alloc(64ull << 20);

struct Stream {
  List<uint32_t> words{g_alloc};
  StreamWriter out{Generation::A3xx, words};
  A3xxStream decode() const {
    std::vector<uint32_t> copy;
    for (const uint32_t w : words.view()) copy.push_back(w);
    return A3xxStream(copy);
  }
};

ShaderVarying varying(TgsiSemantic s, uint8_t index, uint8_t mask, uint16_t location, bool flat = false) {
  ShaderVarying v;
  v.semantic = s;
  v.index = index;
  v.mask = mask;
  v.location = location;
  v.flat = flat;
  return v;
}

ShaderInfo sample_vs() {
  ShaderInfo vs;
  vs.address = 0x1000;
  vs.instrlen = 4;
  vs.full_footprint = 3;
  vs.constlen = 8;
  vs.position_regid = 4;
  vs.input_components = 4;
  vs.varyings[0] = varying(TgsiSemantic::Generic, 0, 0xf, 8);
  vs.varyings[1] = varying(TgsiSemantic::Color, 0, 0x7, 12);
  vs.varyings[2] = varying(TgsiSemantic::Generic, 1, 0x3, 16);
  vs.varying_count = 3;
  return vs;
}

ShaderInfo sample_fs() {
  ShaderInfo fs;
  fs.fragment = true;
  fs.address = 0x2000;
  fs.instrlen = 2;
  fs.full_footprint = 2;
  fs.constlen = 4;
  fs.varyings[0] = varying(TgsiSemantic::Generic, 0, 0x3, 8);
  fs.varyings[1] = varying(TgsiSemantic::Color, 0, 0x7, 12);
  fs.varyings[2] = varying(TgsiSemantic::Generic, 5, 0xf, 16);
  fs.varying_count = 3;
  fs.varying_end = 20;
  fs.ij_persp_center = 0;
  fs.color_regid[0] = 4;
  return fs;
}

ProgramOptions one_target(Format f) {
  ProgramOptions o;
  o.targets[0].format = f;
  o.target_count = 1;
  return o;
}

void test_storage() {
  InstructionStorage s;
  CHECK(plan_instruction_storage(10, 20, &s) && s.vs_mode == InstructionMode::Buffer && s.fs_mode == InstructionMode::Buffer && s.vs_size == 10 &&
        s.fs_size == 20 && s.fs_offset == 108);
  CHECK(plan_instruction_storage(64, 64, &s) && s.vs_mode == InstructionMode::Buffer && s.fs_mode == InstructionMode::Buffer && s.fs_offset == 64);
  // FS below 112: FS BUFFER, VS CACHE with 256 - fs_len.
  CHECK(plan_instruction_storage(100, 50, &s) && s.vs_mode == InstructionMode::Cache && s.fs_mode == InstructionMode::Buffer && s.vs_size == 206 &&
        s.fs_size == 50 && s.fs_offset == 78);
  // FS 112 or more, VS below: VS BUFFER, FS CACHE with 256 - vs_len at 256 - fs_size.
  CHECK(plan_instruction_storage(50, 120, &s) && s.vs_mode == InstructionMode::Buffer && s.fs_mode == InstructionMode::Cache && s.vs_size == 50 &&
        s.fs_size == 206 && s.fs_offset == 50);
  CHECK(plan_instruction_storage(112, 112, &s) && s.vs_mode == InstructionMode::Cache && s.fs_mode == InstructionMode::Cache && s.vs_size == 192 &&
        s.fs_size == 192 && s.fs_offset == 64);
  CHECK(!plan_instruction_storage(0, 4, &s) && !plan_instruction_storage(4, 0, &s) && !plan_instruction_storage(256, 1, &s) &&
        !plan_instruction_storage(1, 256, &s));
}

void test_link_registers() {
  const ShaderInfo vs = sample_vs();
  const ShaderInfo fs = sample_fs();
  ProgramOptions o = one_target(Format::R8g8b8a8Unorm);
  o.flat_shade_colors = true;
  ProgramState p;
  CHECK(link_program(vs, fs, o, &p) == ProgramError::None);
  CHECK(p.storage.vs_mode == InstructionMode::Buffer && p.storage.fs_mode == InstructionMode::Buffer && p.storage.fs_offset == 126);
  CHECK(!p.constmode && p.varying_components == 12 && p.stride_in_vpc == 3 && !p.writes_point_size);
  // GENERIC[0] (xy read): slots 0-1 smooth; COLOR[0] flat: slots 4-6 mode 1 and flat bits; GENERIC[5] unwritten: slots 8-11 constant 0.0.
  CHECK(p.interp[0] == 0x00aa1500 && p.interp[1] == 0 && p.interp[2] == 0 && p.interp[3] == 0);
  CHECK(p.flat_shade[0] == 0x70 && p.flat_shade[1] == 0);
  CHECK(p.ps_repl[0] == 0);
  CHECK(p.linked == 2);
  CHECK(p.vs_out[0] == 0x0e0c0608 && p.vs_out[1] == 0);   // A: r2.x mask xy, B: r3.x mask xyz
  CHECK(p.vs_vpc_dst[0] == 0x0c08 && p.vs_vpc_dst[1] == 0);
  CHECK(p.hlsq_control[0] == 0x20000250 && p.hlsq_control[1] == 0xfcfc0100 && p.hlsq_control[2] == 0x7c0003f0 && p.hlsq_control[3] == 0xfcfcfc00);
  CHECK(p.hlsq_vs_control == 0x04000008 && p.hlsq_fs_control == 0x02080004);
  CHECK(p.sp_ctrl == 0x00100000);
  CHECK(p.vs_ctrl0 == 0x04200c02 && p.vs_ctrl1 == 0x04001c08 && p.vs_param == 0x00c0fc04);
  CHECK(p.fs_ctrl0 == 0x02340802 && p.fs_ctrl1 == 0x3f100c04 && p.fs_obj_offset == 0xfc800000);
  CHECK(p.fs_output == 0 && p.output_count == 1);
  CHECK(p.fs_mrt[0] == 4 && p.fs_mrt[1] == 0xfc && p.fs_mrt[2] == 0xfc && p.fs_mrt[3] == 0xfc);
  CHECK(p.fs_image_output[0] == enums::a3xx_color_fmt::kRbR8g8b8a8Unorm && p.fs_image_output[1] == 0);
  CHECK(p.vpc_attr == 0x1000100c && p.vpc_pack == 0x000c0c00);

  // A VS without a position: POSREGID r0.x (16). Point size: PSIZEREGID and VPC_ATTR.PSIZE.
  ShaderInfo vs2 = vs;
  vs2.position_regid = kRegidNone;
  vs2.point_size_regid = 20;
  CHECK(link_program(vs2, fs, o, &p) == ProgramError::None);
  CHECK(reg::kSpVsParamReg_Posregid.take(p.vs_param) == 0 && reg::kSpVsParamReg_Psizeregid.take(p.vs_param) == 20 && p.writes_point_size &&
        reg::kVpcAttr_Psize.take(p.vpc_attr) == 1);
  // Flat declared by the shader without the shade model; no flat colours otherwise.
  ShaderInfo fs2 = fs;
  fs2.varyings[0].flat = true;
  CHECK(link_program(vs, fs2, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::None && p.flat_shade[0] == 0x3 && (p.interp[0] & 0xff00) == 0 &&
        (p.interp[0] & 0xf) == 0x5);
  // Depth output, gl_FragCoord, face, LOD derivatives.
  fs2 = fs;
  fs2.depth_regid = 8;
  fs2.frag_coord_regid = 12;
  fs2.face_regid = 16;
  fs2.uses_lod_derivatives = true;
  CHECK(link_program(vs, fs2, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::None);
  CHECK(p.fs_output == (reg::kSpFsOutputReg_DepthEnable.place(1) | reg::kSpFsOutputReg_DepthRegid.place(8)));
  CHECK(reg::kHlsqControl1Reg_Fragcoordxyregid.take(p.hlsq_control[1]) == 12 && reg::kHlsqControl1Reg_Fragcoordzwregid.take(p.hlsq_control[1]) == 14);
  CHECK(reg::kHlsqControl2Reg_Facenessregid.take(p.hlsq_control[2]) == 16);
  CHECK(reg::kSpFsCtrlReg0_Pixlodenable.take(p.fs_ctrl0) == 1 && reg::kSpFsCtrlReg1_Initialoutstanding.take(p.fs_ctrl1) == 3);
}

void test_sprites_and_targets() {
  const ShaderInfo vs = sample_vs();
  ShaderInfo fs = sample_fs();
  fs.varying_count = 1;   // only GENERIC[0] (xy) at location 8
  fs.varying_end = 10;
  ProgramOptions o = one_target(Format::R8g8b8a8Unorm);
  o.sprite_coord_enable = 1;
  o.sprite_origin_lower_left = true;
  ProgramState p;
  CHECK(link_program(vs, fs, o, &p) == ProgramError::None);
  // x = S, y = 1 - T, z = constant 0.0, w = constant 1.0; the sprite input is not linked to a VS output.
  CHECK(p.ps_repl[0] == 0xd && p.interp[0] == 0xe0 && p.linked == 0 && p.flat_shade[0] == 0);
  o.sprite_origin_lower_left = false;
  CHECK(link_program(vs, fs, o, &p) == ProgramError::None && p.ps_repl[0] == 0x9);

  // Colour outputs per format.
  fs = sample_fs();
  struct Case {
    Format format;
    uint32_t mrt, image;
  } cases[] = {
      {Format::A8Unorm, 7, 20},                                     // alpha-only: the w component
      {Format::R8g8b8a8Uint, 4 | 1u << 11, 10},                     // UINT
      {Format::R16g16Sint, 4 | 1u << 10, 41},                       // SINT
      {Format::R8g8b8a8Srgb, 4, 27},                                // sRGB: RB_R16G16B16A16_FLOAT
      {Format::R16Float, 4, 27},
      {Format::R16g16Float, 4, 27},
      {Format::R11g11b10Float, 4, 27},
      {Format::L8Unorm, 4, 8},                                      // L8: RB_R8G8B8A8_UNORM
      {Format::B5g6r5Unorm, 4, 0},
  };
  for (const Case& c : cases) {
    CHECK(link_program(vs, fs, one_target(c.format), &p) == ProgramError::None);
    CHECK(p.fs_mrt[0] == c.mrt && p.fs_image_output[0] == c.image);
  }
  // Half precision output (regid bit 8).
  fs.color_regid[0] = 0x104;
  CHECK(link_program(vs, fs, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::None && p.fs_mrt[0] == (4u | 1u << 8));
  // Four targets with a hole; MRT = count - 1.
  fs = sample_fs();
  fs.color_regid[1] = 8;
  fs.color_regid[3] = 16;
  ProgramOptions four;
  four.target_count = 4;
  four.targets[0].format = Format::R8g8b8a8Unorm;
  four.targets[1].format = Format::R16g16b16a16Float;
  four.targets[2].format = Format::Count;
  four.targets[3].format = Format::R32Float;
  CHECK(link_program(vs, fs, four, &p) == ProgramError::None && p.output_count == 4 && reg::kSpFsOutputReg_Mrt.take(p.fs_output) == 3);
  CHECK(p.fs_mrt[1] == 8 && p.fs_mrt[2] == 0xfc && p.fs_mrt[3] == 16 && p.fs_image_output[1] == 0x1b && p.fs_image_output[2] == 0);
  // Dual-source blending: one more output, COLOR[1], with target 0's format.
  ProgramOptions dual = one_target(Format::R8g8b8a8Unorm);
  dual.dual_source = true;
  CHECK(link_program(vs, fs, dual, &p) == ProgramError::None && p.output_count == 2 && reg::kSpFsOutputReg_Mrt.take(p.fs_output) == 1);
  CHECK(p.fs_mrt[1] == 8 && p.fs_image_output[1] == p.fs_image_output[0]);
}

void test_constmode_and_cache() {
  ShaderInfo vs = sample_vs();
  ShaderInfo fs = sample_fs();
  vs.constlen = 200;
  fs.constlen = 100;
  ProgramState p;
  CHECK(link_program(vs, fs, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::None && p.constmode);
  CHECK(reg::kHlsqControl0Reg_Constmode.take(p.hlsq_control[0]) == 1 && reg::kSpSpCtrlReg_Constmode.take(p.sp_ctrl) == 1);
  CHECK(reg::kSpFsObjOffsetReg_Constobjectoffset.take(p.fs_obj_offset) == 200 && reg::kSpVsCtrlReg1_Constmaxid.take(p.vs_ctrl1) == 199);
  // Both in CACHE mode: no loads, CACHEINVALID set, sizes 192.
  vs = sample_vs();
  fs = sample_fs();
  vs.instrlen = 120;
  fs.instrlen = 120;
  CHECK(link_program(vs, fs, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::None);
  CHECK(reg::kSpVsCtrlReg0_Instrbuffermode.take(p.vs_ctrl0) == 0 && reg::kSpVsCtrlReg0_Cacheinvalid.take(p.vs_ctrl0) == 1 &&
        reg::kSpVsCtrlReg0_Length.take(p.vs_ctrl0) == 192 && reg::kSpFsCtrlReg0_Length.take(p.fs_ctrl0) == 192 &&
        reg::kSpFsObjOffsetReg_Shaderobjoffset.take(p.fs_obj_offset) == 64);
  Stream s;
  emit_program(s.out, p, false);
  const A3xxStream d = s.decode();
  CHECK(s.out.ok() && d.error.empty() && d.packets(pkt::kOpLoadState).empty() && d.reg(reg::kSpVsObjStartReg) == 0x1000 &&
        d.reg(reg::kSpFsObjStartReg) == 0x2000 && d.reg(reg::kSpVsLengthReg) == 120 && d.reg(reg::kSpFsLengthReg) == 120);
}

void test_emission() {
  const ShaderInfo vs = sample_vs();
  const ShaderInfo fs = sample_fs();
  ProgramOptions o = one_target(Format::R8g8b8a8Unorm);
  o.flat_shade_colors = true;
  ProgramState p;
  CHECK(link_program(vs, fs, o, &p) == ProgramError::None);
  {
    Stream s;
    emit_program(s.out, p, false);
    CHECK(s.out.ok());
    const A3xxStream d = s.decode();
    CHECK(d.error.empty());
    CHECK(d.reg(reg::kHlsqControl0Reg) == p.hlsq_control[0] && d.reg(reg::kHlsqControl3Reg) == p.hlsq_control[3] &&
          d.reg(reg::kHlsqVsControlReg) == p.hlsq_vs_control && d.reg(reg::kHlsqFsControlReg) == p.hlsq_fs_control);
    CHECK(d.reg(reg::kSpSpCtrlReg) == 0x00100000);
    CHECK(d.reg(reg::kSpVsCtrlReg0) == p.vs_ctrl0 && d.reg(reg::kSpVsCtrlReg1) == p.vs_ctrl1 && d.reg(reg::kSpVsParamReg) == p.vs_param);
    CHECK(d.reg(reg::kSpVsOut.at(0)) == 0x0e0c0608 && d.reg(reg::kSpVsOut.at(7)) == 0 && d.reg(reg::kSpVsVpcDst.at(0)) == 0x0c08);
    CHECK(d.reg(reg::kSpVsObjOffsetReg) == 0 && d.reg(reg::kSpVsObjStartReg) == 0x1000 && d.reg(reg::kSpVsLengthReg) == 4);
    CHECK(d.reg(reg::kSpFsCtrlReg0) == p.fs_ctrl0 && d.reg(reg::kSpFsCtrlReg1) == p.fs_ctrl1 && d.reg(reg::kSpFsObjOffsetReg) == p.fs_obj_offset &&
          d.reg(reg::kSpFsObjStartReg) == 0x2000 && d.reg(reg::kSpFsLengthReg) == 2);
    CHECK(d.reg(reg::kSpFsFlatShadModeReg0) == 0x70 && d.reg(reg::kSpFsFlatShadModeReg1) == 0 && d.reg(reg::kSpFsOutputReg) == 0);
    CHECK(d.reg(reg::kSpFsMrt.at(0)) == 4 && d.reg(reg::kSpFsMrt.at(3)) == 0xfc && d.reg(reg::kSpFsImageOutput.at(0)) == 8);
    CHECK(d.reg(reg::kVpcAttr) == 0x1000100c && d.reg(reg::kVpcPack) == 0x000c0c00 && d.reg(reg::kVpcVaryingInterpMode.at(0)) == 0x00aa1500 &&
          d.reg(reg::kVpcVaryingPsReplMode.at(0)) == 0);
    // BUFFER mode: VS then FS loaded indirectly, each followed by VFD_PERFCOUNTER0_SELECT = 0.
    const auto loads = d.packets(pkt::kOpLoadState);
    CHECK(loads.size() == 2);
    if (loads.size() == 2) {
      CHECK(loads[0] == std::vector<uint32_t>({4u << 16 | 4u << 19 | 4u << 22, 0x1000}));
      CHECK(loads[1] == std::vector<uint32_t>({4u << 16 | 6u << 19 | 2u << 22, 0x2000}));
    }
    const int first = d.packet_index(pkt::kOpLoadState);
    const int second = d.packet_index(pkt::kOpLoadState, first + 1);
    CHECK(first >= 0 && d.steps[first + 1].kind == drivertest::A3xxStep::Kind::Write && d.steps[first + 1].reg == reg::kVfdPerfcounter0Select &&
          d.steps[first + 1].value == 0);
    CHECK(second > first && d.steps[second + 1].reg == reg::kVfdPerfcounter0Select);
    CHECK(d.write_count(reg::kVfdPerfcounter0Select) == 2);
  }
  {
    // The binning-pass program: the VS alone.
    Stream s;
    emit_program(s.out, p, true);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.error.empty());
    CHECK(d.reg(reg::kSpSpCtrlReg) == (0x00100000u | 1u << 19));
    CHECK(d.reg(reg::kSpFsLengthReg) == 0 && d.reg(reg::kSpFsCtrlReg0) == 2 && d.reg(reg::kSpFsCtrlReg1) == 0 && d.reg(reg::kSpFsObjOffsetReg) == (128u << 16));
    CHECK(d.reg(reg::kVpcAttr) == 0x10001000 && d.reg(reg::kVpcPack) == 0);
    CHECK(d.reg(reg::kSpVsCtrlReg0) == p.vs_ctrl0 && d.reg(reg::kSpVsObjStartReg) == 0x1000);
    CHECK(!d.has(reg::kSpFsMrt.at(0)) && !d.has(reg::kSpFsObjStartReg) && !d.has(reg::kVpcVaryingInterpMode.at(0)));
    const auto loads = d.packets(pkt::kOpLoadState);
    CHECK(loads.size() == 1 && loads[0][1] == 0x1000);
  }
  {
    ShaderInfo vs2 = vs;
    vs2.point_size_regid = 20;
    ProgramState q;
    CHECK(link_program(vs2, fs, o, &q) == ProgramError::None);
    Stream s;
    emit_program(s.out, q, true);
    CHECK(s.decode().reg(reg::kVpcAttr) == (0x10001000u | 1u << 9));
  }
  // Loads: refusals.
  Stream bad;
  emit_shader_load(bad.out, ShaderStage::Vertex, 0x1010, 4);
  CHECK(!bad.out.ok());
  Stream bad2;
  emit_shader_load(bad2.out, ShaderStage::Fragment, 0x1000, 0);
  CHECK(!bad2.out.ok());
  Stream bad3;
  emit_program(bad3.out, ProgramState(), false);
  CHECK(!bad3.out.ok() && bad3.words.count() == 0);
}

void test_refusals() {
  const ShaderInfo vs = sample_vs();
  const ShaderInfo fs = sample_fs();
  ProgramState p;
  CHECK(link_program(fs, fs, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::BadShader);
  CHECK(link_program(vs, vs, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::BadShader);
  ShaderInfo big = vs;
  big.constlen = 257;
  CHECK(link_program(big, fs, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::TooManyConstants);
  ShaderInfo empty = vs;
  empty.instrlen = 0;
  CHECK(link_program(empty, fs, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::NoInstructionSpace);
  ProgramOptions five = one_target(Format::R8g8b8a8Unorm);
  five.target_count = 5;
  CHECK(link_program(vs, fs, five, &p) == ProgramError::BadTarget);
  CHECK(link_program(vs, fs, one_target(Format::R8Snorm), &p) == ProgramError::BadTarget);       // not renderable
  CHECK(link_program(vs, fs, one_target(Format::Z24x8Unorm), &p) == ProgramError::BadTarget);    // depth goes through RB_DEPTH_INFO
  ProgramOptions dual = one_target(Format::R8g8b8a8Unorm);
  dual.dual_source = true;
  dual.target_count = 2;
  CHECK(link_program(vs, fs, dual, &p) == ProgramError::BadTarget);
  // 17 linked varyings.
  ShaderInfo vs17 = vs, fs17 = fs;
  vs17.varying_count = fs17.varying_count = 17;
  for (uint8_t i = 0; i < 17; ++i) {
    vs17.varyings[i] = varying(TgsiSemantic::Generic, i, 0x1, static_cast<uint16_t>(4 + 4 * i));
    fs17.varyings[i] = varying(TgsiSemantic::Generic, i, 0x1, static_cast<uint16_t>(8 + i));
  }
  fs17.varying_end = 8 + 17;
  CHECK(link_program(vs17, fs17, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::TooManyVaryings);
  // More components than TOTALVSOUTVAR (5 bits) holds, and past the 64 slots.
  ShaderInfo wide = fs;
  wide.varying_count = 1;
  wide.varyings[0] = varying(TgsiSemantic::Generic, 0, 0xf, 8 + 28);
  wide.varying_end = 8 + 32;
  CHECK(link_program(vs, wide, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::TooManyVaryings);
  wide.varying_end = 8 + 65;
  CHECK(link_program(vs, wide, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::TooManyVaryings);
  ShaderInfo low = fs;
  low.varyings[0].location = 4;   // below the reserved locations
  CHECK(link_program(vs, low, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::BadShader);
  CHECK(strcmp(program_error_name(ProgramError::TooManyVaryings), "too many varyings") == 0);
}

struct Compiled {
  explicit Compiled(allocators::IAllocator& a) : bin(a) {}
  gpu::ShaderBinary bin;
};

bool compile(const adreno_ir3::ChipInfo& chip, const char* text, gpu::ShaderBackendStage stage, Compiled& out) {
  adreno_ir3::AdrenoIr3ShaderBackend backend(g_alloc, chip);
  gpu::ShaderSource src;
  src.stage = stage;
  src.text = StringView(text);
  return backend.compile(src, gpu::ShaderOptions(), out.bin) == gpu::ShaderError::None;
}

void test_compiled() {
  const adreno_ir3::ChipInfo a320 = adreno_ir3::identify_gpu_id(320).value();
  const char* vs_text = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\n"
                        "0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[1]\n2: MOV OUT[2].xy, IN[1].yxxx\n3: END\n";
  const char* fs_text = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], CONSTANT\nDCL OUT[0], COLOR\n"
                        "0: ADD OUT[0], IN[0], IN[1].xyxy\n1: END\n";
  Compiled vsc(g_alloc), fsc(g_alloc);
  CHECK(compile(a320, vs_text, gpu::ShaderBackendStage::Vertex, vsc));
  CHECK(compile(a320, fs_text, gpu::ShaderBackendStage::Fragment, fsc));
  ShaderInfo vs, fs;
  CHECK(shader_info_from(vsc.bin.metadata, 0x10000, &vs) == ProgramError::None);
  CHECK(shader_info_from(fsc.bin.metadata, 0x20000, &fs) == ProgramError::None);
  CHECK(!vs.fragment && fs.fragment);
  CHECK(vs.instrlen == vsc.bin.metadata.target[adreno_ir3::kTargetInstrlen] && vs.instrlen * 32 <= vsc.bin.code.size());
  CHECK(vs.position_regid == vsc.bin.metadata.target[adreno_ir3::kTargetPosition] && vs.position_regid != kRegidNone);
  CHECK(vs.input_components == 8 && vs.varying_count == 2);
  CHECK(fs.varying_count == 2 && fs.varyings[0].location == 8 && fs.varyings[0].mask == 0xf && fs.varyings[1].location == 12 &&
        fs.varyings[1].mask == 0x3 && fs.varyings[1].flat && !fs.varyings[0].flat);
  CHECK(fs.varying_end == 14 && fs.ij_persp_center == 0 && fs.color_regid[0] != kRegidNone);
  ProgramState p;
  CHECK(link_program(vs, fs, one_target(Format::R8g8b8a8Unorm), &p) == ProgramError::None);
  CHECK(p.linked == 2 && p.varying_components == 6 && p.stride_in_vpc == 2);
  // Output A: GENERIC[0]'s registers, mask xyzw, at location 8; B: GENERIC[1]'s, mask xy, at 12.
  CHECK(reg::kSpVsOut_ARegid.take(p.vs_out[0]) == vs.varyings[0].location && reg::kSpVsOut_ACompmask.take(p.vs_out[0]) == 0xf);
  CHECK(reg::kSpVsOut_BRegid.take(p.vs_out[0]) == vs.varyings[1].location && reg::kSpVsOut_BCompmask.take(p.vs_out[0]) == 0x3);
  CHECK(p.vs_vpc_dst[0] == (8u | 12u << 8));
  CHECK(p.flat_shade[0] == 0x30 && p.interp[0] == 0x500);   // GENERIC[1] (CONSTANT): slots 4 and 5 flat
  CHECK(reg::kSpFsMrt_Regid.take(p.fs_mrt[0]) == fs.color_regid[0]);
  Stream s;
  emit_program(s.out, p, false);
  CHECK(s.out.ok() && s.decode().packets(pkt::kOpLoadState).size() == 2);
  // Refusals: another generation, a misaligned or zero address.
  const adreno_ir3::ChipInfo a530 = adreno_ir3::identify_gpu_id(530).value();
  Compiled other(g_alloc);
  CHECK(compile(a530, vs_text, gpu::ShaderBackendStage::Vertex, other));
  ShaderInfo x;
  CHECK(shader_info_from(other.bin.metadata, 0x10000, &x) == ProgramError::BadShader);
  CHECK(shader_info_from(vsc.bin.metadata, 0x10010, &x) == ProgramError::BadShader);
  CHECK(shader_info_from(vsc.bin.metadata, 0, &x) == ProgramError::BadShader);
  gpu::ShaderMetadata md = vsc.bin.metadata;
  md.target[adreno_ir3::kTargetInstrlen] = 0;
  CHECK(shader_info_from(md, 0x10000, &x) == ProgramError::BadShader);
  md = vsc.bin.metadata;
  md.stage = gpu::ShaderBackendStage::Compute;
  CHECK(shader_info_from(md, 0x10000, &x) == ProgramError::BadShader);
}

}  // namespace

int main() {
  test_storage();
  test_link_registers();
  test_sprites_and_targets();
  test_constmode_and_cache();
  test_emission();
  test_refusals();
  test_compiled();
  if (g_failed) {
    printf("AdrenoA3xxProgramTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxProgramTest: all passed\n");
  return 0;
}
