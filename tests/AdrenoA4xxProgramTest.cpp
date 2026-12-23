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

// Host test of the A4xx program state (AdrenoA4xxProgram; docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Shaders and program state"): the shared
// instruction and constant memory layout with every external-memory case and SP_INSTR_CACHE_CTRL, the private memory sizes and their field
// limits, the varying linkage (semantic matching, r0.x completion, contiguous masks, flat and flat-shaded colours, point-sprite modes), and
// the program registers of steps 1-16 through the stream model, in order and value, for the normal and the binning pass, with refusals
// appending nothing.
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA4xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;
using gcn::TgsiSemantic;
using gpu::ShaderBackendStage;
using gpu::ShaderError;
namespace r = hardware::adreno_a4xx::reg;
namespace ir3 = hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena{64ull << 20};

struct Stream {
  drivertest::DmaArena arena{1ull << 20};
  List<uint32_t> list{arena};
  StreamWriter out{Generation::A4xx, list};
  FakeAdrenoA4xxStream run() const { return FakeAdrenoA4xxStream::from(list); }
};

const ChipInfo& a420() {
  for (const ChipInfo& c : chip_catalog())
    if (c.part == Part::A420) return c;
  return chip_catalog()[0];
}

bool compile(const char* text, AdrenoA4xxShader& out, uint32_t color_targets = 1) {
  gpu::ShaderSource s;
  s.stage = strncmp(text, "FRAG", 4) == 0 ? ShaderBackendStage::Fragment : ShaderBackendStage::Vertex;
  s.text = StringView(text);
  ShaderCompileOptions o;
  o.color_targets = color_targets;
  const ShaderError e = compile_shader(g_arena, a420(), s, o, out);
  if (e != ShaderError::None) printf("compile: %s (%s, line %u)\n", gpu::shader_error_name(e), out.binary.message, out.binary.line);
  return e == ShaderError::None;
}

uint32_t field(uint32_t value, const driver::RegisterField& f) { return (value >> f.shift) & ((1u << f.bits) - 1); }

// A VS writing position, point size, GENERIC[0] (xy), GENERIC[2] and COLOR[0]; an FS reading GENERIC[0].xy, COLOR[0] (flat), GENERIC[5]
// (not written by the VS) and GENERIC[2].z, and writing two colours.
const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\nDCL OUT[2], GENERIC[0]\nDCL OUT[3], GENERIC[2]\nDCL OUT[4], COLOR\n"
    "0: MOV OUT[0], IN[0]\n1: MOV OUT[1].x, IN[1].xxxx\n2: MOV OUT[2].xy, IN[1]\n3: ADD OUT[3], IN[0], IN[1]\n4: MOV OUT[4], IN[1]\n5: END\n";
const char* kFs =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], COLOR, CONSTANT\nDCL IN[2], GENERIC[5], PERSPECTIVE\nDCL IN[3], GENERIC[2], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
    "0: TEX TEMP[0], IN[0].xyyy, SAMP[0], 2D\n1: MUL OUT[0], TEMP[0], IN[1]\n2: ADD OUT[1], IN[2].xxxx, IN[3].zzzz\n3: END\n";

