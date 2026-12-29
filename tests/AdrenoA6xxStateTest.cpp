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

// The per-draw 3D state of the A6xx unit (AdrenoA6xxState; docs/Hardware/Qualcomm/AdrenoA6xx.md 11, AdrenoA6xx.Registers.md) decoded through
// the PM4 stream model of FakeAdrenoA6xxStream.hpp: the program state of a vertex and a fragment shader compiled by the Ir3 backend for an
// A610 (gen1 low) and an A660 (gen4) (stage registers and loads, vertex fetch, varying linkage with the position and point-size slots,
// fragment outputs, COLOR0 to every target), raster, depth, stencil and Z mode, blend, viewport, vertex buffers, texture loads, push
// constants and draw packets, every refusal (nothing written), and the writer's out-of-memory path at every allocation.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;
using drivertest::DmaArena;
namespace op = hardware::adreno_cs::op;
namespace ir3 = hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena g_arena;

constexpr uint32_t kA610 = 0x06010000, kA660 = 0x06060001, kA730 = 0x07030001;

ir3::ChipInfo isa(uint32_t id) {
  const Optional<ir3::ChipInfo> info = ir3::identify_chip(id);
  if (!info.has_value()) {
    printf("no ir3 chip %08x\n", id);
    abort();
  }
  return *info;
}

const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
    "  0: ADD TEMP[0], IN[0], CONST[1]\n  1: MOV OUT[0], TEMP[0]\n  2: MOV OUT[1], IN[1]\n  3: END\n";
const char* kVertexPsize =
    "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], PSIZE\nIMM[0] FLT32 { 4.0, 0.0, 0.0, 0.0 }\n"
    "  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[0]\n  2: MOV OUT[2].x, IMM[0].xxxx\n  3: END\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
                        "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n  1: MUL OUT[0], TEMP[0], IN[0]\n  2: END\n";
const char* kAllTargets = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n"
                          "  0: MOV OUT[0], IN[0]\n  1: END\n";
const char* kDiscard = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: KILL_IF IN[0].xxxx\n  1: MOV OUT[0], IN[0]\n  2: END\n";

struct Compiled {
  explicit Compiled(allocators::IAllocator& a) : vs(a), fs(a) {}
  gpu::ShaderBinary vs, fs;
};

