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

// The 3D state of the A7xx unit as PM4 (AdrenoA7xxState, AdrenoA7xxPass; docs/Hardware/Qualcomm/AdrenoA7xx.md 11, AdrenoA6xx.md 11.5-11.10) run
// on the CP/RB model of FakeAdrenoA7xxStream.hpp: the program state of a vertex and fragment shader compiled by the unit's Ir3 backend (stage
// registers, vertex fetch, varying linkage and position slot, fragment outputs), raster, depth, stencil, blend and viewport registers, vertex
// buffers, texture state loads, push constants, draw packets, a GMEM render pass whose clears and stores the model carries out on linear and
// TILE6_3 surfaces in several bins (pixels checked), loads, the cache flush order, compute dispatches (direct and indirect, the shared-memory
// and local-buffer limits), every refusal, and the writer's out-of-memory path at every allocation.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "FakeAdrenoA7xxCp.hpp"
#include "FakeAdrenoA7xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxStreams.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using namespace hardware::adreno_a7xx::reg::gpu;
using drivertest::FakeA7xxAllocator;
using drivertest::FakeA7xxStreamModel;
namespace op = hardware::adreno_cs::op;
namespace ir3 = hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA730 = 0x07030001, kA750 = 0x43051401;

const ChipConfig& chip(uint32_t id) {
  const Identity identity = identify_chip_id(id);
  if (identity.chip == nullptr) {
    printf("no chip %08x\n", id);
    abort();
  }
  return *identity.chip;
}

ir3::ChipInfo isa(uint32_t id) {
  const Optional<ir3::ChipInfo> info = ir3::identify_chip(id);
  if (!info.has_value()) {
    printf("no ir3 chip %08x\n", id);
    abort();
  }
  return *info;
}

bool run(FakeA7xxStreamModel& model, const List<uint32_t>& stream) {
  std::vector<uint32_t> words(stream.count());
  for (uint64_t i = 0; i < stream.count(); ++i) words[i] = stream[i];
  const bool ok = model.run(words.data(), words.size());
  if (!ok) printf("model: %s\n", model.error ? model.error : "?");
  return ok;
}

const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
    "  0: ADD TEMP[0], IN[0], CONST[1]\n  1: MOV OUT[0], TEMP[0]\n  2: MOV OUT[1], IN[1]\n  3: END\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
                        "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n  1: MUL OUT[0], TEMP[0], IN[0]\n  2: END\n";

struct Compiled {
  explicit Compiled(allocators::IAllocator& a) : vs(a), fs(a) {}
  gpu::ShaderBinary vs, fs;
};