void test_layout() {
  // Both fit: VS at 0, FS at the top.
  ProgramLayout l = layout_program(10, 20);
  CHECK(l.vs.internal && l.fs.internal);
  CHECK(l.vs.instr_offset == 0 && l.vs.instr_length == 10);
  CHECK(l.fs.instr_offset == 44 && l.fs.instr_length == 20);
  CHECK(l.vs.const_offset == 0 && l.vs.const_length == 66);
  CHECK(l.fs.const_offset == 66 && l.fs.const_length == 62);
  CHECK(l.instr_cache_ctrl == (0x7fu | 1u << 7 | 1u << 8 | 1u << 10));
  // Exactly 64.
  l = layout_program(30, 34);
  CHECK(l.vs.internal && l.fs.internal && l.fs.instr_offset == 30);
  // Too much together: the FS stays inside.
  l = layout_program(40, 30);
  CHECK(!l.vs.internal && l.fs.internal);
  CHECK(l.vs.instr_length == 0 && l.fs.instr_length == 30 && l.fs.instr_offset == 34);
  CHECK(l.instr_cache_ctrl == (0x7fu | 1u << 8));
  l = layout_program(1, 64);
  CHECK(!l.vs.internal && l.fs.internal && l.fs.instr_offset == 0);
  // The FS alone does not fit: the VS stays inside.
  l = layout_program(20, 65);
  CHECK(l.vs.internal && !l.fs.internal);
  CHECK(l.vs.instr_length == 20 && l.fs.instr_length == 0 && l.fs.instr_offset == 64);
  CHECK(l.instr_cache_ctrl == (0x7fu | 1u << 7));
  // Neither fits.
  l = layout_program(70, 80);
  CHECK(!l.vs.internal && !l.fs.internal && l.instr_cache_ctrl == 0x7f);
  // Huge lengths do not wrap.
  l = layout_program(0xffffffffu, 2);
  CHECK(!l.vs.internal && l.fs.internal);
}

void test_private_memory() {
  Optional<PrivateMemory> p = private_memory_layout(0, 4, false);
  CHECK(p.has_value() && p.value().per_fiber == 0 && p.value().per_sp == 0 && p.value().total == 0);
  p = private_memory_layout(100, 4, false);
  CHECK(p.has_value() && p.value().per_fiber == 512 && p.value().per_sp == 512 * 256 && p.value().total == 512 * 256 * 4);
  p = private_memory_layout(1024, 1, true);
  CHECK(p.has_value() && p.value().per_sp == 1024 * 128 && p.value().total == 1024 * 128);
  // MEMSIZEPERITEM holds 255 units, HWSTACKOFFSET 65535 units of 512 bytes (255 x 512 x 256 / 512 = 65280: fits).
  CHECK(private_memory_layout(255 * 512, 4, false).has_value());
  CHECK(!private_memory_layout(256 * 512, 4, false).has_value());
  CHECK(!private_memory_layout(0xffffffffu, 4, false).has_value());
  CHECK(!private_memory_layout(512, 0, false).has_value());
  // The total overflows 32 bits.
  CHECK(!private_memory_layout(255 * 512, 0x10000, false).has_value());
}

