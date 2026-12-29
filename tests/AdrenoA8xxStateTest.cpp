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

// The 3D draw state of the A8xx unit as PM4 (AdrenoA8xxState; docs/Hardware/Qualcomm/AdrenoA8xx.md section 11 over AdrenoA6xx.md 11) run on
// the register-file model of FakeAdrenoA8xxStream.hpp, which refuses writes to the registers the kernel owns on A8xx: the program state of a
// vertex and fragment shader compiled by the unit's Ir3 backend (stage registers, vertex fetch and PC_VS_INPUT_CNTL, the varying linkage and
// position slot in the A8xx VPC/PC layouts, the fragment outputs, SP_PS_CNTL_1 wave pairs), raster, depth, stencil, blend and viewport
// registers, vertex buffers, texture state loads, push constants, the draw packets, every refusal, and the writer's out-of-memory path.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA8xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using namespace hardware::adreno_a8xx::reg::gpu;
using drivertest::DmaArena;
using drivertest::FakeA8xxStreamModel;
namespace ir3 = hardware::adreno_ir3;
namespace pm4 = hardware::adreno_a8xx::hw::adreno_pm4_type3_packets;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA830 = 0x44050001, kA810 = 0x44010000;

ir3::ChipInfo isa(uint32_t id) {
  const Optional<ir3::ChipInfo> info = ir3::identify_chip(id);
  if (!info.has_value()) {
    printf("no ir3 chip %08x\n", id);
    abort();
  }
  return *info;
}

bool run(FakeA8xxStreamModel& model, const List<uint32_t>& stream) {
  const bool ok = model.run(stream);
  if (!ok) printf("model: %s\n", model.error ? model.error : "?");
  return ok;
}

const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
    "  0: ADD TEMP[0], IN[0], CONST[1]\n  1: MOV OUT[0], TEMP[0]\n  2: MOV OUT[1], IN[1]\n  3: END\n";
const char* kVertexPsize =
    "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\nIMM[0] FLT32 {4.0, 0.0, 0.0, 0.0}\n"
    "  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IMM[0].xxxx\n  2: END\n";
const char* kVertexTexture = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
                             "  0: TEX OUT[0], IN[0], SAMP[0], 2D\n  1: END\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
                        "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n  1: MUL OUT[0], TEMP[0], IN[0]\n  2: END\n";
const char* kFragmentFlat = "FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 {1.0, 0.0, 0.0, 1.0}\n  0: MOV OUT[0], IMM[0]\n  1: END\n";
const char* kFragmentKill = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: KILL_IF IN[0].xxxx\n  1: MOV OUT[0], IN[0]\n  2: END\n";

struct Compiled {
  explicit Compiled(allocators::IAllocator& a) : vs(a), fs(a) {}
  gpu::ShaderBinary vs, fs;
};

bool compile(allocators::IAllocator& allocator, uint32_t chip_id, const char* vertex, const char* fragment, Compiled* out) {
  UniquePointer<ir3::AdrenoIr3ShaderBackend> backend = make_a8xx_shader_backend(allocator, chip_id);
  if (!backend) return false;
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Vertex;
  source.text = StringView(vertex);
  if (backend->compile(source, gpu::ShaderOptions(), out->vs) != gpu::ShaderError::None) {
    printf("vs: %s\n", out->vs.message);
    return false;
  }
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = StringView(fragment);
  if (backend->compile(source, gpu::ShaderOptions(), out->fs) != gpu::ShaderError::None) {
    printf("fs: %s\n", out->fs.message);
    return false;
  }
  return true;
}

ProgramInput program_input(const ir3::ChipInfo& chip_isa, const Compiled& c, const AttributeFetch* attributes, uint32_t count) {
  ProgramInput in;
  in.isa = &chip_isa;
  in.vs = &c.vs.metadata;
  in.vs_code = 0x10000;
  in.fs = &c.fs.metadata;
  in.fs_code = 0x20000;
  in.attributes = ArrayView<const AttributeFetch>(attributes, count);
  return in;
}

const AttributeFetch kAttributes[2] = {
    {0, 0, 0, hw::a6xx_format::kFmt6_32_32_32_32Float, hw::a3xx_color_swap::kWzyx, false, false, 1},
    {1, 1, 16, hw::a6xx_format::kFmt6_8_8_8_8Unorm, hw::a3xx_color_swap::kWzyx, false, true, 2},
};