bool compile(allocators::IAllocator& allocator, uint32_t chip_id, Compiled* out) {
  UniquePointer<ir3::AdrenoIr3ShaderBackend> backend = make_shader_backend(allocator, chip_id);
  if (!backend) return false;
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Vertex;
  source.text = StringView(kVertex);
  if (backend->compile(source, gpu::ShaderOptions(), out->vs) != gpu::ShaderError::None) {
    printf("vs: %s\n", out->vs.message);
    return false;
  }
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = StringView(kFragment);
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

void test_program() {
  FakeA7xxAllocator allocator;
  for (uint32_t id : {kA730, kA750}) {
    Compiled c(allocator);
    CHECK(compile(allocator, id, &c));
    const ir3::ChipInfo chip_isa = isa(id);
    AttributeFetch attributes[2];
    attributes[0].input = 0;
    attributes[0].format = kFmt32Float;   // the shader reads it as a float; the format here is only carried to VFD_FETCH_INSTR
    attributes[1].input = 1;
    attributes[1].buffer = 1;
    attributes[1].offset = 16;
    attributes[1].format = kFmt8888Unorm;
    attributes[1].swap = kSwapWxyz;
    attributes[1].instanced = true;
    attributes[1].step_rate = 3;
    List<uint32_t> stream(allocator);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A7xx, stream);
    ProgramInfo info;
    const StateStatus s = emit_program(program_input(chip_isa, c, attributes, 2), w, &info);
    CHECK(s == StateStatus::Ok);
    FakeA7xxStreamModel model;
    CHECK(run(model, stream));
    // The stages: VS and FS enabled at their code, HS/DS/GS off.
    CHECK_EQ(model.reg(kSpUpdateCntl), kStartSpUpdateCntl);
    CHECK_EQ(model.reg(kSpHsConfig), 0);
    CHECK_EQ(model.reg(kSpGsConfig), 0);
    CHECK_EQ(model.reg64(kSpVsBase), 0x10000);
    CHECK_EQ(model.reg64(kSpPsBase), 0x20000);
    CHECK(model.reg(kSpVsConfig) & 0x100);   // ENABLED
    CHECK_EQ(model.reg(kSpVsInstrSize), c.vs.metadata.target[ir3::kTargetInstrlen]);
    // Vertex fetch: two buffers, two decodes; the second instanced from buffer 1 at 16 with its step rate.
    CHECK_EQ(model.reg(kVfdCntl0), 2u | 2u << 8);
    const uint32_t f1 = model.reg(kVfdFetchInstrInstr + kVfdFetchInstrInstrStride);
    CHECK_EQ(kVfdFetchInstrInstr_Idx.take(f1), 1);
    CHECK_EQ(kVfdFetchInstrInstr_Offset.take(f1), 16);
    CHECK_EQ(kVfdFetchInstrInstr_Instanced.take(f1), 1);
    CHECK_EQ(kVfdFetchInstrInstr_Format.take(f1), kFmt8888Unorm);
    CHECK_EQ(kVfdFetchInstrInstr_Swap.take(f1), kSwapWxyz);
    CHECK_EQ(kVfdFetchInstrInstr_Float.take(f1), 1);
    CHECK_EQ(model.reg(kVfdFetchInstrStepRate + kVfdFetchInstrStepRateStride), 3);
    // Linkage: GENERIC[0] at the FS input's location, the position after the varyings.
    CHECK_EQ(info.position_location % 4, 0);
    CHECK(info.position_location >= c.fs.metadata.target[ir3::kTargetVaryingComponents]);
    CHECK_EQ(kVpcVsCntl_Positionloc.take(model.reg(kVpcVsCntl)), info.position_location);
    CHECK_EQ(kVpcVsCntl_StrideInVpc.take(model.reg(kVpcVsCntl)), info.position_location + 4);
    CHECK_EQ(kVpcVsCntl_Psizeloc.take(model.reg(kVpcVsCntl)), 0xff);
    CHECK_EQ(kPcVsCntl_StrideInVpc.take(model.reg(kPcVsCntl)), info.vpc_stride);
    // The fragment shader samples unit 0: one texture.
    CHECK_EQ(info.fs_textures, 1);
    CHECK_EQ(model.reg(kSpPsTsize), 1);
    CHECK_EQ(model.reg(kSpPsWaveCntl) & 2u, 2u);   // VARYINGS
    CHECK_EQ(kRbPsMrtCntl_Mrt.take(model.reg(kRbPsMrtCntl)), 1);
    CHECK(!info.fs_late_z);
    // A7xx fetches shader code on demand from SP_xS_BASE (Ir3ShaderIsa.md 12): no CP_LOAD_STATE6 of shader code is emitted.
    CHECK_EQ(model.count_ops(ir3::kOpLoadState6Geom) + model.count_ops(ir3::kOpLoadState6Frag), 0);
  }
}

void test_program_refusals() {
  FakeA7xxAllocator allocator;
  Compiled c(allocator);
  CHECK(compile(allocator, kA730, &c));
  const ir3::ChipInfo chip_isa = isa(kA730);
  List<uint32_t> stream(allocator);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A7xx, stream);
  AttributeFetch a;
  ProgramInput in = program_input(chip_isa, c, &a, 1);
  in.vs_code = 0x10040;   // not 128-byte aligned
  CHECK(emit_program(in, w, nullptr) == StateStatus::BadArgument);
  in = program_input(chip_isa, c, &a, 1);
  in.color_targets = 9;
  CHECK(emit_program(in, w, nullptr) == StateStatus::BadArgument);
  in = program_input(chip_isa, c, &a, 1);
  in.fs = &c.vs.metadata;   // wrong stage
  CHECK(emit_program(in, w, nullptr) == StateStatus::BadArgument);
  a.input = 5;   // the vertex shader has two inputs
  in = program_input(chip_isa, c, &a, 1);
  CHECK(emit_program(in, w, nullptr) == StateStatus::BadArgument);
  a.input = 0;
  a.offset = 0x1000;
  CHECK(emit_program(in, w, nullptr) == StateStatus::BadArgument);
  a.offset = 0;
  a.buffer = 32;
  CHECK(emit_program(in, w, nullptr) == StateStatus::BadArgument);
  // A vertex shader that samples: this device has no vertex texture state.
  gpu::ShaderMetadata sampling = c.vs.metadata;
  sampling.samplers_used = 1;
  a.buffer = 0;
  in = program_input(chip_isa, c, &a, 1);
  in.vs = &sampling;
  CHECK(emit_program(in, w, nullptr) == StateStatus::Unsupported);
  CHECK(stream.count() == 0);   // refused before writing
  // Out of memory at every allocation of the stream.
  for (int64_t fail = 0; fail < 64; ++fail) {
    FakeA7xxAllocator limited;
    limited.fail_at = fail;
    List<uint32_t> s(limited);
    adreno_cs::StreamWriter lw(adreno_cs::Generation::A7xx, s);
    const StateStatus st = emit_program(program_input(chip_isa, c, &a, 1), lw, nullptr);
    if (st == StateStatus::Ok) break;
    CHECK(st == StateStatus::Writer);
  }
}