void test_link() {
  AdrenoA4xxShader vs(g_arena), fs(g_arena);
  CHECK(compile(kVs, vs));
  CHECK(compile(kFs, fs, 2));
  const gpu::ShaderMetadata& v = vs.binary.metadata;
  VaryingLink l;
  CHECK(link_varyings(vs, fs, false, {}, &l));
  CHECK(l.count == 4);
  CHECK(l.varying_inputs == 4);
  // GENERIC[0].xy at the FS location 8, from the VS output's register.
  CHECK(l.entries[0].outloc == 8 && l.entries[0].compmask == 3 && l.entries[0].regid == v.outputs[2].location);
  // COLOR: all four components.
  CHECK(l.entries[1].outloc == 12 && l.entries[1].compmask == 0xf && l.entries[1].regid == v.outputs[4].location);
  // GENERIC[5]: the VS does not write it, so r0.x.
  CHECK(l.entries[2].outloc == 16 && l.entries[2].compmask == 1 && l.entries[2].regid == 0);
  // GENERIC[2].z: contiguous from x (three components).
  CHECK(l.entries[3].outloc == 20 && l.entries[3].compmask == 7 && l.entries[3].regid == v.outputs[3].location);
  CHECK(l.components == 12 + 3);
  // Modes: the flat colour is flat, the rest smooth, no replacement.
  for (uint32_t c = 0; c < 4; ++c) CHECK(l.interp[4 + c] == kInterpFlat);
  CHECK(l.interp[0] == kInterpSmooth && l.interp[1] == kInterpSmooth && l.interp[12] == kInterpSmooth);
  for (uint32_t p = 0; p < kVaryingComponents; ++p) CHECK(l.replace[p] == kReplaceNone);

  // Flat shading makes a smooth colour flat too; a generic input stays smooth.
  const char* fs2 = "FRAG\nDCL IN[0], COLOR, PERSPECTIVE\nDCL IN[1], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: ADD OUT[0], IN[0], IN[1]\n1: END\n";
  AdrenoA4xxShader smooth(g_arena);
  CHECK(compile(fs2, smooth));
  CHECK(link_varyings(vs, smooth, false, {}, &l));
  CHECK(l.interp[0] == kInterpSmooth && l.interp[4] == kInterpSmooth);
  CHECK(link_varyings(vs, smooth, true, {}, &l));
  for (uint32_t c = 0; c < 4; ++c) CHECK(l.interp[c] == kInterpFlat && l.interp[4 + c] == kInterpSmooth);

  // Point sprites: GENERIC[0] replaced: S, T (1 - T for a lower-left origin), constants 0 and 1.
  PointSprite sprite;
  sprite.generic_mask = 1;
  CHECK(link_varyings(vs, smooth, false, sprite, &l));
  CHECK(l.replace[4] == kReplaceS && l.replace[5] == kReplaceT && l.replace[6] == kReplaceNone);
  CHECK(l.interp[6] == kInterpZero && l.interp[7] == kInterpOne);
  CHECK(l.replace[0] == kReplaceNone);
  sprite.lower_left_origin = true;
  CHECK(link_varyings(vs, smooth, false, sprite, &l));
  CHECK(l.replace[5] == kReplaceOneMinusT);

  // No varyings.
  const char* fs3 = "FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 {1.0, 0.0, 0.0, 1.0}\n0: MOV OUT[0], IMM[0]\n1: END\n";
  AdrenoA4xxShader constant(g_arena);
  if (compile(fs3, constant)) {
    CHECK(link_varyings(vs, constant, false, {}, &l));
    CHECK(l.count == 0 && l.components == 0 && l.varying_inputs == 0);
  }
  // A forged metadata location outside the varying space is refused.
  AdrenoA4xxShader bad(g_arena);
  CHECK(compile(kFs, bad, 2));
  bad.binary.metadata.inputs[0].location = 4;
  CHECK(!link_varyings(vs, bad, false, {}, &l));
  bad.binary.metadata.inputs[0].location = 8 + 125;
  CHECK(!link_varyings(vs, bad, false, {}, &l));
  // A VS output register whose components would leave the register file.
  AdrenoA4xxShader badvs(g_arena);
  CHECK(compile(kVs, badvs));
  badvs.binary.metadata.outputs[4].location = 0xfa;
  CHECK(!link_varyings(badvs, fs, false, {}, &l));
}

struct Programs {
  AdrenoA4xxShader vs{g_arena}, fs{g_arena};
  ProgramState state;
  Programs() {
    CHECK(compile(kVs, vs));
    CHECK(compile(kFs, fs, 2));
    state.vs.shader = &vs;
    state.vs.address = 0x100000;
    state.fs.shader = &fs;
    state.fs.address = 0x101000;
    state.targets[0].format = formats::ApiFormat::R8G8B8A8_SRGB;
    state.targets[1].format = formats::ApiFormat::R16G16B16A16_SINT;
  }
};