bool compile(uint32_t chip_id, const char* vertex, const char* fragment, Compiled* out) {
  const ir3::ChipInfo chip = isa(chip_id);
  ir3::AdrenoIr3ShaderBackend backend(g_arena, chip);
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Vertex;
  source.text = StringView(vertex);
  if (backend.compile(source, gpu::ShaderOptions(), out->vs) != gpu::ShaderError::None) {
    printf("vs: %s\n", out->vs.message);
    return false;
  }
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = StringView(fragment);
  if (backend.compile(source, gpu::ShaderOptions(), out->fs) != gpu::ShaderError::None) {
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

uint64_t reg64(const fakeadreno6::Stream& s, uint32_t reg) { return s.reg(reg) | uint64_t{s.reg(reg + 1)} << 32; }

// The VPC location the output map sends `regid` to, or 0xff when it is not mapped.
uint32_t mapped_location(const fakeadreno6::Stream& s, uint32_t regid) {
  const uint32_t count = s.reg(kSpVsOutputCntl) & 0x3f;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t pair = s.reg(kSpVsOutput + i / 2);
    const uint32_t reg = (i & 1) ? (pair >> 16 & 0xff) : (pair & 0xff);
    if (reg == regid) return s.reg(kSpVsVpcDest + i / 4) >> (8 * (i % 4)) & 0xff;
  }
  return 0xff;
}

void test_program() {
  for (uint32_t id : {kA610, kA660}) {
    Compiled c(g_arena);
    CHECK(compile(id, kVertex, kFragment, &c));
    const ir3::ChipInfo chip_isa = isa(id);
    AttributeFetch attributes[2];
    attributes[0].input = 0;
    attributes[0].format = 0x4a;   // FMT6_32_FLOAT is not needed by the shader: the code is only carried into VFD_FETCH_INSTR
    attributes[1].input = 1;
    attributes[1].buffer = 1;
    attributes[1].offset = 16;
    attributes[1].format = 0x30;
    attributes[1].swap = 1;
    attributes[1].instanced = true;
    attributes[1].step_rate = 3;
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    ProgramInfo info;
    CHECK(emit_program(program_input(chip_isa, c, attributes, 2), w, &info) == StateStatus::Ok);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK(s.ok);
    // SP_MODE_CNTL: the base first, whole.
    const int mode = s.find_reg(kSpModeCntl);
    CHECK(mode >= 0);
    if (mode >= 0) CHECK_EQ(s.items[mode].value & kSpModeCntlBase, kSpModeCntlBase);
    CHECK_EQ(s.reg(kSpUpdateCntl) & 0x1f, 0x1f);
    for (uint32_t r : {kSpHsConfig, kSpDsConfig, kSpGsConfig, kSpHsInstrSize, kSpDsInstrSize, kSpGsInstrSize, kPcHsCntl, kVpcGsCntl}) {
      CHECK_EQ(s.reg(r), 0);
    }
    // Code addresses and the loads (A6xx preloads the instruction cache through CP_LOAD_STATE6_GEOM / FRAG).
    CHECK_EQ(reg64(s, kSpVsBase), 0x10000);
    CHECK_EQ(reg64(s, kSpPsBase), 0x20000);
    CHECK(s.count_packets(ir3::kOpLoadState6Geom) >= 1);
    CHECK(s.count_packets(ir3::kOpLoadState6Frag) >= 1);
    CHECK_EQ(s.reg(kSpVsInstrSize), c.vs.metadata.target[ir3::kTargetInstrlen]);
    CHECK_EQ(s.reg(kSpPsInstrSize), c.fs.metadata.target[ir3::kTargetInstrlen]);
    // Vertex fetch.
    const uint32_t f0 = s.reg(kVfdFetchInstrInstr), f1 = s.reg(kVfdFetchInstrInstr + kVfdFetchInstrInstrStride);
    CHECK_EQ(kVfdFetchInstrInstr_Idx.take(f0), 0);
    CHECK_EQ(kVfdFetchInstrInstr_Format.take(f0), 0x4a);
    CHECK_EQ(kVfdFetchInstrInstr_Float.take(f0), 1);
    CHECK_EQ(kVfdFetchInstrInstr_Unk30.take(f0), 1);
    CHECK_EQ(kVfdFetchInstrInstr_Instanced.take(f0), 0);
    CHECK_EQ(s.reg(kVfdFetchInstrStepRate), 0);
    CHECK_EQ(kVfdFetchInstrInstr_Idx.take(f1), 1);
    CHECK_EQ(kVfdFetchInstrInstr_Offset.take(f1), 16);
    CHECK_EQ(kVfdFetchInstrInstr_Swap.take(f1), 1);
    CHECK_EQ(kVfdFetchInstrInstr_Instanced.take(f1), 1);
    CHECK_EQ(s.reg(kVfdFetchInstrStepRate + kVfdFetchInstrStepRateStride), 3);
    CHECK_EQ(s.reg(kVfdCntl0), kVfdCntl0_FetchCnt.place(2) | kVfdCntl0_DecodeCnt.place(2));
    CHECK_EQ(info.fetches, 2);
    CHECK_EQ(info.vertex_buffers, 2);
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t dest = s.reg(kVfdDestCntlInstr + i);
      CHECK_EQ(kVfdDestCntlInstr_Regid.take(dest), c.vs.metadata.inputs[i].location);
      CHECK(kVfdDestCntlInstr_Writemask.take(dest) != 0);
    }
    // Varying linkage: GENERIC[0] at the fragment input's location, the position after it.
    const uint32_t generic_location = c.fs.metadata.inputs[0].location;
    CHECK_EQ(info.position_location, (generic_location + 4 + 3) & ~3u);
    CHECK_EQ(info.vpc_stride, info.position_location + 4);
    CHECK_EQ(s.reg(kVpcVsCntl), kVpcVsCntl_StrideInVpc.place(info.vpc_stride) | kVpcVsCntl_Positionloc.place(info.position_location) |
                                    kVpcVsCntl_Psizeloc.place(0xff));
    CHECK_EQ(s.reg(kPcVsCntl), kPcVsCntl_StrideInVpc.place(info.vpc_stride));
    CHECK_EQ(mapped_location(s, c.vs.metadata.target[ir3::kTargetPosition]), info.position_location);
    CHECK_EQ(mapped_location(s, c.vs.metadata.outputs[1].location), generic_location);
    CHECK_EQ(s.reg(kVpcVsSivCntl), 0xffff);
    CHECK_EQ(s.reg(kVpcVsClipCullCntl), 0xffff00);
    CHECK_EQ(s.reg(kVpcRastCntl), hw::kPolymodeTriangles);
    CHECK_EQ(s.reg(kPcCntl), 0);
    // The fragment side: VPC_PS_CNTL takes the varyings, one texture, colour 0 from the shader's output.
    CHECK(kVpcPsCntl_Varying.take(s.reg(kVpcPsCntl)) == 1);
    CHECK(kVpcPsCntl_Numnonposvar.take(s.reg(kVpcPsCntl)) >= c.fs.metadata.target[ir3::kTargetVaryingComponents]);
    CHECK_EQ(s.reg(kSpPsWaveCntl), kSpPsWaveCntl_Varyings.place(1));
    CHECK_EQ(s.reg(kSpPsTsize), 1);
    CHECK_EQ(s.reg(kSpVsTsize), 0);
    CHECK_EQ(info.fs_textures, 1);
    CHECK(!info.fs_late_z);
    CHECK_EQ(s.reg(kSpPsMrtCntl), 1);
    CHECK_EQ(s.reg(kRbPsMrtCntl), 1);
    CHECK_EQ(kSpPsOutput_Regid.take(s.reg(kSpPsOutput)), c.fs.metadata.outputs[0].location);
    CHECK_EQ(info.vs_constlen, c.vs.metadata.target[ir3::kTargetConstlen]);
    CHECK_EQ(info.fs_constlen, c.fs.metadata.target[ir3::kTargetConstlen]);
  }
}