void test_program() {
  DmaArena arena;
  for (uint32_t id : {kA830, kA810}) {
    const ir3::ChipInfo chip_isa = isa(id);
    Compiled c(arena);
    CHECK(compile(arena, id, kVertex, kFragment, &c));
    List<uint32_t> s(arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
    ProgramInfo info;
    CHECK(emit_program(program_input(chip_isa, c, kAttributes, 2), w, &info) == StateStatus::Ok);
    FakeA8xxStreamModel m;
    CHECK(run(m, s));   // also: no kernel-owned register is written
    // Stage programs: the code addresses and the load packets.
    CHECK_EQ(m.reg64(kSpVsBase), 0x10000);
    CHECK_EQ(m.reg64(kSpPsBase), 0x20000);
    // The instruction-cache preload is A6xx only (Ir3ShaderIsa.md 10): A8xx fetches the code from SP_xS_BASE.
    CHECK(m.count_ops(pm4::kCpLoadState6Geom) == 0);
    // The other stages off.
    CHECK(m.has(kSpHsConfig) && m.reg(kSpHsConfig) == 0 && m.reg(kSpGsConfig) == 0 && m.reg(kSpDsConfig) == 0);
    // Two fetches; the second instanced at step rate 2 from buffer 1, offset 16.
    CHECK_EQ(info.fetches, 2);
    CHECK_EQ(kVfdCntl0_DecodeCnt.take(m.reg(kVfdCntl0)), 2);
    CHECK_EQ(kVfdCntl0_FetchCnt.take(m.reg(kVfdCntl0)), 2);
    CHECK_EQ(kPcVsInputCntl_InstrCnt.take(m.reg(kPcVsInputCntl)), 2);
    const uint32_t f1 = m.reg(kVfdFetchInstrInstr.at(1));
    CHECK_EQ(kVfdFetchInstrInstr_Idx.take(f1), 1);
    CHECK_EQ(kVfdFetchInstrInstr_Offset.take(f1), 16);
    CHECK_EQ(kVfdFetchInstrInstr_Instanced.take(f1), 1);
    CHECK_EQ(kVfdFetchInstrInstr_Format.take(f1), hw::a6xx_format::kFmt6_8_8_8_8Unorm);
    CHECK_EQ(kVfdFetchInstrInstr_Float.take(f1), 1);
    CHECK_EQ(m.reg(kVfdFetchInstrStepRate.at(1)), 2);
    CHECK_EQ(m.reg(kVfdFetchInstrStepRate.at(0)), 0);
    // Varying linkage: GENERIC[0] at location 0, the position after it at 4, stride 8.
    CHECK_EQ(info.position_location, 4);
    CHECK_EQ(info.vpc_stride, 8);
    CHECK_EQ(reg::kVpcXsCntl_StrideInVpc.take(m.reg(kVpcVsCntl)), 8);
    CHECK_EQ(reg::kVpcXsCntl_Positionloc.take(m.reg(kVpcVsCntl)), 4);
    CHECK_EQ(reg::kVpcXsCntl_Psizeloc.take(m.reg(kVpcVsCntl)), 0xff);
    CHECK_EQ(reg::kPcXsCntl_StrideInVpc.take(m.reg(kPcVsCntl)), 8);
    CHECK_EQ(reg::kPcXsCntl_Psize.take(m.reg(kPcVsCntl)), 0);
    CHECK_EQ(kVpcVsSivCntl_Layerloc.take(m.reg(kVpcVsSivCntl)), 0xff);
    // Wave pairs on, the fragment texture table size, the mode.
    CHECK_EQ(kSpPsCntl1_WavePairMode.take(m.reg(kSpPsCntl1)), hw::a8xx_wave_pair_mode::kA8xxWavePairEnable);
    CHECK_EQ(kSpPsWaveCntl_Varyings.take(m.reg(kSpPsWaveCntl)), 1);
    CHECK_EQ(m.reg(kSpPsTsize), 1);
    CHECK_EQ(info.fs_textures, 1);
    CHECK_EQ(kSpModeCntl_Isammode.take(m.reg(kSpModeCntl)), hw::a6xx_isam_mode::kIsammodeGl);
    CHECK(!info.fs_late_z);
    CHECK(info.vs_constlen >= 2);
    CHECK(m.has(kSpAlphaTestCntl) && m.reg(kSpAlphaTestCntl) == 0);
    // The kernel-owned registers are never written (the model would have failed), SP_UPDATE_CNTL included.
    CHECK_EQ(m.count_writes(kSpUpdateCntl), 0);
  }
}

void test_program_variants() {
  DmaArena arena;
  const ir3::ChipInfo chip_isa = isa(kA830);
  // A point size output: the slot after the position, PSIZE set.
  {
    Compiled c(arena);
    CHECK(compile(arena, kA830, kVertexPsize, kFragmentFlat, &c));
    List<uint32_t> s(arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
    ProgramInfo info;
    CHECK(emit_program(program_input(chip_isa, c, kAttributes, 1), w, &info) == StateStatus::Ok);
    FakeA8xxStreamModel m;
    CHECK(run(m, s));
    CHECK_EQ(info.position_location, 0);
    CHECK_EQ(info.vpc_stride, 8);
    CHECK_EQ(reg::kVpcXsCntl_Psizeloc.take(m.reg(kVpcVsCntl)), 4);
    CHECK_EQ(reg::kPcXsCntl_Psize.take(m.reg(kPcVsCntl)), 1);
    CHECK_EQ(kSpPsWaveCntl_Varyings.take(m.reg(kSpPsWaveCntl)), 0);
    CHECK_EQ(info.fetches, 1);
  }
  // A discarding fragment shader asks for late Z.
  {
    Compiled c(arena);
    CHECK(compile(arena, kA830, kVertex, kFragmentKill, &c));
    List<uint32_t> s(arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
    ProgramInfo info;
    CHECK(emit_program(program_input(chip_isa, c, kAttributes, 2), w, &info) == StateStatus::Ok);
    CHECK(info.fs_late_z);
  }
  // Vertex-stage textures are not driven.
  {
    Compiled c(arena);
    CHECK(compile(arena, kA830, kVertexTexture, kFragmentFlat, &c));
    List<uint32_t> s(arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
    CHECK(emit_program(program_input(chip_isa, c, kAttributes, 1), w, nullptr) == StateStatus::Unsupported);
  }
}

void test_program_refusals() {
  DmaArena arena;
  const ir3::ChipInfo chip_isa = isa(kA830);
  Compiled c(arena);
  CHECK(compile(arena, kA830, kVertex, kFragment, &c));
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  ProgramInput in = program_input(chip_isa, c, kAttributes, 2);
  ProgramInput bad = in;
  bad.isa = nullptr;
  CHECK(emit_program(bad, w, nullptr) == StateStatus::BadArgument);
  bad = in;
  bad.vs = &c.fs.metadata;   // a fragment shader as the vertex stage
  CHECK(emit_program(bad, w, nullptr) == StateStatus::BadArgument);
  bad = in;
  bad.vs_code = 0x10040;     // not 128-byte aligned
  CHECK(emit_program(bad, w, nullptr) == StateStatus::BadArgument);
  bad = in;
  bad.fs_code = 0;
  CHECK(emit_program(bad, w, nullptr) == StateStatus::BadArgument);
  bad = in;
  bad.color_targets = 0;
  CHECK(emit_program(bad, w, nullptr) == StateStatus::BadArgument);
  bad.color_targets = kMaxColorTargets + 1;
  CHECK(emit_program(bad, w, nullptr) == StateStatus::BadArgument);
  AttributeFetch wrong[1] = {kAttributes[0]};
  wrong[0].input = 7;
  bad = in;
  bad.attributes = ArrayView<const AttributeFetch>(wrong, 1);
  CHECK(emit_program(bad, w, nullptr) == StateStatus::BadArgument);
  wrong[0] = kAttributes[0];
  wrong[0].offset = 0x1000;
  CHECK(emit_program(bad, w, nullptr) == StateStatus::BadArgument);
  wrong[0] = kAttributes[0];
  wrong[0].buffer = kMaxVertexBuffers;
  CHECK(emit_program(bad, w, nullptr) == StateStatus::BadArgument);
  // An A7xx instruction set or writer is refused.
  const Optional<ir3::ChipInfo> a7 = ir3::identify_chip(0x43051401);
  if (a7.has_value()) {
    bad = in;
    bad.isa = &*a7;
    CHECK(emit_program(bad, w, nullptr) == StateStatus::BadArgument);
  }
  List<uint32_t> other(arena);
  adreno_cs::StreamWriter w7(adreno_cs::Generation::A7xx, other);
  CHECK(emit_program(in, w7, nullptr) == StateStatus::BadArgument);
  CHECK(s.count() == 0 && other.count() == 0);   // nothing was written by a refusal before any state
  for (StateStatus st : {StateStatus::Ok, StateStatus::BadArgument, StateStatus::Unsupported, StateStatus::ProgramRefused, StateStatus::Writer})
    CHECK(state_status_name(st)[0] != '?');
}

void test_program_out_of_memory() {
  // Every allocation the program state makes fails in turn; the writer's error is reported, never a success.
  const ir3::ChipInfo chip_isa = isa(kA830);
  DmaArena shaders;
  Compiled c(shaders);
  CHECK(compile(shaders, kA830, kVertex, kFragment, &c));
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 64; ++n) {
    DmaArena small;
    List<uint32_t> s(small);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
    small.fail_after(n);
    const StateStatus st = emit_program(program_input(chip_isa, c, kAttributes, 2), w, nullptr);
    small.clear_failures();
    if (st == StateStatus::Ok) break;
    CHECK(st == StateStatus::Writer);
    ++failures;
  }
  CHECK(failures > 0);
}

void test_raster() {
  DmaArena arena;
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  RasterInput in;
  in.cull_back = true;
  in.front_cw = true;
  in.depth_test = true;
  in.depth_write = true;
  in.depth_func = hw::adreno_compare_func::kFuncLess;
  in.stencil = true;
  in.separate_back = true;
  in.front = {hw::adreno_compare_func::kFuncEqual, 1, 2, 3, 0x12, 0x34, 0x56};
  in.back = {hw::adreno_compare_func::kFuncNever, 4, 5, 6, 0x78, 0x9a, 0xbc};
  CHECK(emit_raster(in, w) == StateStatus::Ok);
  FakeA8xxStreamModel m;
  CHECK(run(m, s));
  const uint32_t su = m.reg(kGrasSuCntl);
  CHECK(kGrasSuCntl_CullBack.take(su) == 1 && kGrasSuCntl_CullFront.take(su) == 0 && kGrasSuCntl_FrontCw.take(su) == 1);
  const uint32_t depth = m.reg(kRbDepthCntl);
  CHECK(kRbDepthCntl_ZTestEnable.take(depth) == 1 && kRbDepthCntl_ZWriteEnable.take(depth) == 1);
  CHECK_EQ(kRbDepthCntl_Zfunc.take(depth), hw::adreno_compare_func::kFuncLess);
  CHECK_EQ(m.reg(kRbDepthPlaneCntl), hw::a6xx_ztest_mode::kA6xxEarlyZ);
  CHECK_EQ(m.reg(kGrasSuDepthPlaneCntl), hw::a6xx_ztest_mode::kA6xxEarlyZ);
  const uint32_t st = m.reg(kRbStencilCntl);
  CHECK(kRbStencilCntl_StencilEnable.take(st) == 1 && kRbStencilCntl_StencilEnableBf.take(st) == 1);
  CHECK(kRbStencilCntl_Func.take(st) == hw::adreno_compare_func::kFuncEqual && kRbStencilCntl_Fail.take(st) == 1 &&
        kRbStencilCntl_Zpass.take(st) == 2 && kRbStencilCntl_Zfail.take(st) == 3);
  CHECK(kRbStencilCntl_FuncBf.take(st) == hw::adreno_compare_func::kFuncNever && kRbStencilCntl_FailBf.take(st) == 4 &&
        kRbStencilCntl_ZpassBf.take(st) == 5 && kRbStencilCntl_ZfailBf.take(st) == 6);
  CHECK(kRbStencilRefCntl_Ref.take(m.reg(kRbStencilRefCntl)) == 0x12 && kRbStencilRefCntl_Bfref.take(m.reg(kRbStencilRefCntl)) == 0x78);
  CHECK(kRbStencilMask_Mask.take(m.reg(kRbStencilMask)) == 0x34 && kRbStencilMask_Bfmask.take(m.reg(kRbStencilMask)) == 0x9a);
  CHECK(kRbStencilWriteMask_Wrmask.take(m.reg(kRbStencilWriteMask)) == 0x56 && kRbStencilWriteMask_Bfwrmask.take(m.reg(kRbStencilWriteMask)) == 0xbc);
  CHECK_EQ(kGrasSuStencilCntl_StencilEnable.take(m.reg(kGrasSuStencilCntl)), 1);
  // Late Z when the shader discards, and when there is no depth test; a write alone tests ALWAYS.
  RasterInput late;
  late.depth_write = true;
  List<uint32_t> s2(arena);
  adreno_cs::StreamWriter w2(adreno_cs::Generation::A8xx, s2);
  CHECK(emit_raster(late, w2) == StateStatus::Ok);
  FakeA8xxStreamModel m2;
  CHECK(run(m2, s2));
  CHECK_EQ(m2.reg(kRbDepthPlaneCntl), hw::a6xx_ztest_mode::kA6xxLateZ);
  CHECK_EQ(kRbDepthCntl_Zfunc.take(m2.reg(kRbDepthCntl)), hw::adreno_compare_func::kFuncAlways);
  CHECK_EQ(m2.reg(kRbStencilCntl), 0);
  in.late_z = true;
  in.depth_clip = false;
  List<uint32_t> s3(arena);
  adreno_cs::StreamWriter w3(adreno_cs::Generation::A8xx, s3);
  CHECK(emit_raster(in, w3) == StateStatus::Ok);
  FakeA8xxStreamModel m3;
  CHECK(run(m3, s3));
  CHECK_EQ(m3.reg(kRbDepthPlaneCntl), hw::a6xx_ztest_mode::kA6xxLateZ);
  CHECK(kGrasClCntl_ZnearClipDisable.take(m3.reg(kGrasClCntl)) == 1 && kGrasClCntl_ZClampEnable.take(m3.reg(kGrasClCntl)) == 1);
  // Refusals.
  RasterInput bad;
  bad.depth_func = 8;
  CHECK(emit_raster(bad, w) == StateStatus::BadArgument);
  bad = RasterInput();
  bad.back.zfail = 8;
  CHECK(emit_raster(bad, w) == StateStatus::BadArgument);
}

void test_blend() {
  DmaArena arena;
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  BlendInput in;
  in.targets = 2;
  in.independent = true;
  in.target[0].enable = true;
  in.target[0].src_rgb = hw::adreno_rb_blend_factor::kFactorSrcAlpha;
  in.target[0].dst_rgb = hw::adreno_rb_blend_factor::kFactorOneMinusSrcAlpha;
  in.target[0].op_rgb = hw::a3xx_rb_blend_opcode::kBlendDstPlusSrc;
  in.target[1].write_mask = 0x3;
  in.constant[0] = 0x3f800000;
  in.constant[3] = 0x3f000000;
  CHECK(emit_blend(in, w) == StateStatus::Ok);
  FakeA8xxStreamModel m;
  CHECK(run(m, s));
  const uint32_t c0 = m.reg(kRbMrtControl.at(0)), b0 = m.reg(kRbMrtBlendControl.at(0));
  CHECK(kRbMrtControl_ColorBlendEn.take(c0) == 1 && kRbMrtControl_ComponentEnable.take(c0) == 0xf);
  CHECK_EQ(kRbMrtBlendControl_RgbSrcFactor.take(b0), hw::adreno_rb_blend_factor::kFactorSrcAlpha);
  CHECK_EQ(kRbMrtBlendControl_RgbDestFactor.take(b0), hw::adreno_rb_blend_factor::kFactorOneMinusSrcAlpha);
  CHECK_EQ(kRbMrtControl_ComponentEnable.take(m.reg(kRbMrtControl.at(1))), 0x3);
  CHECK_EQ(kRbMrtControl_ComponentEnable.take(m.reg(kRbMrtControl.at(5))), 0);   // past the pass's targets
  CHECK_EQ(kRbBlendCntl_BlendReadsDest.take(m.reg(kRbBlendCntl)), 0x3);   // target 0 blends, target 1 masks
  CHECK_EQ(kRbBlendCntl_IndependentBlend.take(m.reg(kRbBlendCntl)), 1);
  CHECK_EQ(kSpBlendCntl_EnableBlend.take(m.reg(kSpBlendCntl)), 0x1);
  CHECK_EQ(m.reg(kRbBlendConstantRedFp32), 0x3f800000);
  CHECK_EQ(m.reg(kRbBlendConstantAlphaFp32), 0x3f000000);
  BlendInput bad;
  bad.targets = 0;
  CHECK(emit_blend(bad, w) == StateStatus::BadArgument);
  bad.targets = 9;
  CHECK(emit_blend(bad, w) == StateStatus::BadArgument);
  bad = BlendInput();
  bad.target[0].src_alpha = 0x18;
  CHECK(emit_blend(bad, w) == StateStatus::BadArgument);
  bad = BlendInput();
  bad.target[0].op_rgb = 5;
  CHECK(emit_blend(bad, w) == StateStatus::BadArgument);
  bad = BlendInput();
  bad.target[0].write_mask = 0x10;
  CHECK(emit_blend(bad, w) == StateStatus::BadArgument);
}

void test_viewport_and_buffers() {
  DmaArena arena;
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  ViewportInput vp;
  vp.offset[0] = 0x42c80000;   // 100.0
  vp.scale[1] = 0xc2480000;    // -50.0
  vp.viewport = {0, 0, 199, 99, false};
  vp.scissor = {10, 20, 30, 40, false};
  CHECK(emit_viewport(vp, w) == StateStatus::Ok);
  const VertexBuffer buffers[2] = {{0x123456780ull, 4096, 16}, {0x2000, 64, 4}};
  CHECK(emit_vertex_buffers(ArrayView<const VertexBuffer>(buffers, 2), w) == StateStatus::Ok);
  FakeA8xxStreamModel m;
  CHECK(run(m, s));
  CHECK_EQ(m.reg(kGrasClViewportXoffset.at(0)), 0x42c80000);
  CHECK_EQ(m.reg(kGrasClViewportXoffset.at(0) + 3), 0xc2480000);
  CHECK_EQ(m.reg(kGrasClViewportZclampMax.at(0)), 0x3f800000);
  CHECK_EQ(m.reg(kGrasScViewportScissorBr.at(0)), 199u | 99u << 16);
  CHECK_EQ(m.reg(kGrasScScreenScissorTl.at(0)), 10u | 20u << 16);
  CHECK_EQ(m.reg(kGrasScScreenScissorBr.at(0)), 30u | 40u << 16);
  CHECK_EQ(m.reg64(kVfdVertexBufferBase.at(0)), 0x123456780ull);
  CHECK_EQ(m.reg(kVfdVertexBufferSize.at(0)), 4096);
  CHECK_EQ(m.reg(kVfdVertexBufferStride.at(1)), 4);
  CHECK(m.has(kVfdVertexBufferSize.at(31)) && m.reg(kVfdVertexBufferSize.at(31)) == 0);
  // An empty scissor writes TL past BR.
  ViewportInput empty = vp;
  empty.scissor.empty = true;
  List<uint32_t> s2(arena);
  adreno_cs::StreamWriter w2(adreno_cs::Generation::A8xx, s2);
  CHECK(emit_viewport(empty, w2) == StateStatus::Ok);
  FakeA8xxStreamModel m2;
  CHECK(run(m2, s2));
  CHECK((m2.reg(kGrasScScreenScissorTl.at(0)) & 0xffff) > (m2.reg(kGrasScScreenScissorBr.at(0)) & 0xffff));
  ViewportInput bad = vp;
  bad.scissor = {5, 0, 4, 0, false};
  CHECK(emit_viewport(bad, w) == StateStatus::BadArgument);
  bad.scissor = {0, 0, 0x8000, 0, false};
  CHECK(emit_viewport(bad, w) == StateStatus::BadArgument);
  VertexBuffer many[33] = {};
  CHECK(emit_vertex_buffers(ArrayView<const VertexBuffer>(many, 33), w) == StateStatus::BadArgument);
  const VertexBuffer high[1] = {{1ull << 49, 16, 16}};
  CHECK(emit_vertex_buffers(ArrayView<const VertexBuffer>(high, 1), w) == StateStatus::BadArgument);
}

void test_textures_constants_draws() {
  DmaArena arena;
  const ir3::ChipInfo chip_isa = isa(kA830);
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  CHECK(emit_textures(0x40000, 0x50010, 3, w) == StateStatus::Ok);
  const uint32_t consts[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(emit_constants(chip_isa, ir3::Stage::Vertex, 2, ArrayView<const uint32_t>(consts, 8), w) == StateStatus::Ok);
  CHECK(emit_constants(chip_isa, ir3::Stage::Fragment, 0, ArrayView<const uint32_t>(consts, 8), w) == StateStatus::Ok);   // nothing
  DrawInput draw;
  draw.count = 3;
  draw.instances = 2;
  draw.first_vertex = 5;
  draw.first_instance = 1;
  CHECK(emit_draw(draw, w) == StateStatus::Ok);
  DrawInput indexed;
  indexed.indexed = true;
  indexed.index_size = hw::a4xx_index_size::kIndex4Size_32Bit;
  indexed.index_address = 0x60000;
  indexed.max_indices = 6;
  indexed.count = 6;
  indexed.vertex_offset = -2;
  CHECK(emit_draw(indexed, w) == StateStatus::Ok);
  DrawInput none;
  CHECK(emit_draw(none, w) == StateStatus::Ok);   // a draw of nothing emits nothing
  FakeA8xxStreamModel m;
  CHECK(run(m, s));
  CHECK_EQ(m.reg64(kSpPsTexmemobjBase), 0x40000);
  CHECK_EQ(m.reg64(kSpPsSamplerBase), 0x50010);
  CHECK_EQ(m.reg(kSpPsTsize), 3);
  CHECK(m.count_ops(pm4::kCpLoadState6Frag) == 2 && m.count_ops(pm4::kCpLoadState6Geom) == 1);
  CHECK(m.draws.size() == 2);
  if (m.draws.size() == 2) {
    const auto& d0 = m.draws[0];
    CHECK(d0.payload.size() == 3 && d0.payload[1] == 2 && d0.payload[2] == 3);
    CHECK(d0.regs.at(kVfdIndexOffset) == 5 && d0.regs.at(kVfdInstanceStartOffset) == 1);
    const auto& d1 = m.draws[1];
    CHECK(d1.payload.size() == 7 && d1.payload[2] == 6 && d1.payload[4] == 0x60000 && d1.payload[6] == 6);
    CHECK_EQ(d1.regs.at(kVfdIndexOffset), 0xfffffffeu);
  }
  // Refusals.
  CHECK(emit_textures(0x40000, 0x50010, 0, w) == StateStatus::BadArgument);
  CHECK(emit_textures(0x40000, 0x50010, 17, w) == StateStatus::BadArgument);
  CHECK(emit_textures(0x40020, 0x50010, 1, w) == StateStatus::BadArgument);
  CHECK(emit_textures(0x40000, 0x50008, 1, w) == StateStatus::BadArgument);
  CHECK(emit_constants(chip_isa, ir3::Stage::Compute, 2, ArrayView<const uint32_t>(consts, 8), w) == StateStatus::BadArgument);
  DrawInput bad = indexed;
  bad.max_indices = 5;
  CHECK(emit_draw(bad, w) == StateStatus::BadArgument);
  bad = indexed;
  bad.index_address = 0x60002;
  CHECK(emit_draw(bad, w) == StateStatus::BadArgument);
  bad = indexed;
  bad.index_size = 0;   // 8-bit indices are not driven
  CHECK(emit_draw(bad, w) == StateStatus::BadArgument);
  bad = draw;
  bad.primitive = 0x40;
  CHECK(emit_draw(bad, w) == StateStatus::BadArgument);
}

}  // namespace

int main() {
  test_program();
  test_program_variants();
  test_program_refusals();
  test_program_out_of_memory();
  test_raster();
  test_blend();
  test_viewport_and_buffers();
  test_textures_constants_draws();
  if (g_failed) {
    printf("AdrenoA8xxStateTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxStateTest: all passed\n");
  return 0;
}