void test_program() {
  Programs p;
  Stream s;
  emit_program(s.out, p.state);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok());
  const gpu::ShaderMetadata& v = p.vs.binary.metadata;
  const gpu::ShaderMetadata& f = p.fs.binary.metadata;
  const ProgramLayout l = layout_program(p.vs.units, p.fs.units);
  CHECK(l.vs.internal && l.fs.internal);

  // The order of the section.
  const uint32_t order[] = {r::kHlsqUpdateControl, r::kHlsqControl0Reg, r::kHlsqVsControlReg, r::kSpSpCtrlReg, r::kSpInstrCacheCtrl,
                            r::kSpVsLengthReg, r::kSpVsCtrlReg0, r::kSpVsOut(0), r::kSpVsVpcDst(0), r::kSpVsObjOffsetReg,
                            r::kSpVsPvtMemParam, r::kSpFsLengthReg, r::kSpFsCtrlReg0, r::kSpFsObjOffsetReg, r::kSpFsPvtMemParam,
                            r::kSpHsObjOffsetReg, r::kSpDsObjOffsetReg, r::kSpGsObjOffsetReg, r::kGrasCntl, r::kRbRenderControl2,
                            r::kRbFsOutputReg, r::kSpFsOutputReg, r::kVpcAttr};
  int last = -1;
  for (uint32_t reg : order) {
    const int at = m.first_write(reg);
    CHECK(at > last);
    last = at;
  }
  // 1-3.
  CHECK(m.reg(r::kHlsqUpdateControl) == 3);
  const uint32_t c0 = m.reg(r::kHlsqControl0Reg);
  CHECK(c0 == (r::kHlsqControl0Reg_Constmode.place(1) | r::kHlsqControl0Reg_Fssuperthreadenable.place(1) |
               r::kHlsqControl0Reg_Spshaderrestart.place(1) | r::kHlsqControl0Reg_Spconstfullupdate.place(1)));
  CHECK(m.reg(r::kHlsqControl1Reg) == (r::kHlsqControl1Reg_Vssuperthreadenable.place(1) | r::kHlsqControl1Reg_Coordregid.place(0xfc) |
                                       r::kHlsqControl1Reg_Zwcoordregid.place(0xfc)));
  CHECK(m.reg(r::kHlsqControl2Reg) == (r::kHlsqControl2Reg_Primallocthreshold.place(63) | r::kHlsqControl2Reg_SampleidRegid.place(0xfc) |
                                       r::kHlsqControl2Reg_SamplemaskRegid.place(0xfc) | r::kHlsqControl2Reg_Faceregid.place(0xfc)));
  const uint32_t ij = f.target[ir3::kTargetIjPerspPixel];
  CHECK(ij == 0);
  CHECK(m.reg(r::kHlsqControl3Reg) == (ij | 0xfcu << 8 | 0xfcu << 16 | 0xfcu << 24));
  CHECK(m.reg(r::kHlsqControl4Reg) == 0x00fcfcfc);
  const uint32_t hvs = m.reg(r::kHlsqVsControlReg), hfs = m.reg(r::kHlsqFsControlReg);
  CHECK(field(hvs, r::kHlsqVsControlReg_Constlength) == 66 && field(hvs, r::kHlsqVsControlReg_Constobjectoffset) == 0 &&
        field(hvs, r::kHlsqVsControlReg_Enabled) == 1 && field(hvs, r::kHlsqVsControlReg_Instrlength) == p.vs.units &&
        field(hvs, r::kHlsqVsControlReg_Shaderobjoffset) == 0 && field(hvs, r::kHlsqVsControlReg_SsboEnable) == 0);
  CHECK(field(hfs, r::kHlsqFsControlReg_Constlength) == 62 && field(hfs, r::kHlsqFsControlReg_Constobjectoffset) == 66 &&
        field(hfs, r::kHlsqFsControlReg_Enabled) == 1 && field(hfs, r::kHlsqFsControlReg_Instrlength) == p.fs.units &&
        field(hfs, r::kHlsqFsControlReg_Shaderobjoffset) == 64 - p.fs.units);
  for (uint32_t reg : {r::kHlsqHsControlReg, r::kHlsqDsControlReg, r::kHlsqGsControlReg}) {
    CHECK(m.reg(reg) == (r::kHlsqHsControlReg_Constobjectoffset.place(66) | r::kHlsqHsControlReg_Shaderobjoffset.place(64 - p.fs.units)));
  }
  // 4-6.
  CHECK(m.reg(r::kSpSpCtrlReg) == 0x140010);
  CHECK(m.reg(r::kSpInstrCacheCtrl) == l.instr_cache_ctrl);
  CHECK(m.reg(r::kSpVsLengthReg) == p.vs.units);
  // 7.
  const uint32_t vc0 = m.reg(r::kSpVsCtrlReg0);
  CHECK(field(vc0, r::kSpVsCtrlReg0_Threadmode) == 0 && field(vc0, r::kSpVsCtrlReg0_Halfregfootprint) == p.vs.half_footprint &&
        field(vc0, r::kSpVsCtrlReg0_Fullregfootprint) == p.vs.full_footprint && field(vc0, r::kSpVsCtrlReg0_Inoutregoverlap) == 0 &&
        field(vc0, r::kSpVsCtrlReg0_Threadsize) == 0 && field(vc0, r::kSpVsCtrlReg0_Superthreadmode) == 1);
  const uint32_t vc1 = m.reg(r::kSpVsCtrlReg1);
  uint32_t in_components = 0;
  for (uint32_t i = 0; i < v.input_count; ++i) in_components += __builtin_popcount(ir3::target_input_mask(v.target, i));
  CHECK(field(vc1, r::kSpVsCtrlReg1_Constlength) == 66 && field(vc1, r::kSpVsCtrlReg1_Initialoutstanding) == in_components);
  const uint32_t param = m.reg(r::kSpVsParamReg);
  CHECK(field(param, r::kSpVsParamReg_Posregid) == v.target[ir3::kTargetPosition]);
  CHECK(field(param, r::kSpVsParamReg_Psizeregid) == v.target[ir3::kTargetPointSize]);
  CHECK(v.target[ir3::kTargetPointSize] != 0xfc);
  CHECK(field(param, r::kSpVsParamReg_Totalvsoutvar) == 4);
  // 8: four entries, two SP_VS_OUT and one SP_VS_VPC_DST.
  VaryingLink link;
  CHECK(link_varyings(p.vs, p.fs, false, {}, &link));
  CHECK(m.writes_of(r::kSpVsOut(0)) == 1 && m.writes_of(r::kSpVsOut(1)) == 1 && !m.has(r::kSpVsOut(2)));
  CHECK(m.writes_of(r::kSpVsVpcDst(0)) == 1 && !m.has(r::kSpVsVpcDst(1)));
  for (uint32_t j = 0; j < 4; ++j) {
    const uint32_t o = m.reg(r::kSpVsOut(j / 2)) >> ((j & 1) * 16);
    CHECK((o & 0x1ff) == link.entries[j].regid && ((o >> 9) & 0xf) == link.entries[j].compmask);
    CHECK(((m.reg(r::kSpVsVpcDst(0)) >> (j * 8)) & 0xff) == link.entries[j].outloc);
  }
  // 9.
  CHECK(m.reg(r::kSpVsObjOffsetReg) == 0);
  CHECK(m.reg(r::kSpVsObjStart) == 0x100000);
  CHECK(m.reg(r::kSpVsPvtMemParam) == 0 && m.reg(r::kSpVsPvtMemAddr) == 0 && m.reg(r::kSpVsPvtMemSize) == 0);
  // 10.
  CHECK(m.reg(r::kSpFsLengthReg) == p.fs.units);
  const uint32_t fc0 = m.reg(r::kSpFsCtrlReg0);
  CHECK(field(fc0, r::kSpFsCtrlReg0_Varying) == 1 && field(fc0, r::kSpFsCtrlReg0_Inoutregoverlap) == 1 &&
        field(fc0, r::kSpFsCtrlReg0_Fullregfootprint) == p.fs.full_footprint && field(fc0, r::kSpFsCtrlReg0_Pixlodenable) == 1 &&
        field(fc0, r::kSpFsCtrlReg0_Superthreadmode) == 1 && field(fc0, r::kSpFsCtrlReg0_Threadsize) == 0);
  CHECK(m.reg(r::kSpFsCtrlReg1) == (62u | 1u << 31 | r::kSpFsCtrlReg1_Varying.place(1)));
  CHECK(m.reg(r::kSpFsObjOffsetReg) == (r::kSpFsObjOffsetReg_Constobjectoffset.place(66) |
                                        r::kSpFsObjOffsetReg_Shaderobjoffset.place(64 - p.fs.units)));
  CHECK(m.reg(r::kSpFsObjStart) == 0x101000);
  CHECK(m.writes_of(r::kSpFsPvtMemParam) == 1);
  // 11.
  CHECK(m.reg(r::kSpGsObjOffsetReg) == m.reg(r::kSpFsObjOffsetReg));
  // 12, 13: the perspective pair only.
  CHECK(m.reg(r::kGrasCntl) == 1);
  CHECK(m.reg(r::kRbRenderControl2) == r::kRbRenderControl2_IjPerspPixel.place(1));
  // 14: two colour targets.
  CHECK(m.reg(r::kRbFsOutputReg) == 2);
  CHECK(m.reg(r::kSpFsOutputReg) == (2u | r::kSpFsOutputReg_DepthRegid.place(0xfc)));
  const uint32_t mrt0 = m.reg(r::kSpFsMrt(0)), mrt1 = m.reg(r::kSpFsMrt(1));
  CHECK(field(mrt0, r::kSpFsMrt_Regid) == f.outputs[0].location);
  CHECK(field(mrt0, r::kSpFsMrt_Mrtformat) == color_format(formats::ApiFormat::R8G8B8A8_SRGB).value().format);
  CHECK(field(mrt0, r::kSpFsMrt_ColorSrgb) == 1 && field(mrt0, r::kSpFsMrt_ColorSint) == 0 && field(mrt0, r::kSpFsMrt_ColorUint) == 0);
  CHECK(field(mrt1, r::kSpFsMrt_Regid) == f.outputs[1].location);
  CHECK(field(mrt1, r::kSpFsMrt_ColorSint) == 1 && field(mrt1, r::kSpFsMrt_ColorUint) == 0 && field(mrt1, r::kSpFsMrt_ColorSrgb) == 0);
  for (uint32_t i = 2; i < 8; ++i) CHECK(m.reg(r::kSpFsMrt(i)) == 0xfc);
  // 15.
  CHECK(m.reg(r::kVpcAttr) == (r::kVpcAttr_Totalattr.place(15) | r::kVpcAttr_Thrdassign.place(1) | r::kVpcAttr_Enable.place(1) | 1u << 30 |
                               r::kVpcAttr_Psize.place(1)));
  CHECK(m.reg(r::kVpcPack) == (15u << 8 | 15u << 16));
  CHECK(m.reg(r::kVpcVaryingInterpMode(0)) == (1u << 8 | 1u << 10 | 1u << 12 | 1u << 14));
  for (uint32_t i = 1; i < 8; ++i) CHECK(m.reg(r::kVpcVaryingInterpMode(i)) == 0);
  for (uint32_t i = 0; i < 8; ++i) CHECK(m.reg(r::kVpcVaryingPsReplMode(i)) == 0);
  // 16: both shaders loaded from memory into their blocks.
  CHECK(m.loads().size() == 2);
  if (m.loads().size() == 2) {
    CHECK(m.loads()[0].block == shader_block(Stage::Vertex) && m.loads()[0].ext_address == 0x100000 && m.loads()[0].units == p.vs.units &&
          m.loads()[0].source == 2);
    CHECK(m.loads()[1].block == shader_block(Stage::Fragment) && m.loads()[1].ext_address == 0x101000 && m.loads()[1].units == p.fs.units);
  }
}