void test_program_variants() {
  // A point size goes after the position; the stride grows by a slot.
  {
    Compiled c(g_arena);
    CHECK(compile(kA660, kVertexPsize, kAllTargets, &c));
    const ir3::ChipInfo chip_isa = isa(kA660);
    AttributeFetch a;
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    ProgramInput in = program_input(chip_isa, c, &a, 1);
    in.color_targets = 3;
    in.fs_color0_writes_all = true;
    ProgramInfo info;
    CHECK(emit_program(in, w, &info) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK(s.ok);
    CHECK_EQ(info.vpc_stride, info.position_location + 8);
    CHECK_EQ(kVpcVsCntl_Psizeloc.take(s.reg(kVpcVsCntl)), info.position_location + 4);
    CHECK_EQ(kPcVsCntl_Psize.take(s.reg(kPcVsCntl)), 1);
    CHECK_EQ(s.reg(kSpPsMrtCntl), 3);
    // Every target takes COLOR[0].
    const uint32_t color0 = kSpPsOutput_Regid.take(s.reg(kSpPsOutput));
    CHECK_EQ(color0, c.fs.metadata.outputs[0].location);
    for (uint32_t k = 1; k < 3; ++k) CHECK_EQ(kSpPsOutput_Regid.take(s.reg(kSpPsOutput + k * kSpPsOutputStride)), color0);
    // No texture: TSIZE 0.
    CHECK_EQ(s.reg(kSpPsTsize), 0);
  }
  // Without COLOR0_WRITES_ALL a target the shader does not write gets no register (0xfc).
  {
    Compiled c(g_arena);
    CHECK(compile(kA610, kVertex, kFragment, &c));
    const ir3::ChipInfo chip_isa = isa(kA610);
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    ProgramInput in = program_input(chip_isa, c, nullptr, 0);
    in.color_targets = 2;
    ProgramInfo info;
    CHECK(emit_program(in, w, &info) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(kSpPsOutput_Regid.take(s.reg(kSpPsOutput + kSpPsOutputStride)), ir3::kRegNotUsed);
    // No attributes: nothing fetched.
    CHECK_EQ(s.reg(kVfdCntl0), 0);
    CHECK_EQ(info.fetches, 0);
  }
  // A shader that may discard needs LATE_Z.
  {
    Compiled c(g_arena);
    CHECK(compile(kA610, kVertex, kDiscard, &c));
    const ir3::ChipInfo chip_isa = isa(kA610);
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    ProgramInfo info;
    CHECK(emit_program(program_input(chip_isa, c, nullptr, 0), w, &info) == StateStatus::Ok);
    CHECK(info.fs_late_z);
  }
}

void test_program_refusals() {
  Compiled c(g_arena);
  CHECK(compile(kA610, kVertex, kFragment, &c));
  const ir3::ChipInfo a610 = isa(kA610);
  const ir3::ChipInfo a730 = isa(kA730);
  AttributeFetch good;
  auto refused = [&](ProgramInput in, StateStatus expected) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    const StateStatus status = emit_program(in, w, nullptr);
    CHECK(status == expected);
    CHECK_EQ(list.count(), 0);
  };
  ProgramInput in = program_input(a610, c, &good, 1);
  ProgramInput bad = in;
  bad.isa = nullptr;
  refused(bad, StateStatus::BadArgument);
  bad = in;
  bad.isa = &a730;
  refused(bad, StateStatus::BadArgument);
  bad = in;
  bad.vs = nullptr;
  refused(bad, StateStatus::BadArgument);
  bad = in;
  bad.vs = &c.fs.metadata;   // a fragment shader as the vertex stage
  refused(bad, StateStatus::BadArgument);
  bad = in;
  bad.fs = &c.vs.metadata;
  refused(bad, StateStatus::BadArgument);
  for (uint32_t targets : {0u, 9u}) {
    bad = in;
    bad.color_targets = targets;
    refused(bad, StateStatus::BadArgument);
  }
  bad = in;
  bad.vs_code = 0x10040;
  refused(bad, StateStatus::BadArgument);
  bad = in;
  bad.fs_code = 0;
  refused(bad, StateStatus::BadArgument);
  AttributeFetch many[kMaxFetches + 1];
  bad = in;
  bad.attributes = ArrayView<const AttributeFetch>(many, kMaxFetches + 1);
  refused(bad, StateStatus::BadArgument);
  AttributeFetch a;
  bad = in;
  bad.attributes = ArrayView<const AttributeFetch>(&a, 1);
  a = AttributeFetch();
  a.input = 2;   // the shader has two inputs
  refused(bad, StateStatus::BadArgument);
  a = AttributeFetch();
  a.offset = 0x1000;
  refused(bad, StateStatus::BadArgument);
  a = AttributeFetch();
  a.buffer = 32;
  refused(bad, StateStatus::BadArgument);
  a = AttributeFetch();
  a.swap = 4;
  refused(bad, StateStatus::BadArgument);
  a = AttributeFetch();
  a.instanced = true;
  a.step_rate = 0;
  refused(bad, StateStatus::BadArgument);
  // A vertex shader that samples, and one without a position.
  gpu::ShaderMetadata textured = c.vs.metadata;
  textured.samplers_used = 1;
  bad = in;
  bad.vs = &textured;
  refused(bad, StateStatus::Unsupported);
  gpu::ShaderMetadata no_position = c.vs.metadata;
  no_position.target[ir3::kTargetPosition] = ir3::kTargetNoRegister;
  bad = in;
  bad.vs = &no_position;
  refused(bad, StateStatus::BadArgument);
}

void test_program_out_of_memory() {
  Compiled c(g_arena);
  CHECK(compile(kA660, kVertex, kFragment, &c));
  const ir3::ChipInfo chip_isa = isa(kA660);
  AttributeFetch a;
  bool reached_ok = false;
  for (uint32_t n = 0; n < 64 && !reached_ok; ++n) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    g_arena.fail_after(n);
    const StateStatus status = emit_program(program_input(chip_isa, c, &a, 1), w, nullptr);
    g_arena.clear_failures();
    CHECK(status == StateStatus::Ok || status == StateStatus::Writer);
    reached_ok = status == StateStatus::Ok;
  }
  CHECK(reached_ok);
}