void test_raster_blend_viewport() {
  FakeA7xxAllocator allocator;
  List<uint32_t> stream(allocator);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A7xx, stream);
  RasterInput r;
  r.cull_back = true;
  r.front_cw = true;
  r.depth_test = true;
  r.depth_write = true;
  r.depth_func = hw::kFuncLess;
  r.stencil = true;
  r.front.func = hw::kFuncEqual;
  r.front.zpass = hw::kStencilReplace;
  r.front.ref = 0x42;
  r.front.mask = 0x0f;
  r.front.write_mask = 0xf0;
  CHECK(emit_raster(r, w) == StateStatus::Ok);
  FakeA7xxStreamModel model;
  CHECK(run(model, stream));
  const uint32_t su = model.reg(kGrasSuCntl);
  CHECK_EQ(kGrasSuCntl_CullBack.take(su), 1);
  CHECK_EQ(kGrasSuCntl_CullFront.take(su), 0);
  CHECK_EQ(kGrasSuCntl_FrontCw.take(su), 1);
  const uint32_t depth = model.reg(kRbDepthCntl);
  CHECK_EQ(kRbDepthCntl_ZTestEnable.take(depth), 1);
  CHECK_EQ(kRbDepthCntl_ZWriteEnable.take(depth), 1);
  CHECK_EQ(kRbDepthCntl_Zfunc.take(depth), hw::kFuncLess);
  CHECK_EQ(model.reg(kRbDepthPlaneCntl), hw::kEarlyZ);
  CHECK_EQ(model.reg(kGrasSuDepthPlaneCntl), hw::kEarlyZ);
  const uint32_t st = model.reg(kRbStencilCntl);
  CHECK_EQ(kRbStencilCntl_StencilEnable.take(st), 1);
  CHECK_EQ(kRbStencilCntl_Func.take(st), hw::kFuncEqual);
  CHECK_EQ(kRbStencilCntl_Zpass.take(st), hw::kStencilReplace);
  CHECK_EQ(kRbStencilCntl_FuncBf.take(st), hw::kFuncEqual);   // the back face takes the front state
  CHECK_EQ(kRbStencilRefCntl_Ref.take(model.reg(kRbStencilRefCntl)), 0x42);
  CHECK_EQ(kRbStencilMask_Mask.take(model.reg(kRbStencilMask)), 0x0f);
  CHECK_EQ(kRbStencilWriteMask_Wrmask.take(model.reg(kRbStencilWriteMask)), 0xf0);
  // A shader that discards, and no depth test: LATE_Z; a write alone tests ALWAYS.
  r.late_z = true;
  stream.clear();
  CHECK(emit_raster(r, w) == StateStatus::Ok);
  FakeA7xxStreamModel late;
  CHECK(run(late, stream));
  CHECK_EQ(late.reg(kRbDepthPlaneCntl), hw::kLateZ);
  r.late_z = false;
  r.depth_test = false;
  stream.clear();
  CHECK(emit_raster(r, w) == StateStatus::Ok);
  FakeA7xxStreamModel write_only;
  CHECK(run(write_only, stream));
  CHECK_EQ(kRbDepthCntl_Zfunc.take(write_only.reg(kRbDepthCntl)), hw::kFuncAlways);
  CHECK_EQ(write_only.reg(kRbDepthPlaneCntl), hw::kLateZ);
  r.depth_func = 8;
  CHECK(emit_raster(r, w) == StateStatus::BadArgument);
  r.depth_func = 1;
  r.back.zfail = 8;
  CHECK(emit_raster(r, w) == StateStatus::BadArgument);

  BlendInput b;
  b.targets = 2;
  b.independent = true;
  b.target[0].enable = true;
  b.target[0].src_rgb = hw::kFactorSrcAlpha;
  b.target[0].dst_rgb = hw::kFactorOneMinusSrcAlpha;
  b.target[1].write_mask = 0x7;
  b.constant[0] = 0x3f800000;
  stream.clear();
  CHECK(emit_blend(b, w) == StateStatus::Ok);
  FakeA7xxStreamModel blend;
  CHECK(run(blend, stream));
  const uint32_t c0 = blend.reg(kRbMrtControl), b0 = blend.reg(kRbMrtBlendControl);
  CHECK_EQ(kRbMrtControl_ColorBlendEn.take(c0), 1);
  CHECK_EQ(kRbMrtControl_ComponentEnable.take(c0), 0xf);
  CHECK_EQ(kRbMrtBlendControl_RgbSrcFactor.take(b0), hw::kFactorSrcAlpha);
  CHECK_EQ(kRbMrtBlendControl_RgbDestFactor.take(b0), hw::kFactorOneMinusSrcAlpha);
  CHECK_EQ(kRbMrtControl_ComponentEnable.take(blend.reg(kRbMrtControl + kRbMrtControlStride)), 0x7);
  CHECK_EQ(kRbMrtControl_ComponentEnable.take(blend.reg(kRbMrtControl + 2 * kRbMrtControlStride)), 0);   // past the pass's targets
  CHECK_EQ(kRbBlendCntl_BlendReadsDest.take(blend.reg(kRbBlendCntl)), 3);
  CHECK_EQ(kRbBlendCntl_IndependentBlend.take(blend.reg(kRbBlendCntl)), 1);
  CHECK_EQ(kSpBlendCntl_EnableBlend.take(blend.reg(kSpBlendCntl)), 1);
  CHECK_EQ(blend.reg(kRbBlendConstantRedFp32), 0x3f800000);
  b.target[0].src_rgb = 24;
  CHECK(emit_blend(b, w) == StateStatus::BadArgument);
  b.target[0].src_rgb = 1;
  b.targets = 0;
  CHECK(emit_blend(b, w) == StateStatus::BadArgument);

  ViewportInput v;
  v.offset[0] = 0x42000000;   // 32.0
  v.scale[0] = 0x42000000;
  v.viewport = {0, 0, 63, 31, false};
  v.scissor = {4, 4, 20, 20, false};
  stream.clear();
  CHECK(emit_viewport(v, w) == StateStatus::Ok);
  FakeA7xxStreamModel vp;
  CHECK(run(vp, stream));
  CHECK_EQ(vp.reg(kGrasClViewportXoffset), 0x42000000);
  CHECK_EQ(vp.reg(kGrasClViewportXoffset + 1), 0x42000000);
  CHECK_EQ(vp.reg(kGrasScViewportScissorBr), 63u | 31u << 16);
  CHECK_EQ(vp.reg(kGrasScScreenScissorTl), 4u | 4u << 16);
  CHECK_EQ(vp.reg(kGrasClViewportZclampMin + 1), 0x3f800000);
  v.scissor.empty = true;
  stream.clear();
  CHECK(emit_viewport(v, w) == StateStatus::Ok);
  FakeA7xxStreamModel empty;
  CHECK(run(empty, stream));
  CHECK((empty.reg(kGrasScScreenScissorTl) & 0xffff) > (empty.reg(kGrasScScreenScissorBr) & 0xffff));
  v.scissor = {5, 0, 4, 0, false};
  CHECK(emit_viewport(v, w) == StateStatus::BadArgument);
  v.scissor = {0, 0, 0x8000, 0, false};
  CHECK(emit_viewport(v, w) == StateStatus::BadArgument);
}