void test_binning() {
  Programs p;
  p.state.binning_pass = true;
  Stream s;
  emit_program(s.out, p.state);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok());
  CHECK(m.reg(r::kSpSpCtrlReg) == (0x140010u | 1u << 19));
  CHECK(m.reg(r::kSpFsLengthReg) == 0);
  const uint32_t fc0 = m.reg(r::kSpFsCtrlReg0);
  CHECK(field(fc0, r::kSpFsCtrlReg0_Fullregfootprint) == 0 && field(fc0, r::kSpFsCtrlReg0_Halfregfootprint) == 0 &&
        field(fc0, r::kSpFsCtrlReg0_Pixlodenable) == 0 && field(fc0, r::kSpFsCtrlReg0_Inoutregoverlap) == 1);
  CHECK(m.reg(r::kSpFsCtrlReg1) == (62u | 1u << 31));
  CHECK(m.reg(r::kSpFsObjStart) == 0);
  CHECK(!m.has(r::kSpFsPvtMemParam));
  CHECK(m.reg(r::kRbFsOutputReg) == 0);
  CHECK(field(m.reg(r::kSpFsOutputReg), r::kSpFsOutputReg_Mrt) == 0);
  CHECK(m.reg(r::kVpcAttr) == (r::kVpcAttr_Thrdassign.place(1) | 1u << 30 | r::kVpcAttr_Psize.place(1)));
  CHECK(m.reg(r::kVpcPack) == 0);
  CHECK(!m.has(r::kVpcVaryingInterpMode(0)));
  // Only the VS is loaded.
  CHECK(m.loads().size() == 1);
  if (!m.loads().empty()) CHECK(m.loads()[0].block == shader_block(Stage::Vertex));
}