void test_raster() {
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    RasterInput in;
    in.cull_back = true;
    in.front_cw = true;
    in.depth_test = true;
    in.depth_write = true;
    in.depth_func = hw::kFuncLess;
    CHECK(emit_raster(in, w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK(s.ok);
    CHECK_EQ(s.reg(kGrasClCntl), kGrasClCntl_ZeroGbScaleZ.place(1) | kGrasClCntl_VpClipCodeIgnore.place(1));
    CHECK_EQ(s.reg(kGrasSuCntl), kGrasSuCntl_CullBack.place(1) | kGrasSuCntl_FrontCw.place(1) | kGrasSuCntl_Linehalfwidth.place(2));
    CHECK_EQ(s.reg(kGrasSuPointMinmax), 16u | 16u << 16);
    CHECK_EQ(s.reg(kGrasSuPointSize), 16);
    CHECK_EQ(s.reg(kGrasSuPolyOffsetScale), 0);
    CHECK_EQ(s.reg(kGrasSuPolyOffsetScale + 2), 0);
    CHECK_EQ(s.reg(kRbDepthCntl), kRbDepthCntl_ZTestEnable.place(1) | kRbDepthCntl_ZWriteEnable.place(1) | kRbDepthCntl_Zfunc.place(hw::kFuncLess) |
                                      kRbDepthCntl_ZReadEnable.place(1));
    CHECK_EQ(s.reg(kGrasSuDepthCntl), 1);
    CHECK_EQ(s.reg(kRbDepthPlaneCntl), hw::kEarlyZ);
    CHECK_EQ(s.reg(kGrasSuDepthPlaneCntl), hw::kEarlyZ);
    CHECK_EQ(s.reg(kRbStencilCntl), 0);
    CHECK_EQ(s.reg(kGrasSuStencilCntl), 0);
    CHECK_EQ(s.reg(kRbStencilMask), 0xffff);
  }
  // A shader that discards, and a depth write alone: LATE_Z, the write as an ALWAYS test. No depth clip: clamp.
  for (int variant = 0; variant < 2; ++variant) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    RasterInput in;
    in.depth_test = variant == 0;
    in.depth_write = true;
    in.late_z = variant == 0;
    in.depth_clip = false;
    CHECK(emit_raster(in, w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.reg(kRbDepthPlaneCntl), hw::kLateZ);
    CHECK_EQ(s.reg(kGrasSuDepthPlaneCntl), hw::kLateZ);
    CHECK_EQ(kRbDepthCntl_Zfunc.take(s.reg(kRbDepthCntl)), variant == 0 ? hw::kFuncLequal : hw::kFuncAlways);
    CHECK_EQ(kRbDepthCntl_ZTestEnable.take(s.reg(kRbDepthCntl)), 1);
    CHECK_EQ(kRbDepthCntl_ZClampEnable.take(s.reg(kRbDepthCntl)), 1);
    CHECK_EQ(s.reg(kGrasClCntl), kGrasClCntl_ZnearClipDisable.place(1) | kGrasClCntl_ZfarClipDisable.place(1) | kGrasClCntl_ZClampEnable.place(1) |
                                     kGrasClCntl_ZeroGbScaleZ.place(1) | kGrasClCntl_VpClipCodeIgnore.place(1));
  }
  // No depth at all: LATE_Z, nothing tested.
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    CHECK(emit_raster(RasterInput(), w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.reg(kRbDepthCntl), kRbDepthCntl_Zfunc.place(hw::kFuncAlways));
    CHECK_EQ(s.reg(kGrasSuDepthCntl), 0);
    CHECK_EQ(s.reg(kRbDepthPlaneCntl), hw::kLateZ);
  }
  // Stencil with a separate back face; then the back taking the front's state.
  for (bool separate : {true, false}) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    RasterInput in;
    in.stencil = true;
    in.separate_back = separate;
    in.front = {hw::kFuncEqual, 1, hw::kStencilReplace, 3, 0x12, 0x0f, 0xf0};
    in.back = {hw::kFuncGreater, 4, 5, 6, 0x34, 0x3c, 0xc3};
    CHECK(emit_raster(in, w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    const StencilFace& b = separate ? in.back : in.front;
    CHECK_EQ(s.reg(kRbStencilCntl), kRbStencilCntl_StencilEnable.place(1) | kRbStencilCntl_StencilEnableBf.place(separate ? 1 : 0) |
                                        kRbStencilCntl_StencilRead.place(1) | kRbStencilCntl_Func.place(hw::kFuncEqual) |
                                        kRbStencilCntl_Fail.place(1) | kRbStencilCntl_Zpass.place(hw::kStencilReplace) |
                                        kRbStencilCntl_Zfail.place(3) | kRbStencilCntl_FuncBf.place(b.func) | kRbStencilCntl_FailBf.place(b.fail) |
                                        kRbStencilCntl_ZpassBf.place(b.zpass) | kRbStencilCntl_ZfailBf.place(b.zfail));
    CHECK_EQ(s.reg(kGrasSuStencilCntl), 1);
    CHECK_EQ(s.reg(kRbStencilRefCntl), 0x12u | uint32_t{b.ref} << 8);
    CHECK_EQ(s.reg(kRbStencilMask), 0x0fu | uint32_t{b.mask} << 8);
    CHECK_EQ(s.reg(kRbStencilWriteMask), 0xf0u | uint32_t{b.write_mask} << 8);
  }
  // Refusals: every enum field one past its range.
  for (int field = 0; field < 9; ++field) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    RasterInput in;
    in.separate_back = true;
    uint8_t* fields[9] = {&in.depth_func, &in.front.func, &in.front.fail, &in.front.zpass, &in.front.zfail,
                          &in.back.func,  &in.back.fail,  &in.back.zpass,  &in.back.zfail};
    *fields[field] = 8;
    CHECK(emit_raster(in, w) == StateStatus::BadArgument);
    CHECK_EQ(list.count(), 0);
  }
}

void test_blend() {
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    BlendInput in;
    in.targets = 2;
    in.independent = true;
    in.target[0].enable = true;
    in.target[0].src_rgb = hw::kFactorSrcAlpha;
    in.target[0].dst_rgb = hw::kFactorOneMinusSrcAlpha;
    in.target[0].op_alpha = hw::kBlendOpMax;
    in.target[1].write_mask = 0x7;
    in.constant[0] = 0x3f800000;
    in.constant[3] = 0x3f000000;
    CHECK(emit_blend(in, w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK(s.ok);
    CHECK_EQ(s.reg(kRbMrtControl), kRbMrtControl_ColorBlendEn.place(1) | kRbMrtControl_AlphaBlendEn.place(1) | kRbMrtControl_RopCode.place(12) |
                                       kRbMrtControl_ComponentEnable.place(0xf));
    CHECK_EQ(s.reg(kRbMrtBlendControl), kRbMrtBlendControl_RgbSrcFactor.place(6) | kRbMrtBlendControl_RgbDestFactor.place(7) |
                                            kRbMrtBlendControl_AlphaSrcFactor.place(1) | kRbMrtBlendControl_AlphaBlendOpcode.place(4));
    CHECK_EQ(s.reg(kRbMrtControl + kRbMrtControlStride), kRbMrtControl_RopCode.place(12) | kRbMrtControl_ComponentEnable.place(0x7));
    for (uint32_t i = 2; i < kMaxColorTargets; ++i) CHECK_EQ(s.reg(kRbMrtControl + i * kRbMrtControlStride), kRbMrtControl_RopCode.place(12));
    CHECK_EQ(s.reg(kRbBlendCntl), kRbBlendCntl_BlendReadsDest.place(3) | kRbBlendCntl_IndependentBlend.place(1) | kRbBlendCntl_SampleMask.place(0xffff));
    CHECK_EQ(s.reg(kSpBlendCntl), kSpBlendCntl_EnableBlend.place(1) | kSpBlendCntl_IndependentBlendEn.place(1));
    CHECK_EQ(s.reg(kRbBlendConstantRedFp32), 0x3f800000);
    CHECK_EQ(s.reg(kRbBlendConstantRedFp32 + 3), 0x3f000000);
  }
  // Refusals.
  auto refused = [](const BlendInput& in) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    CHECK(emit_blend(in, w) == StateStatus::BadArgument);
    CHECK_EQ(list.count(), 0);
  };
  for (uint32_t targets : {0u, 9u}) {
    BlendInput in;
    in.targets = targets;
    refused(in);
  }
  for (uint8_t factor : {uint8_t{2}, uint8_t{3}, uint8_t{17}, uint8_t{18}, uint8_t{19}, uint8_t{24}}) {
    BlendInput in;
    in.targets = 3;
    in.target[2].dst_alpha = factor;
    refused(in);
  }
  for (uint8_t factor : {uint8_t{16}, uint8_t{20}, uint8_t{23}}) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    BlendInput in;
    in.target[0].src_rgb = factor;
    CHECK(emit_blend(in, w) == StateStatus::Ok);
  }
  {
    BlendInput in;
    in.target[0].op_rgb = 5;
    refused(in);
    in = BlendInput();
    in.target[0].write_mask = 0x10;
    refused(in);
  }
  // A bad value past the pass's targets is not looked at.
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    BlendInput in;
    in.target[5].src_rgb = 2;
    CHECK(emit_blend(in, w) == StateStatus::Ok);
  }
}