void test_resources_and_draws() {
  FakeA7xxAllocator allocator;
  List<uint32_t> stream(allocator);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A7xx, stream);
  const VertexBuffer buffers[2] = {{0x100000, 4096, 32}, {0x200000, 256, 4}};
  CHECK(emit_vertex_buffers(ArrayView<const VertexBuffer>(buffers, 2), w) == StateStatus::Ok);
  CHECK(emit_textures(0x300000, 0x300400, 2, w) == StateStatus::Ok);
  const ir3::ChipInfo chip_isa = isa(kA730);
  const uint32_t constants[6] = {1, 2, 3, 4, 5, 6};
  CHECK(emit_constants(chip_isa, ir3::Stage::Vertex, 2, ArrayView<const uint32_t>(constants, 6), w) == StateStatus::Ok);
  DrawInput d;
  d.count = 3;
  d.instances = 2;
  d.first_vertex = 5;
  d.first_instance = 1;
  CHECK(emit_draw(d, w) == StateStatus::Ok);
  DrawInput di;
  di.indexed = true;
  di.index_size = hw::kIndexSize32;
  di.index_address = 0x400010;
  di.max_indices = 6;
  di.count = 6;
  di.vertex_offset = -2;
  di.primitive = hw::kPrimLineList;
  CHECK(emit_draw(di, w) == StateStatus::Ok);
  FakeA7xxStreamModel model;
  CHECK(run(model, stream));
  CHECK_EQ(model.reg64(kVfdVertexBufferBase), 0x100000);
  CHECK_EQ(model.reg(kVfdVertexBufferBase + 2), 4096);
  CHECK_EQ(model.reg(kVfdVertexBufferBase + 3), 32);
  CHECK_EQ(model.reg64(kVfdVertexBufferBase + kVfdVertexBufferBaseStride), 0x200000);
  CHECK_EQ(model.reg(kVfdVertexBufferBase + 5 * kVfdVertexBufferBaseStride + 2), 0);   // unbound: size 0
  CHECK_EQ(model.reg64(kSpPsTexmemobjBase), 0x300000);
  CHECK_EQ(model.reg64(kSpPsSamplerBase), 0x300400);
  CHECK_EQ(model.reg(kSpPsTsize), 2);
  // Two CP_LOAD_STATE6_FRAG of the tables (indirect) plus the constants' CP_LOAD_STATE6_GEOM.
  CHECK_EQ(model.count_ops(ir3::kOpLoadState6Frag), 2);
  const size_t load = model.find_op(ir3::kOpLoadState6Frag);
  CHECK(load < model.ops.size() && model.ops[load].payload.size() == 3 && model.ops[load].payload[1] == 0x300400);
  // Draws.
  CHECK_EQ(model.draws.size(), 2);
  if (model.draws.size() == 2) {
    const auto& a = model.draws[0];
    CHECK_EQ(a.payload.size(), 3);
    CHECK_EQ(a.payload[0], uint32_t{hw::kPrimTriList} | uint32_t{hw::kSrcSelAutoIndex} << 6);
    CHECK_EQ(a.payload[1], 2);
    CHECK_EQ(a.payload[2], 3);
    CHECK_EQ(a.regs.at(kVfdIndexOffset), 5);
    CHECK_EQ(a.regs.at(kVfdInstanceStartOffset), 1);
    const auto& b = model.draws[1];
    CHECK_EQ(b.payload.size(), 7);
    CHECK_EQ(b.payload[0], uint32_t{hw::kPrimLineList} | uint32_t{hw::kSrcSelDma} << 6 | uint32_t{hw::kIndexSize32} << 10);
    CHECK_EQ(b.payload[4], 0x400010);
    CHECK_EQ(b.payload[6], 6);
    CHECK_EQ(b.regs.at(kVfdIndexOffset), 0xfffffffeu);
  }
  // Refusals.
  CHECK(emit_textures(0x300010, 0x300400, 2, w) == StateStatus::BadArgument);
  CHECK(emit_textures(0x300000, 0x300404, 2, w) == StateStatus::BadArgument);
  CHECK(emit_textures(0x300000, 0x300400, 0, w) == StateStatus::BadArgument);
  CHECK(emit_textures(0x300000, 0x300400, 17, w) == StateStatus::BadArgument);
  CHECK(emit_constants(chip_isa, ir3::Stage::Compute, 2, ArrayView<const uint32_t>(constants, 6), w) == StateStatus::BadArgument);
  const VertexBuffer high{uint64_t{1} << 49, 4, 4};
  CHECK(emit_vertex_buffers(ArrayView<const VertexBuffer>(&high, 1), w) == StateStatus::BadArgument);
  di.max_indices = 5;
  CHECK(emit_draw(di, w) == StateStatus::BadArgument);
  di.max_indices = 6;
  di.index_address = 0x400012;   // 32-bit indices need 4-byte alignment
  CHECK(emit_draw(di, w) == StateStatus::BadArgument);
  di.index_address = 0x400010;
  di.index_size = 3;
  CHECK(emit_draw(di, w) == StateStatus::BadArgument);
  // Nothing to draw: no packet.
  const uint64_t before = stream.count();
  d.count = 0;
  CHECK(emit_draw(d, w) == StateStatus::Ok);
  CHECK_EQ(stream.count(), before);
}