void test_external_and_private() {
  Programs p;
  // Make the VS look long: it runs from memory.
  p.vs.units = 63;
  p.state.vs.uses_storage = false;
  p.state.fs.uses_storage = true;
  const Optional<PrivateMemory> pm = private_memory_layout(1024, 4, false);
  CHECK(pm.has_value());
  p.state.private_memory = pm.value();
  p.state.private_address = 0x800000;
  Stream s;
  emit_program(s.out, p.state);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok());
  CHECK(field(m.reg(r::kHlsqVsControlReg), r::kHlsqVsControlReg_Instrlength) == 0);
  CHECK(field(m.reg(r::kHlsqFsControlReg), r::kHlsqFsControlReg_SsboEnable) == 1);
  CHECK(m.reg(r::kSpVsLengthReg) == 63);   // the real length even from memory
  CHECK(m.reg(r::kSpInstrCacheCtrl) == (0x7fu | 1u << 8));
  CHECK(m.loads().size() == 1);
  if (!m.loads().empty()) CHECK(m.loads()[0].block == shader_block(Stage::Fragment));
  const uint32_t param = (1024u / 512) | ((1024u * 256 / 512) << 8);
  CHECK(m.reg(r::kSpVsPvtMemParam) == param && m.reg(r::kSpFsPvtMemParam) == param);
  CHECK(m.reg(r::kSpVsPvtMemAddr) == 0x800000 && m.reg(r::kSpFsPvtMemAddr) == 0x800000);
  CHECK(m.reg(r::kSpVsPvtMemSize) == 1024u * 256 / 1024 && m.reg(r::kSpFsPvtMemSize) == 1024u * 256 / 1024);
}