void test_viewport() {
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    ViewportInput in;
    for (uint32_t i = 0; i < 3; ++i) {
      in.offset[i] = 0x100 + i;
      in.scale[i] = 0x200 + i;
    }
    in.z_min = 0x3e800000;
    in.viewport = {0, 0, 639, 479, false};
    in.scissor = {10, 20, 16383, 300, false};
    CHECK(emit_viewport(in, w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.reg(kGrasClViewportXoffset), 0x100);
    CHECK_EQ(s.reg(kGrasClViewportXoffset + 1), 0x200);
    CHECK_EQ(s.reg(kGrasClViewportXoffset + 4), 0x102);
    CHECK_EQ(s.reg(kGrasClViewportXoffset + 5), 0x202);
    CHECK_EQ(s.reg(kGrasClViewportZclampMin), 0x3e800000);
    CHECK_EQ(s.reg(kGrasClViewportZclampMin + 1), 0x3f800000);
    CHECK_EQ(s.reg(kRbViewportZclampMin), 0x3e800000);
    CHECK_EQ(s.reg(kRbViewportZclampMax), 0x3f800000);
    CHECK_EQ(s.reg(kGrasScViewportScissorTl), 0);
    CHECK_EQ(s.reg(kGrasScViewportScissorBr), 639u | 479u << 16);
    CHECK_EQ(s.reg(kGrasScScreenScissorTl), 10u | 20u << 16);
    CHECK_EQ(s.reg(kGrasScScreenScissorBr), 16383u | 300u << 16);
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    ViewportInput in;
    in.scissor.empty = true;
    in.scissor.x0 = 9999999;   // ignored when empty
    CHECK(emit_viewport(in, w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.reg(kGrasScScreenScissorTl), 1u | 1u << 16);
    CHECK_EQ(s.reg(kGrasScScreenScissorBr), 0);
  }
  for (int variant = 0; variant < 4; ++variant) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    ViewportInput in;
    Rect& r = variant < 2 ? in.viewport : in.scissor;
    if (variant % 2 == 0) {
      r = {0, 0, 16384, 10, false};
    } else {
      r = {5, 5, 4, 10, false};
    }
    CHECK(emit_viewport(in, w) == StateStatus::BadArgument);
    CHECK_EQ(list.count(), 0);
  }
}