// GPU memory for the pass model: one host array at a fixed GPU address.
struct Memory {
  static constexpr uint64_t kBase = 0x1000000;
  std::vector<uint8_t> bytes = std::vector<uint8_t>(4u << 20, 0);
  uint8_t* at(uint64_t address, uint64_t size) {
    if (address < kBase || address - kBase > bytes.size() || size > bytes.size() - (address - kBase)) return nullptr;
    return bytes.data() + (address - kBase);
  }
};

void test_render_pass() {
  FakeA7xxAllocator allocator;
  const ChipConfig& a730 = chip(kA730);
  // A 100 x 70 colour target (TILE6_3) and a depth target (TILE6_3), in bins of at most 64 x 32 so the pass needs several.
  SurfaceInput si;
  si.width = 100;
  si.height = 70;
  si.bytes_per_pixel = 4;
  si.tiled = true;
  SurfaceLayout color_layout, depth_layout, linear_layout;
  CHECK(surface_layout(si, &color_layout) == LayoutStatus::Ok);
  si.depth_stencil = true;
  CHECK(surface_layout(si, &depth_layout) == LayoutStatus::Ok);
  si.depth_stencil = false;
  si.tiled = false;
  CHECK(surface_layout(si, &linear_layout) == LayoutStatus::Ok);

  GmemLayout g;
  g.bin_w = 64;
  g.bin_h = 32;
  g.nbins_x = 2;
  g.nbins_y = 3;
  g.base[0] = 0;
  g.base[1] = 64 * 32 * 4;
  g.base[2] = 2 * 64 * 32 * 4;
  g.page_align = 16384;

  Memory memory;
  PassInput p;
  p.chip = &a730;
  p.width = 100;
  p.height = 70;
  p.colors = 2;
  p.gmem = &g;
  PassAttachment& c = p.color[0];
  c.present = true;
  c.format = kFmt8888Unorm;
  c.tile_mode = kTile6_3;
  c.address = Memory::kBase;
  c.pitch = color_layout.level[0].pitch;
  c.clear = true;
  c.clear_value[0] = 0x11223344;
  PassAttachment& l = p.color[1];
  l.present = true;
  l.format = kFmt8888Unorm;
  l.swap = kSwapWxyz;
  l.tile_mode = kTile6Linear;
  l.address = Memory::kBase + 0x100000;
  l.pitch = linear_layout.level[0].pitch;
  l.load = true;
  p.depth.present = true;
  p.depth.format = kFmt32Float;
  p.depth.tile_mode = kTile6_3;
  p.depth.address = Memory::kBase + 0x200000;
  p.depth.pitch = depth_layout.level[0].pitch;
  p.depth.clear = true;
  p.depth.clear_value[0] = 0x3f800000;
  p.depth.store = false;
  // The linear target holds a pattern the pass loads and stores back unchanged.
  for (uint32_t y = 0; y < 70; ++y)
    for (uint32_t x = 0; x < 100; ++x) {
      const uint32_t v = x | y << 8 | 0xab000000u;
      memcpy(memory.bytes.data() + 0x100000 + uint64_t{y} * l.pitch + x * 4, &v, 4);
    }
  // A draw IB2 in GPU memory: one draw.
  List<uint32_t> ib(allocator);
  adreno_cs::StreamWriter iw(adreno_cs::Generation::A7xx, ib);
  DrawInput d;
  d.count = 3;
  CHECK(emit_draw(d, iw) == StateStatus::Ok);
  for (uint64_t i = 0; i < ib.count(); ++i) memcpy(memory.bytes.data() + 0x300000 + i * 4, &ib[i], 4);
  p.draws = Memory::kBase + 0x300000;
  p.draw_dwords = static_cast<uint32_t>(ib.count());

  List<uint32_t> stream(allocator);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A7xx, stream);
  CHECK(emit_render_pass(p, w) == StateStatus::Ok);
  FakeA7xxStreamModel model(a730.gmem_bytes);
  model.memory = [&](uint64_t address, uint64_t size) { return memory.at(address, size); };
  CHECK(run(model, stream));
  // The bins: 2 x 3 = 6, each runs the draw IB2 once.
  CHECK_EQ(model.draws.size(), 6);
  CHECK_EQ(model.count_ops(op::kCpIndirectBuffer), 6);
  // Per bin: colour 0 cleared and stored, colour 1 loaded and stored, depth cleared only.
  CHECK_EQ(model.resolves.size(), 6u * 5);
  // Every pixel of colour 0 holds the clear; colour 1 its pattern.
  bool clear_ok = true, pattern_ok = true;
  const TileSwizzle swizzle{false, 0, 0};
  for (uint32_t y = 0; y < 70; ++y)
    for (uint32_t x = 0; x < 100; ++x) {
      uint64_t off = 0;
      if (!pixel_offset(color_layout, swizzle, 0, x, y, &off)) clear_ok = false;
      uint32_t v = 0;
      memcpy(&v, memory.bytes.data() + off, 4);
      clear_ok &= v == 0x11223344;
      memcpy(&v, memory.bytes.data() + 0x100000 + uint64_t{y} * l.pitch + x * 4, 4);
      pattern_ok &= v == (x | y << 8 | 0xab000000u);
    }
  CHECK(clear_ok);
  CHECK(pattern_ok);
  // Depth was cleared in GMEM but not stored.
  for (const auto& r : model.resolves) CHECK(!(r.buffer_id == 8 && r.type == hw::kBlitStore));
  // State: GMEM CCU placement, bin size, attachment registers, MSAA off, the visibility override.
  CcuLayout ccu;
  uint32_t ccu_cntl = 0;
  CHECK(ccu_layout(a730, true, &ccu) && rb_ccu_cache_cntl(ccu, &ccu_cntl));
  CHECK_EQ(model.reg(kRbCcuCacheCntl), ccu_cntl);
  CHECK_EQ(kGrasScBinCntl_Binw.take(model.reg(kGrasScBinCntl)), 2);
  CHECK_EQ(kGrasScBinCntl_Binh.take(model.reg(kGrasScBinCntl)), 2);
  CHECK_EQ(model.reg(kRbCntl), model.reg(kGrasScBinCntl));
  CHECK_EQ(kRbMrtBufInfo_ColorFormat.take(model.reg(kRbMrtBufInfo)), kFmt8888Unorm);
  CHECK_EQ(kRbMrtBufInfo_ColorTileMode.take(model.reg(kRbMrtBufInfo)), kTile6_3);
  CHECK_EQ(kRbMrtBufInfo_ColorSwap.take(model.reg(kRbMrtBufInfo + kRbMrtBufInfoStride)), kSwapWxyz);
  CHECK_EQ(model.reg(kRbMrtBaseGmem + kRbMrtBaseGmemStride), g.base[1]);
  CHECK_EQ(kRbDepthBufferInfo_DepthFormat.take(model.reg(kRbDepthBufferInfo)), kDepth6_32);
  CHECK_EQ(model.reg(kRbDepthGmemBase), g.base[2]);
  CHECK_EQ(model.reg(kRbStencilBufferInfo), 0);
  CHECK_EQ(model.reg(kGrasScDestMsaaCntl), kGrasScDestMsaaCntl_MsaaDisable.place(1));
  CHECK_EQ(model.reg(kRbBufferCntl), 0);
  CHECK_EQ(model.count_ops(op::kCpSetVisibilityOverride), 1);
  // A7xx 11.2 step 6: BR with CONCURRENT_BIN_DISABLE first.
  CHECK(!model.ops.empty() && model.ops[0].opcode == op::kCpThreadControl &&
        model.ops[0].payload[0] == (adreno_cs::kThreadBr | adreno_cs::kThreadConcurrentBinDisable));
  // The end: CCU resolve clean, then the 11.8 order.
  const uint8_t order[] = {adreno_cs::event::kCcuResolveClean, adreno_cs::event::kCcuCleanColor,      adreno_cs::event::kCcuCleanDepth,
                           adreno_cs::event::kCcuInvalidateColor, adreno_cs::event::kCcuInvalidateDepth, adreno_cs::event::kCacheClean,
                           adreno_cs::event::kCacheInvalidate7};
  std::vector<uint8_t> tail;
  for (const auto& o : model.ops)
    if (o.opcode == op::kCpEventWrite7) tail.push_back(static_cast<uint8_t>(o.payload[0] & 0xff));
  CHECK(tail.size() >= 7);
  if (tail.size() >= 7) for (size_t i = 0; i < 7; ++i) CHECK_EQ(tail[tail.size() - 7 + i], order[i]);
  CHECK(model.ops.back().opcode == op::kCpWaitForIdle);
  // Markers: every bin starts with BIN_RENDER_START | USES_GMEM.
  size_t starts = 0;
  for (const auto& o : model.ops) starts += o.opcode == op::kCpSetMarker && o.payload[0] == (4u | 1u << 4);
  CHECK_EQ(starts, 6);

  // Refusals.
  List<uint32_t> s2(allocator);
  adreno_cs::StreamWriter w2(adreno_cs::Generation::A7xx, s2);
  PassInput bad = p;
  bad.gmem = nullptr;
  CHECK(emit_render_pass(bad, w2) == StateStatus::BadArgument);
  bad = p;
  bad.color[0].load = true;   // load and clear
  CHECK(emit_render_pass(bad, w2) == StateStatus::BadArgument);
  bad = p;
  bad.color[0].address += 32;
  CHECK(emit_render_pass(bad, w2) == StateStatus::BadArgument);
  bad = p;
  bad.width = 200;   // more than the bins cover
  CHECK(emit_render_pass(bad, w2) == StateStatus::BadArgument);
  bad = p;
  GmemLayout odd = g;
  odd.bin_w = 48;
  bad.gmem = &odd;
  CHECK(emit_render_pass(bad, w2) == StateStatus::BadArgument);
  bad = p;
  bad.draw_dwords = 0;
  CHECK(emit_render_pass(bad, w2) == StateStatus::BadArgument);
  bad = p;
  bad.chip = &chip(0x07000200);   // A702: no A7xx CCU placement
  CHECK(emit_render_pass(bad, w2) == StateStatus::Unsupported);
  CHECK_EQ(s2.count(), 0);
  for (int64_t fail = 0; fail < 64; ++fail) {
    FakeA7xxAllocator limited;
    limited.fail_at = fail;
    List<uint32_t> s(limited);
    adreno_cs::StreamWriter lw(adreno_cs::Generation::A7xx, s);
    const StateStatus st = emit_render_pass(p, lw);
    if (st == StateStatus::Ok) break;
    CHECK(st == StateStatus::Writer);
  }
}