void test_depth_and_broadcast() {
  // A shader writing depth and nothing else, with a depth buffer bound: MRT 1.
  const char* fs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], POSITION\n0: MOV OUT[0].z, IN[0].xxxx\n1: END\n";
  Programs p;
  AdrenoA4xxShader depth(g_arena);
  CHECK(compile(fs, depth));
  p.state.fs.shader = &depth;
  p.state.depth_stencil_bound = true;
  {
    Stream s;
    emit_program(s.out, p.state);
    CHECK(s.out.ok());
    FakeAdrenoA4xxStream m = s.run();
    const uint32_t z = depth.binary.metadata.target[ir3::kTargetDepth];
    CHECK(z != 0xfc);
    CHECK(m.reg(r::kRbFsOutputReg) == (1u | r::kRbFsOutputReg_FragWritesZ.place(1)));
    CHECK(m.reg(r::kSpFsOutputReg) == (1u | r::kSpFsOutputReg_DepthEnable.place(1) | r::kSpFsOutputReg_DepthRegid.place(z)));
  }
  // COLOR[0] written to every target.
  const char* all = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
  AdrenoA4xxShader broadcast(g_arena);
  CHECK(compile(all, broadcast, 3));
  p.state.fs.shader = &broadcast;
  p.state.depth_stencil_bound = false;
  p.state.targets[2].format = formats::ApiFormat::R8G8B8A8_UINT;
  p.state.targets[0].srgb = false;
  Stream s;
  emit_program(s.out, p.state);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.reg(r::kRbFsOutputReg) == 3);
  const uint32_t reg0 = broadcast.binary.metadata.outputs[0].location;
  for (uint32_t i = 0; i < 3; ++i) CHECK(field(m.reg(r::kSpFsMrt(i)), r::kSpFsMrt_Regid) == reg0);
  CHECK(field(m.reg(r::kSpFsMrt(0)), r::kSpFsMrt_ColorSrgb) == 0);   // sRGB format with sRGB writes off
  CHECK(field(m.reg(r::kSpFsMrt(2)), r::kSpFsMrt_ColorUint) == 1);
  CHECK(field(m.reg(r::kSpFsMrt(3)), r::kSpFsMrt_Regid) == 0xfc);
  // A VS without position points POSREGID at r0.x.
  const char* nopos = "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: END\n";
  AdrenoA4xxShader vs(g_arena);
  CHECK(compile(nopos, vs));
  p.state.vs.shader = &vs;
  Stream s2;
  emit_program(s2.out, p.state);
  CHECK(s2.out.ok());
  FakeAdrenoA4xxStream m2 = s2.run();
  CHECK(field(m2.reg(r::kSpVsParamReg), r::kSpVsParamReg_Posregid) == 0);
  CHECK(field(m2.reg(r::kSpVsParamReg), r::kSpVsParamReg_Psizeregid) == 0xfc);
  CHECK(field(m2.reg(r::kVpcAttr), r::kVpcAttr_Psize) == 0);
}