void test_vertex_buffers() {
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    const VertexBuffer buffers[2] = {{0x123456789000ull, 4096, 12}, {0x2000, 64, 4095}};
    CHECK(emit_vertex_buffers(ArrayView<const VertexBuffer>(buffers, 2), w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(reg64(s, kVfdVertexBufferBase), 0x123456789000ull);
    CHECK_EQ(s.reg(kVfdVertexBufferSize), 4096);
    CHECK_EQ(s.reg(kVfdVertexBufferStride), 12);
    CHECK_EQ(reg64(s, kVfdVertexBufferBase + kVfdVertexBufferBaseStride), 0x2000);
    CHECK_EQ(s.reg(kVfdVertexBufferStride + kVfdVertexBufferStrideStride), 4095);
    for (uint32_t i = 2; i < kMaxVertexBuffers; ++i) {
      CHECK_EQ(s.reg(kVfdVertexBufferSize + i * kVfdVertexBufferSizeStride), 0);
      CHECK_EQ(reg64(s, kVfdVertexBufferBase + i * kVfdVertexBufferBaseStride), 0);
    }
  }
  VertexBuffer many[kMaxVertexBuffers + 1];
  const VertexBuffer high{1ull << 49, 4, 4}, wide{0x1000, 4, 4096};
  for (ArrayView<const VertexBuffer> bad : {ArrayView<const VertexBuffer>(many, kMaxVertexBuffers + 1), ArrayView<const VertexBuffer>(&high, 1),
                                           ArrayView<const VertexBuffer>(&wide, 1)}) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    CHECK(emit_vertex_buffers(bad, w) == StateStatus::BadArgument);
    CHECK_EQ(list.count(), 0);
  }
}