gpu::ShaderMetadata compute_metadata() {
  gpu::ShaderMetadata m;
  m.stage = gpu::ShaderBackendStage::Compute;
  m.target[ir3::kTargetInstrlen] = 1;
  m.target[ir3::kTargetFullFootprint] = 2;
  m.target[ir3::kTargetConstlen] = 4;
  return m;
}

void test_dispatch() {
  FakeA7xxAllocator allocator;
  const ir3::ChipInfo chip_isa = isa(kA730);
  const gpu::ShaderMetadata m = compute_metadata();
  DispatchInput in;
  in.isa = &chip_isa;
  in.chip = &chip(kA730);
  in.shader = &m;
  in.code = 0x50000;
  in.local_size[0] = 8;
  in.local_size[1] = 4;
  in.groups[0] = 10;
  in.groups[1] = 2;
  in.groups[2] = 3;
  in.shared_bytes = 32 * 1024;
  in.local_buffer_bytes = 40 * 1024;
  List<uint32_t> stream(allocator);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A7xx, stream);
  CHECK(emit_dispatch(in, w) == StateStatus::Ok);
  FakeA7xxStreamModel model;
  CHECK(run(model, stream));
  CHECK(!model.ops.empty() && model.ops[0].opcode == op::kCpThreadControl && model.ops[0].payload[0] == adreno_cs::kThreadBr);
  CHECK(model.ops.size() > 1 && model.ops[1].opcode == op::kCpSetMarker && model.ops[1].payload[0] == 8);
  CHECK_EQ(model.reg64(kSpCsBase), 0x50000);
  const uint32_t nd0 = model.reg(kSpCsNdrange0);
  CHECK_EQ(kSpCsNdrange0_Kerneldim.take(nd0), 3);
  CHECK_EQ(kSpCsNdrange0_Localsizex.take(nd0), 7);
  CHECK_EQ(kSpCsNdrange0_Localsizey.take(nd0), 3);
  CHECK_EQ(kSpCsNdrange0_Localsizez.take(nd0), 0);
  CHECK_EQ(model.reg(kSpCsNdrange1), 80);
  CHECK_EQ(model.reg(kSpCsNdrange3), 8);
  CHECK_EQ(model.reg(kSpCsNdrange5), 3);
  CHECK_EQ(model.reg(kSpCsNdrange7), nd0 & ~3u);
  CHECK_EQ(model.reg(kSpCsKernelGroupX), 1);
  const size_t exec = model.find_op(op::kCpExecCs);
  CHECK(exec < model.ops.size());
  if (exec < model.ops.size()) CHECK(model.ops[exec].payload == std::vector<uint32_t>({0, 10, 2, 3}));
  CHECK_EQ(kSpCsCntl1_SharedSize.take(model.reg(kSpCsCntl1)) != 0, 1);
  // Indirect.
  in.indirect = 0x600008;
  stream.clear();
  CHECK(emit_dispatch(in, w) == StateStatus::Ok);
  FakeA7xxStreamModel indirect;
  CHECK(run(indirect, stream));
  const size_t ind = indirect.find_op(op::kCpExecCsIndirect);
  CHECK(ind < indirect.ops.size());
  if (ind < indirect.ops.size()) CHECK(indirect.ops[ind].payload == std::vector<uint32_t>({0, 0x600008, 0, nd0 & ~3u}));
  CHECK_EQ(indirect.count_ops(op::kCpExecCs), 0);
  // Limits and refusals.
  in.indirect = 0;
  in.shared_bytes = 32 * 1024 + 1;
  CHECK(emit_dispatch(in, w) == StateStatus::Unsupported);
  in.shared_bytes = 0;
  in.local_buffer_bytes = 40 * 1024 + 1;
  CHECK(emit_dispatch(in, w) == StateStatus::Unsupported);
  in.local_buffer_bytes = 0;
  in.local_size[2] = 64;   // 8 * 4 * 64 > 1024
  CHECK(emit_dispatch(in, w) == StateStatus::BadArgument);
  in.local_size[2] = 1;
  in.code = 0x50040;
  CHECK(emit_dispatch(in, w) == StateStatus::BadArgument);
  in.code = 0x50000;
  in.indirect = 0x600002;
  CHECK(emit_dispatch(in, w) == StateStatus::BadArgument);
  in.indirect = 0;
  gpu::ShaderMetadata vertex = m;
  vertex.stage = gpu::ShaderBackendStage::Vertex;
  in.shader = &vertex;
  CHECK(emit_dispatch(in, w) == StateStatus::BadArgument);
  in.shader = &m;
  in.chip = &chip(0x07000200);   // A702: no A7xx compute limits
  CHECK(emit_dispatch(in, w) == StateStatus::Unsupported);
  in.chip = &chip(kA730);
  // An empty grid: nothing.
  in.groups[1] = 0;
  stream.clear();
  CHECK(emit_dispatch(in, w) == StateStatus::Ok);
  CHECK_EQ(stream.count(), 0);
}

}  // namespace

int main() {
  test_program();
  test_program_refusals();
  test_raster_blend_viewport();
  test_resources_and_draws();
  test_render_pass();
  test_dispatch();
  if (g_failed) {
    printf("AdrenoA7xxStateTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxStateTest: all passed\n");
  return 0;
}