void test_refusals() {
  auto refused = [](auto&& change) {
    Programs p;
    change(p);
    Stream s;
    emit_program(s.out, p.state);
    return !s.out.ok() && s.list.count() == 0;
  };
  CHECK(refused([](Programs& p) { p.state.vs.shader = nullptr; }));
  CHECK(refused([](Programs& p) { p.state.fs.shader = nullptr; }));
  CHECK(refused([](Programs& p) { p.state.vs.shader = &p.fs; }));
  CHECK(refused([](Programs& p) { p.state.fs.shader = &p.vs; }));
  CHECK(refused([](Programs& p) { p.state.vs.address = 0; }));
  CHECK(refused([](Programs& p) { p.state.fs.address = 0x101040; }));
  CHECK(refused([](Programs& p) { p.vs.units = 0; }));
  CHECK(refused([](Programs& p) { p.state.targets[3].format = formats::ApiFormat::ETC1_RGB8; }));
  CHECK(refused([](Programs& p) {
    p.state.private_memory = private_memory_layout(512, 1, false).value();
    p.state.private_address = 0;
  }));
  CHECK(refused([](Programs& p) {
    p.state.private_memory.per_fiber = 700;
    p.state.private_address = 0x1000;
  }));
  CHECK(refused([](Programs& p) { p.state.private_memory.per_sp = 1024; }));
  CHECK(refused([](Programs& p) { p.fs.binary.metadata.inputs[0].location = 2; }));
  // A writer already failed: nothing more.
  Programs p;
  Stream s;
  s.out.reject(adreno_cs::WriterError::BadArgument);
  emit_program(s.out, p.state);
  CHECK(s.list.count() == 0);
}

}  // namespace

int main() {
  test_layout();
  test_private_memory();
  test_link();
  test_program();
  test_binning();
  test_external_and_private();
  test_depth_and_broadcast();
  test_refusals();
  if (g_failed) {
    printf("AdrenoA4xxProgramTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxProgramTest: all passed\n");
  return 0;
}