void test_textures() {
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    CHECK(emit_textures(0x1000040, 0x2000010, 3, w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.count_packets(ir3::kOpLoadState6Frag), 2);
    const int first = s.find_packet(ir3::kOpLoadState6Frag);
    const int second = s.find_packet(ir3::kOpLoadState6Frag, static_cast<size_t>(first) + 1);
    CHECK(first >= 0 && second > first);
    if (first >= 0 && second > first) {
      // DST_OFF 0, STATE_TYPE [15:14], STATE_SRC [17:16] INDIRECT, STATE_BLOCK [21:18] SB6_FS_TEX, NUM_UNIT [31:22].
      const std::vector<uint32_t>& sp = s.items[first].payload;
      const std::vector<uint32_t>& tp = s.items[second].payload;
      CHECK_EQ(sp.size(), 3);
      CHECK_EQ(tp.size(), 3);
      CHECK_EQ(sp[0], 0u << 14 | 2u << 16 | 4u << 18 | 3u << 22);
      CHECK_EQ(tp[0], 1u << 14 | 2u << 16 | 4u << 18 | 3u << 22);
      CHECK_EQ(sp[1], 0x2000010);
      CHECK_EQ(tp[1], 0x1000040);
    }
    CHECK_EQ(reg64(s, kSpPsSamplerBase), 0x2000010);
    CHECK_EQ(reg64(s, kSpPsTexmemobjBase), 0x1000040);
    CHECK_EQ(s.reg(kSpPsTsize), 3);
  }
  struct Bad {
    uint64_t textures, samplers;
    uint32_t count;
  };
  for (const Bad& b : {Bad{0x1000, 0x2000, 0}, Bad{0x1000, 0x2000, 17}, Bad{0x1020, 0x2000, 1}, Bad{0x1000, 0x2008, 1}, Bad{0, 0x2000, 1},
                       Bad{0x1000, 0, 1}, Bad{1ull << 49, 0x2000, 1}, Bad{0x1000, 1ull << 49, 1}}) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    CHECK(emit_textures(b.textures, b.samplers, b.count, w) == StateStatus::BadArgument);
    CHECK_EQ(list.count(), 0);
  }
}

void test_constants() {
  const ir3::ChipInfo a610 = isa(kA610);
  const uint32_t data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  for (ir3::Stage stage : {ir3::Stage::Vertex, ir3::Stage::Fragment}) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    CHECK(emit_constants(a610, stage, 4, ArrayView<const uint32_t>(data, 8), w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    const uint8_t opcode = stage == ir3::Stage::Vertex ? ir3::kOpLoadState6Geom : ir3::kOpLoadState6Frag;
    CHECK_EQ(s.count_packets(opcode), 1);
    const int p = s.find_packet(opcode);
    if (p >= 0) {
      const std::vector<uint32_t>& payload = s.items[p].payload;
      CHECK(payload.size() == 3 + 8);
      if (payload.size() == 11) {
        CHECK_EQ(payload[0] >> 14 & 3, 1);    // ST6_CONSTANTS
        CHECK_EQ(payload[0] >> 16 & 3, 0);    // SS6_DIRECT
        CHECK_EQ(payload[0] >> 22, 2);        // two vec4
        CHECK_EQ(payload[3], 1);
        CHECK_EQ(payload[10], 8);
      }
    }
  }
  // Cut at constlen: only the first vec4 of three.
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    CHECK(emit_constants(a610, ir3::Stage::Vertex, 1, ArrayView<const uint32_t>(data, 8), w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    const int p = s.find_packet(ir3::kOpLoadState6Geom);
    CHECK(p >= 0);
    if (p >= 0) CHECK_EQ(s.items[p].payload.size(), 3 + 4);
  }
  // Nothing to load.
  for (uint32_t constlen : {0u, 4u}) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    const uint32_t count = constlen == 0 ? 8 : 0;
    CHECK(emit_constants(a610, ir3::Stage::Fragment, constlen, ArrayView<const uint32_t>(data, count), w) == StateStatus::Ok);
    CHECK_EQ(list.count(), 0);
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    CHECK(emit_constants(a610, ir3::Stage::Compute, 4, ArrayView<const uint32_t>(data, 8), w) == StateStatus::BadArgument);
    CHECK(emit_constants(isa(kA730), ir3::Stage::Vertex, 4, ArrayView<const uint32_t>(data, 8), w) == StateStatus::BadArgument);
    CHECK_EQ(list.count(), 0);
  }
}

void test_draw() {
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    DrawInput in;
    in.count = 6;
    in.instances = 2;
    in.first_vertex = 10;
    in.first_instance = 3;
    CHECK(emit_draw(in, w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.reg(kVfdIndexOffset), 10);
    CHECK_EQ(s.reg(kVfdInstanceStartOffset), 3);
    const int p = s.find_packet(op::kCpDrawIndxOffset);
    CHECK(p >= 0);
    if (p >= 0) {
      CHECK(s.items[p].payload == (std::vector<uint32_t>{hw::kPrimTriList | 2u << 6, 2, 6}));
    }
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    DrawInput in;
    in.primitive = hw::kPrimLineStrip;
    in.indexed = true;
    in.index_size = hw::kIndexSize32;
    in.index_address = 0x100000004ull;
    in.max_indices = 100;
    in.count = 50;
    in.vertex_offset = -5;
    in.use_visibility = true;
    CHECK(emit_draw(in, w) == StateStatus::Ok);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.reg(kVfdIndexOffset), 0xfffffffbu);
    const int p = s.find_packet(op::kCpDrawIndxOffset);
    CHECK(p >= 0);
    if (p >= 0) {
      CHECK(s.items[p].payload == (std::vector<uint32_t>{hw::kPrimLineStrip | 0u << 6 | 1u << 8 | 2u << 10, 1, 50, 0, 4, 1, 100}));
    }
  }
  // Nothing to draw.
  for (int variant = 0; variant < 2; ++variant) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    DrawInput in;
    in.count = variant == 0 ? 0 : 3;
    in.instances = variant == 0 ? 1 : 0;
    CHECK(emit_draw(in, w) == StateStatus::Ok);
    CHECK_EQ(list.count(), 0);
  }
  // Refusals.
  for (int variant = 0; variant < 7; ++variant) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    DrawInput in;
    in.count = 3;
    in.indexed = true;
    in.index_address = 0x1000;
    in.max_indices = 3;
    switch (variant) {
      case 0: in.primitive = 0x40; break;
      case 1: in.index_size = 0; break;            // 8-bit indices
      case 2: in.index_size = 3; break;
      case 3: in.index_address = 0x1001; break;    // 16-bit indices on an odd address
      case 4: in.index_size = hw::kIndexSize32; in.index_address = 0x1002; break;
      case 5: in.max_indices = 2; break;
      case 6: in.index_address = 1ull << 49; break;
    }
    CHECK(emit_draw(in, w) == StateStatus::BadArgument);
    CHECK_EQ(list.count(), 0);
  }
}

void test_sink() {
  // A masked write merges with the base; a full write replaces it; a masked write with no base merges with zero.
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  A6xxPm4Sink sink(w);
  CHECK(sink.set_base(0xab00, 0x5));
  CHECK(sink.write_register(0xab00, 0x8, 0x8));
  CHECK(sink.write_register(0xab00, 0x0, 0x1));
  CHECK(sink.write_register(0x8005, 0x40, 0xc0));
  const uint32_t body[2] = {7, 9};
  CHECK(sink.load_state(ir3::kOpLoadState6Geom, ArrayView<const uint32_t>(body, 2)));
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK_EQ(s.items.size(), 5);
  if (s.items.size() == 5) {
    CHECK_EQ(s.items[0].value, 0x5);
    CHECK_EQ(s.items[1].value, 0xd);
    CHECK_EQ(s.items[2].value, 0xc);
    CHECK_EQ(s.items[3].value, 0x40);
    CHECK(s.items[4].payload == (std::vector<uint32_t>{7, 9}));
  }
  // The table of masked registers is bounded.
  List<uint32_t> l2(g_arena);
  StreamWriter w2(Generation::A6xx, l2);
  A6xxPm4Sink full(w2);
  bool refused = false;
  for (uint32_t i = 0; i < 64 && !refused; ++i) refused = !full.write_register(0x9000 + i, 1, 1);
  CHECK(refused);
  CHECK(state_status_name(StateStatus::Writer)[0] != '?');
}

}  // namespace

int main() {
  test_sink();
  test_program();
  test_program_variants();
  test_program_refusals();
  test_program_out_of_memory();
  test_raster();
  test_blend();
  test_viewport();
  test_vertex_buffers();
  test_textures();
  test_constants();
  test_draw();
  CHECK_EQ(g_arena.live_heap_allocations() + g_arena.live_device_allocations(), 0);
  if (g_failed != 0) {
    printf("AdrenoA6xxStateTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxStateTest: all passed\n");
  return 0;
}
