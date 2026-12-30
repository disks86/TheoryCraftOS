// Host test of the GFX12 graphics device (H7c-3, docs/Hardware/AMD/Navi4x.md 11, Navi1x.md 11.1 to 11.5 as Navi3x.md and Navi4x.md change
// them): the stage encoders (AmdNavi4xGdStages) against metadata made by hand and against GcnIsa's real compiler, and the
// IGraphicsDevice on a fake queue (FakeAmdNavi4xGdQueue.hpp). Every submit's IB is decoded back through a PM4 reader: the register
// state at each draw (the program addresses of the compiled shaders, the stage enable, the subgroup and export registers, the link of
// the pixel inputs, the targets, the viewport floats, the user SGPRs) and the descriptor table and constants the user SGPRs point at
// in the per-submit data; the clear drawn with the device's own shaders; indexed draws; the end-of-pass flush; the refusals of the
// interface's rules, allocation failure at every allocation, a queue whose run fails, and nothing leaked.
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xGdQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTgsiCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xJob.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdStages.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGraphicsDevice.hpp"

using namespace hardware::amd_navi4x;
namespace g = graphics;
namespace pm4 = hardware::amd_core::pm4;
namespace isa = hardware::amd_isa;
namespace gpu = hardware::gpu;
using navi4xtest::FakeGdQueue;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }

constexpr uint8_t kOpNop = 0x10, kOpReleaseMem = 0x49, kOpWaitRegMem = 0x3C, kOpAcquireMem = 0x58;

// ---------------------------------------------------------------- a PM4 reader

struct DecodedDraw {
  std::map<uint32_t, uint32_t> regs;   // byte offset -> value at the draw
  uint8_t opcode = 0;
  std::vector<uint32_t> body;
  uint64_t index_base = 0;
  uint32_t index_buffer_size = 0, instances = 0;
};

struct Decoded {
  bool ok = true;
  std::vector<uint8_t> opcodes;        // every packet but the padding
  std::vector<std::vector<uint32_t>> bodies;
  std::vector<DecodedDraw> draws;
  std::map<uint32_t, uint32_t> regs;
  uint32_t used = 0;                   // words before the padding
};

Decoded decode(const std::vector<uint32_t>& ib) {
  Decoded d;
  uint64_t index_base = 0;
  uint32_t index_size = 0, instances = 0;
  uint32_t i = 0;
  while (i < ib.size()) {
    if (ib[i] == pm4::kPaddingNop) {
      ++i;
      continue;
    }
    d.used = i + 1;
    const pm4::Header h = pm4::decode_header(ib[i]);
    if (h.type != 3) {
      d.ok = false;
      return d;
    }
    const uint32_t body = h.count + 1;
    if (i + 1 + body > ib.size()) {
      d.ok = false;
      return d;
    }
    const std::vector<uint32_t> words(ib.begin() + i + 1, ib.begin() + i + 1 + body);
    d.opcodes.push_back(h.opcode);
    d.bodies.push_back(words);
    bool reg = false;
    for (pm4::RegisterSpace space : {pm4::RegisterSpace::kSh, pm4::RegisterSpace::kContext, pm4::RegisterSpace::kUconfig}) {
      const pm4::RegisterRange r = pm4::register_range(space);
      if (r.opcode != h.opcode) continue;
      reg = true;
      for (uint32_t k = 1; k < body; ++k) d.regs[(r.start + words[0] + k - 1) * 4] = words[k];
    }
    if (h.opcode == gd::kOpSetUconfigRegIndex) d.regs[(pm4::register_range(pm4::RegisterSpace::kUconfig).start + (words[0] & 0xFFFF)) * 4] = words[1];
    if (h.opcode == gd::kOpIndexBase) index_base = words[0] | uint64_t{words[1]} << 32;
    if (h.opcode == gd::kOpIndexBufferSize) index_size = words[0];
    if (h.opcode == gd::kOpNumInstances) instances = words[0];
    if (h.opcode == gd::kOpDrawIndexAuto || h.opcode == gd::kOpDrawIndex2) {
      DecodedDraw draw;
      draw.regs = d.regs;
      draw.opcode = h.opcode;
      draw.body = words;
      draw.index_base = index_base;
      draw.index_buffer_size = index_size;
      draw.instances = instances;
      d.draws.push_back(draw);
    }
    (void)reg;
    i += 1 + body;
  }
  return d;
}

uint32_t at(const std::map<uint32_t, uint32_t>& regs, const gfx::GfxReg& r) {
  auto it = regs.find(r.offset);
  return it == regs.end() ? 0xDEADBEEFu : it->second;
}
uint32_t at_offset(const std::map<uint32_t, uint32_t>& regs, uint32_t offset) {
  auto it = regs.find(offset);
  return it == regs.end() ? 0xDEADBEEFu : it->second;
}
uint64_t pair(const std::map<uint32_t, uint32_t>& regs, const gfx::GfxReg& lo) {
  return at(regs, lo) | uint64_t{at_offset(regs, lo.offset + 4)} << 32;
}

const char* kVertex = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[1]\n  2: END\n";
const char* kVertexTwo = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[3]\nDCL OUT[2], GENERIC[0]\n  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[0]\n  2: MOV OUT[2], IN[0]\n  3: END\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";
const char* kConstFragment = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0..1]\n  0: ADD OUT[0], CONST[0], CONST[1]\n  1: END\n";
const char* kTexFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n  0: TEX OUT[0], IN[0], SAMP[0], 2D\n  1: END\n";
const char* kKillFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: KILL_IF IN[0]\n  1: MOV OUT[0], IN[0]\n  2: END\n";
const char* kGenericThreeFragment = "FRAG\nDCL IN[0], GENERIC[3], PERSPECTIVE\nDCL IN[1], GENERIC[7], CONSTANT\nDCL OUT[0], COLOR\n  0: ADD OUT[0], IN[0], IN[1]\n  1: END\n";

struct Fixture {
  drivertest::DmaArena arena;
  FakeGdQueue queue;
  GdDeviceConfig config;
  AmdNavi4xGraphicsDevice* device = nullptr;
  alignas(AmdNavi4xGraphicsDevice) unsigned char storage[sizeof(AmdNavi4xGraphicsDevice)];
  explicit Fixture(uint32_t ses = 4) {
    config.shader_engines = ses;
    config.rb_mask = 0xFFFF;
    device = new (storage) AmdNavi4xGraphicsDevice(arena, queue, config);
  }
  ~Fixture() { device->~AmdNavi4xGraphicsDevice(); }
};

g::IShaderModule* shader(g::IGraphicsDevice& d, g::ShaderStage stage, const char* text) {
  g::ShaderModuleDesc desc;
  desc.stage = stage;
  desc.tgsi = text;
  return d.create_shader_module(desc);
}

g::GraphicsPipelineDesc two_attributes(const g::IShaderModule* vs, const g::IShaderModule* ps) {
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = ps;
  p.vertex_stride = 32;
  p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  p.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
  p.attribute_count = 2;
  p.varying_count = 1;
  p.cull_mode = g::CullMode::None;
  return p;
}

// ---------------------------------------------------------------- the stage encoders

gpu::ShaderMetadata vertex_meta() {
  gpu::ShaderMetadata m;
  m.stage = gpu::ShaderBackendStage::Vertex;
  m.code_bytes = 256;
  m.target[isa::kTargetAbi] = isa::kAbiTgsiNgg;
  m.target[isa::kTargetWaveSize] = 32;
  m.target[isa::kTargetVgprs] = 12;
  m.target[isa::kTargetSgprs] = 20;
  m.target[isa::kTargetUserSgprs] = 8;
  m.target[isa::kTargetParamExports] = 3;
  m.target[isa::kTargetFlags] = isa::kTargetFlagGsAllocReq;
  m.target[isa::kTargetVgprCompCnt] = 1;
  m.output_count = 3;
  m.outputs[0] = gpu::ShaderLink{gcn::TgsiSemantic::Position, 0, false, gpu::ShaderLink::kNoLocation};
  m.outputs[1] = gpu::ShaderLink{gcn::TgsiSemantic::Generic, 4, false, 2};
  m.outputs[2] = gpu::ShaderLink{gcn::TgsiSemantic::Generic, 1, false, 0};
  return m;
}

gpu::ShaderMetadata pixel_meta() {
  gpu::ShaderMetadata m;
  m.stage = gpu::ShaderBackendStage::Fragment;
  m.code_bytes = 128;
  m.target[isa::kTargetAbi] = isa::kAbiTgsiNgg;
  m.target[isa::kTargetWaveSize] = 32;
  m.target[isa::kTargetVgprs] = 8;
  m.target[isa::kTargetSgprs] = 10;
  m.target[isa::kTargetUserSgprs] = 4;
  m.target[isa::kTargetPsInputEna] = isa::tgsi_abi::kPsInputPerspCenter;
  m.target[isa::kTargetPsInputs] = 3;
  m.target[isa::kTargetColorFormat] = gfx::enums::kSpiShaderExFormat_SpiShaderFp16Abgr;
  m.input_count = 3;
  m.inputs[0] = gpu::ShaderLink{gcn::TgsiSemantic::Generic, 1, false, 0};
  m.inputs[1] = gpu::ShaderLink{gcn::TgsiSemantic::Generic, 4, true, 1};
  m.inputs[2] = gpu::ShaderLink{gcn::TgsiSemantic::Generic, 9, false, 2};   // the vertex shader writes no GENERIC[9]
  return m;
}

isa::IsaTarget gfx12() {
  const Optional<isa::IsaTarget> t = isa::target_for_gc_ip(12, 0, 1);
  return t ? *t : isa::IsaTarget{};
}

void test_stage_encoders() {
  drivertest::DmaArena arena;
  const isa::IsaTarget t = gfx12();
  CHECK(t.level == isa::GfxLevel::Gfx12);
  constexpr uint64_t kCode = FakeGdQueue::kWindow + 0x12300;   // 256-byte aligned

  {
    gd::RegList r(arena);
    CHECK(gd::vertex_stage_registers(t, kCode, vertex_meta(), 0xFFFF, r) == gd::StageStatus::kOk);
    std::map<uint32_t, uint32_t> regs;
    for (const gd::RegWrite& w : r.writes()) regs[w.offset] = w.value;
    CHECK(at(regs, gfx::kSpiShaderPgmLoEs) == static_cast<uint32_t>(kCode >> 8));
    CHECK(at(regs, gfx::kVgtShaderStagesEn) == (1u << 22));   // GS_W32_EN alone: NGG GS stage, no PRIMGEN_PASSTHRU_NO_MSG
    CHECK(gfx::kSpiShaderPgmRsrc2Gs_UserSgpr.take(at(regs, gfx::kSpiShaderPgmRsrc2Gs)) == 8);
    CHECK(gfx::kSpiShaderPgmRsrc2Gs_EsVgprCompCnt.take(at(regs, gfx::kSpiShaderPgmRsrc2Gs)) == 1);
    CHECK(gfx::kSpiShaderPgmRsrc2Gs_LdsSize.take(at(regs, gfx::kSpiShaderPgmRsrc2Gs)) == 0);
    CHECK(at(regs, gfx::kGeCntl) == (256u | 256u << 9 | 256u << 21 | 1u << 31));
    CHECK(at(regs, gfx::kGeMaxOutputPerSubgroup) == 256);
    CHECK(at(regs, gfx::kGeNggSubgrpCntl) == 1);
    CHECK(at(regs, gfx::kVgtGsInstanceCnt) == (1u << 2));
    CHECK(at(regs, gfx::kVgtGsMaxVertOut) == 0);
    CHECK(at(regs, gfx::kSpiShaderIdxFormat) == 1 && at(regs, gfx::kSpiShaderPosFormat) == 4);
    CHECK(at(regs, gfx::kPaClVsOutCntl) == 0 && at(regs, gfx::kVgtPrimitiveidEn) == 0);
    CHECK(at(regs, gfx::kPaClNggCntl) == (30u << 2));
  }
  // Refusals: another ABI, no GS_ALLOC_REQ, wave64, a pixel program, a misaligned address, too many parameters.
  {
    gd::RegList r(arena);
    gpu::ShaderMetadata m = vertex_meta();
    m.target[isa::kTargetAbi] = isa::kAbiRdna3Ngg;
    CHECK(gd::vertex_stage_registers(t, kCode, m, 0xFFFF, r) == gd::StageStatus::kWrongAbi);
    m = vertex_meta();
    m.target[isa::kTargetFlags] = 0;
    CHECK(gd::vertex_stage_registers(t, kCode, m, 0xFFFF, r) == gd::StageStatus::kWrongAbi);
    m = vertex_meta();
    m.target[isa::kTargetWaveSize] = 64;
    CHECK(gd::vertex_stage_registers(t, kCode, m, 0xFFFF, r) == gd::StageStatus::kWrongAbi);
    CHECK(gd::vertex_stage_registers(t, kCode, pixel_meta(), 0xFFFF, r) == gd::StageStatus::kWrongStage);
    CHECK(gd::vertex_stage_registers(t, kCode + 4, vertex_meta(), 0xFFFF, r) == gd::StageStatus::kProgram);
    m = vertex_meta();
    m.target[isa::kTargetParamExports] = 33;
    CHECK(gd::vertex_stage_registers(t, kCode, m, 0xFFFF, r) == gd::StageStatus::kTooMany);
    m = vertex_meta();
    m.target[isa::kTargetVgprs] = 100000;   // more VGPRs than a wave32 program has
    CHECK(gd::vertex_stage_registers(t, kCode, m, 0xFFFF, r) == gd::StageStatus::kProgram);
  }
  {
    gd::RegList r(arena);
    CHECK(gd::pixel_stage_registers(t, kCode, pixel_meta(), 0xFFFF, r) == gd::StageStatus::kOk);
    std::map<uint32_t, uint32_t> regs;
    for (const gd::RegWrite& w : r.writes()) regs[w.offset] = w.value;
    CHECK(at(regs, gfx::kSpiShaderPgmLoPs) == static_cast<uint32_t>(kCode >> 8));
    CHECK(at(regs, gfx::kSpiPsInputEna) == 2 && at(regs, gfx::kSpiPsInputAddr) == 2);
    CHECK(at(regs, gfx::kSpiPsInControl) == (1u << 15));
    CHECK(at(regs, gfx::kSpiBarycCntl) == (1u << 24));
    CHECK(at(regs, gfx::kSpiShaderColFormat) == 4 && at(regs, gfx::kCbShaderMask) == 0xF && at(regs, gfx::kSpiShaderZFormat) == 0);
    CHECK(at(regs, gfx::kDbShaderControl) == (1u << 4));   // early Z then late Z
    gpu::ShaderMetadata m = pixel_meta();
    m.target[isa::kTargetFlags] = isa::kTargetFlagKills | isa::kTargetFlagWritesDepth;
    m.target[isa::kTargetZFormat] = gfx::enums::kSpiShaderExFormat_SpiShader32R;
    gd::RegList k(arena);
    CHECK(gd::pixel_stage_registers(t, kCode, m, 0xFFFF, k) == gd::StageStatus::kOk);
    CHECK(k.find(gfx::kDbShaderControl) && *k.find(gfx::kDbShaderControl) == (1u | 1u << 6));   // late Z, Z export, kill
    CHECK(k.find(gfx::kSpiShaderZFormat) && *k.find(gfx::kSpiShaderZFormat) == 1);
    m = pixel_meta();
    m.target[isa::kTargetColorFormat] = 4 | 4 << 4;   // a second target
    CHECK(gd::pixel_stage_registers(t, kCode, m, 0xFFFF, k) == gd::StageStatus::kFormat);
    m = pixel_meta();
    m.target[isa::kTargetColorFormat] = gfx::enums::kSpiShaderExFormat_SpiShader32Abgr;
    CHECK(gd::pixel_stage_registers(t, kCode, m, 0xFFFF, k) == gd::StageStatus::kFormat);
    m = pixel_meta();
    m.target[isa::kTargetFlags] = isa::kTargetFlagWritesDepth;   // depth without its format
    CHECK(gd::pixel_stage_registers(t, kCode, m, 0xFFFF, k) == gd::StageStatus::kFormat);
    m = pixel_meta();
    m.target[isa::kTargetPsInputEna] = 1u << 8;   // no barycentric enabled
    CHECK(gd::pixel_stage_registers(t, kCode, m, 0xFFFF, k) == gd::StageStatus::kWrongAbi);
    m = pixel_meta();
    m.target[isa::kTargetUserSgprs] = 8;
    CHECK(gd::pixel_stage_registers(t, kCode, m, 0xFFFF, k) == gd::StageStatus::kWrongAbi);
  }
  {
    gd::RegList r(arena);
    CHECK(gd::link_registers(vertex_meta(), pixel_meta(), r) == gd::StageStatus::kOk);
    std::map<uint32_t, uint32_t> regs;
    for (const gd::RegWrite& w : r.writes()) regs[w.offset] = w.value;
    CHECK(at(regs, gfx::kSpiShaderGsOutConfigPs) == (2u | 3u << 11));   // VS_EXPORT_COUNT 3 - 1, NUM_INTERP 3
    CHECK(at(regs, gfx::kSpiPsInputCntl0) == 0);                        // GENERIC[1] is parameter 0
    CHECK(at_offset(regs, gfx::kSpiPsInputCntl0.offset + 4) == (2u | 1u << 10));   // GENERIC[4]: parameter 2, flat
    CHECK(at_offset(regs, gfx::kSpiPsInputCntl0.offset + 8) == 0x20);   // GENERIC[9]: DEFAULT_VAL (0, 0, 0, 0)
    CHECK(at_offset(regs, gfx::kSpiPsInputCntl0.offset + 12) == 0xDEADBEEFu);
    gpu::ShaderMetadata none = vertex_meta();
    none.target[isa::kTargetParamExports] = 0;
    none.output_count = 1;
    gpu::ShaderMetadata ps = pixel_meta();
    ps.target[isa::kTargetPsInputs] = 0;
    ps.input_count = 0;
    gd::RegList z(arena);
    CHECK(gd::link_registers(none, ps, z) == gd::StageStatus::kOk);
    CHECK(z.find(gfx::kSpiShaderGsOutConfigPs) && *z.find(gfx::kSpiShaderGsOutConfigPs) == (1u << 10));   // NO_PC_EXPORT
    ps = pixel_meta();
    ps.inputs[2].location = 5;   // beyond NUM_INTERP
    CHECK(gd::link_registers(vertex_meta(), ps, z) == gd::StageStatus::kTooMany);
    gpu::ShaderMetadata vs = vertex_meta();
    vs.outputs[1].location = 7;   // beyond the parameter count
    CHECK(gd::link_registers(vs, pixel_meta(), z) == gd::StageStatus::kTooMany);
  }
  {
    // Viewport floats worked out by hand: x 10, y 20, 100 x 50, depth 0.25 .. 0.75.
    const gd::ViewportBits v{fbits(10), fbits(20), fbits(100), fbits(50), fbits(0.25f), fbits(0.75f)};
    const Optional<gd::ViewportWords> w = gd::viewport_words(v);
    CHECK(w && w->vport[0] == fbits(50) && w->vport[1] == fbits(60) && w->vport[2] == fbits(25) && w->vport[3] == fbits(45));
    CHECK(w && w->vport[4] == fbits(0.5f) && w->vport[5] == fbits(0.25f) && w->zmin == fbits(0.25f) && w->zmax == fbits(0.75f));
    // Reversed depth: the clamps still go low to high; a fraction of a pixel rounds as single precision does.
    const gd::ViewportBits r{fbits(0.5f), fbits(-3), fbits(33.3f), fbits(-64), fbits(1), fbits(0)};
    const Optional<gd::ViewportWords> rw = gd::viewport_words(r);
    CHECK(rw && rw->vport[0] == fbits(33.3f * 0.5f) && rw->vport[1] == fbits(0.5f + 33.3f * 0.5f) && rw->vport[2] == fbits(-32) &&
          rw->vport[3] == fbits(-35) && rw->vport[4] == fbits(-1.0f) && rw->vport[5] == fbits(1.0f) && rw->zmin == 0 && rw->zmax == fbits(1));
    gd::ViewportBits bad = v;
    bad.width = 0x7FC00000u;   // NaN
    CHECK(!gd::viewport_words(bad));
    bad = v;
    bad.x = fbits(40000);
    CHECK(!gd::viewport_words(bad));
    bad = v;
    bad.max_depth = fbits(1.5f);
    CHECK(!gd::viewport_words(bad));
    bad = v;
    bad.min_depth = fbits(-0.0f);   // -0 is inside 0..1
    CHECK(gd::viewport_words(bad));
    gd::RegList list(arena);
    CHECK(gd::viewport_float_registers(v, gd::Rect{0, 0, 64, 64}, list));
    std::map<uint32_t, uint32_t> regs;
    for (const gd::RegWrite& x : list.writes()) regs[x.offset] = x.value;
    CHECK(at(regs, gfx::kPaClVportXscale) == fbits(50) && at(regs, gfx::kPaScVportZmin0) == fbits(0.25f) && at(regs, gfx::kPaScVportZmax0) == fbits(0.75f));
    CHECK(at(regs, gfx::kPaScVportScissor0Tl) == 0);
    CHECK(!gd::viewport_float_registers(v, gd::Rect{0, 0, 0, 64}, list));
  }
  {
    gd::RegList r(arena);
    gd::point_line_registers(r);
    CHECK(r.find(gfx::kPaSuPointSize) && *r.find(gfx::kPaSuPointSize) == (8u | 8u << 16));
    CHECK(r.find(gfx::kPaSuLineCntl) && *r.find(gfx::kPaSuLineCntl) == 8);
    CHECK(r.find(gfx::kPaScLineCntl) && *r.find(gfx::kPaScLineCntl) == (1u << 12));
  }
  {
    // A failing allocator: the list reports it.
    drivertest::DmaArena failing;
    gd::RegList r(failing);
    failing.fail_after(0);
    CHECK(gd::vertex_stage_registers(t, kCode, vertex_meta(), 0xFFFF, r) == gd::StageStatus::kNoMemory);
    failing.clear_failures();
  }
}

// ---------------------------------------------------------------- the device

void test_initialise() {
  {
    Fixture f;
    CHECK(f.device->initialize() == GdDeviceStatus::kOk);
    CHECK(f.device->usable());
    CHECK(f.device->initialize() == GdDeviceStatus::kOk);   // (once)
    const g::DeviceInfo info = f.device->info();
    CHECK(info.kind == g::DeviceKind::Gpu && info.accelerated && info.features == g::kFeatureLines && info.max_push_constant_bytes == 4096);
    CHECK(info.limits.vertex_attributes == 16 && info.limits.texture_units == 16 && info.limits.vertex_buffers == 8 && info.limits.color_targets == 1);
    CHECK(!info.limits.stencil && !info.limits.sampled_depth);
    CHECK(f.device->max_image_dimension() == 16384);
    CHECK(f.queue.live_device_blocks() == 1);   // the geometry rings
    const gd::GeometryRingLayout layout = *gd::geometry_ring_layout(4);
    bool rings = false;
    for (uint64_t a = FakeGdQueue::kWindow; a < FakeGdQueue::kWindow + (64ull << 20); a += 0x10000) {
      const FakeGdQueue::Block* b = f.queue.block_at(a);
      if (b && b->device) rings = b->bytes == layout.total_bytes && b->alignment == 0x10000;
    }
    CHECK(rings);
    CHECK(f.device->live_objects() == 0);
    CHECK(!f.device->present(nullptr));
  }
  {
    // GC 11 is not this device's.
    Fixture f;
    f.config.gc_major = 11;
    AmdNavi4xGraphicsDevice d(f.arena, f.queue, f.config);
    CHECK(d.initialize() == GdDeviceStatus::kNoTarget);
    CHECK(!d.usable() && d.create_buffer(64, g::kBufferVertex) == nullptr);
  }
  {
    // A bad shader engine count.
    Fixture f(0);
    CHECK(f.device->initialize() == GdDeviceStatus::kState);
  }
  // Every allocation of the queue failing once, then every allocator allocation: refused, nothing leaked, and it works afterwards.
  for (int64_t n = 0; n < 8; ++n) {
    Fixture f;
    f.queue.fail_allocation_after(n);
    const GdDeviceStatus s = f.device->initialize();
    CHECK(s == GdDeviceStatus::kOk || s == GdDeviceStatus::kNoMemory || s == GdDeviceStatus::kShaders);
    if (s != GdDeviceStatus::kOk) CHECK(f.device->initialize() == GdDeviceStatus::kOk);
  }
  for (uint32_t n = 0; n < 400; n += 7) {
    drivertest::DmaArena arena;
    FakeGdQueue queue;
    GdDeviceConfig config;
    {
      AmdNavi4xGraphicsDevice d(arena, queue, config);
      arena.fail_after(n);
      (void)d.initialize();
      arena.clear_failures();
    }
    CHECK(queue.live_blocks() == 0 && queue.bad_releases == 0);
    CHECK(arena.live_heap_allocations() == 0);
  }
}

void test_resources() {
  Fixture f;
  CHECK(f.device->initialize() == GdDeviceStatus::kOk);
  const uint32_t baseline = f.queue.live_blocks();
  g::IBuffer* b = f.device->create_buffer(100, g::kBufferVertex | g::kBufferIndex);
  CHECK(b != nullptr && b->size() == 100 && b->map().size() == 100);
  if (b) {
    CHECK(b->map()[0] == 0 && b->map()[99] == 0);   // cleared
    const uint8_t bytes[4] = {1, 2, 3, 4};
    CHECK(b->write(96, ConstByteView(bytes, 4), false));
    CHECK(!b->write(98, ConstByteView(bytes, 4), false));
    CHECK(b->map()[97] == 2);
  }
  CHECK(f.device->create_buffer(0, g::kBufferVertex) == nullptr);
  CHECK(f.device->create_buffer(64, g::kBufferStorage) == nullptr);
  CHECK(f.device->create_buffer(64, g::kBufferConstant) == nullptr);
  CHECK(f.device->create_buffer(kGdMaxCpuBlock + 1, g::kBufferVertex) == nullptr);

  g::ImageDesc desc;
  desc.extent = {33, 3};
  desc.format = g::Format::R8G8B8A8Unorm;
  desc.usage = g::kImageColorAttachment | g::kImageSampled;
  g::IImage* image = f.device->create_image(desc);
  CHECK(image != nullptr);
  if (image) {
    AmdNavi4xGraphicsDevice::Image* own = static_cast<AmdNavi4xGraphicsDevice::Image*>(image);
    CHECK(own->pitch_texels() == 64 && (own->gpu() & 0xFF) == 0);
    std::vector<uint32_t> pixels(33 * 3);
    for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0x80000000u | i * 0x010203u;
    CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
    // In memory R, G, B, A: the word of 0xAARRGGBB has red and blue exchanged.
    const uint32_t p = pixels[34];
    CHECK(f.queue.read32(own->gpu() + (64 + 1) * 4) == ((p & 0xFF00FF00u) | (p & 0xFF) << 16 | (p >> 16 & 0xFF)));
    std::vector<uint32_t> back(33 * 3);
    CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == pixels);
    CHECK(!image->read_pixels(ArrayView<uint32_t>(back.data(), 10)));
    const uint32_t patch[4] = {1, 2, 3, 4};
    CHECK(image->write_rect(g::Rect2D{31, 1, 2, 2}, ArrayView<const uint32_t>(patch, 4), 2));
    CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back[33 + 31] == 1 && back[33 + 32] == 2 && back[66 + 31] == 3);
    CHECK(!image->write_rect(g::Rect2D{32, 1, 2, 2}, ArrayView<const uint32_t>(patch, 4), 2));   // outside
    CHECK(!image->write_rect(g::Rect2D{0, 0, 2, 2}, ArrayView<const uint32_t>(patch, 3), 2));    // short
    CHECK(!image->write_rect(g::Rect2D{0, 0, 2, 2}, ArrayView<const uint32_t>(patch, 4), 1));    // pitch below width
  }
  desc.format = g::Format::B8G8R8A8Unorm;
  desc.extent = {16, 16};
  g::IImage* bgra = f.device->create_image(desc);
  CHECK(bgra != nullptr);
  if (bgra) {
    const std::vector<uint32_t> px(256, 0x11223344u);
    CHECK(bgra->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
    CHECK(f.queue.read32(static_cast<AmdNavi4xGraphicsDevice::Image*>(bgra)->gpu()) == 0x11223344u);
  }
  g::ImageDesc depth;
  depth.extent = {300, 200};
  depth.format = g::Format::D32Float;
  depth.usage = g::kImageDepthAttachment;
  g::IImage* z = f.device->create_image(depth);
  CHECK(z != nullptr);
  if (z) {
    const uint64_t gpu = static_cast<AmdNavi4xGraphicsDevice::Image*>(z)->gpu();
    CHECK((gpu & 0xFFFF) == 0 && f.queue.block_at(gpu) && f.queue.block_at(gpu)->device && f.queue.block_at(gpu)->bytes == 3u * 2 * 65536);
    std::vector<uint32_t> out(300 * 200);
    CHECK(!z->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
  }
  // Refused: sampled or presented depth, stencil, mip levels, kinds, samples, other formats, storage, sizes.
  depth.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(f.device->create_image(depth) == nullptr);
  depth.usage = g::kImageDepthAttachment;
  depth.stencil = true;
  CHECK(f.device->create_image(depth) == nullptr);
  g::ImageDesc bad = desc;
  bad.mip_levels = 2;
  CHECK(f.device->create_image(bad) == nullptr);
  bad = desc;
  bad.kind = g::TextureKind::TextureCube;
  CHECK(f.device->create_image(bad) == nullptr);
  bad = desc;
  bad.samples = 4;
  CHECK(f.device->create_image(bad) == nullptr);
  bad = desc;
  bad.format = g::Format::R16G16B16A16Float;
  CHECK(f.device->create_image(bad) == nullptr);
  bad = desc;
  bad.usage |= g::kImageStorage;
  CHECK(f.device->create_image(bad) == nullptr);
  bad = desc;
  bad.extent = {16385, 1};
  CHECK(f.device->create_image(bad) == nullptr);
  bad.extent = {0, 1};
  CHECK(f.device->create_image(bad) == nullptr);
  CHECK(f.device->live_objects() == 4);
  f.device->destroy_buffer(b);
  f.device->destroy_image(image);
  f.device->destroy_image(bgra);
  f.device->destroy_image(z);
  f.device->destroy_buffer(nullptr);
  CHECK(f.device->live_objects() == 0 && f.queue.live_blocks() == baseline && f.queue.bad_releases == 0);
  // The queue's memory running out.
  f.queue.fail_allocation_after(0);
  CHECK(f.device->create_buffer(64, g::kBufferVertex) == nullptr && *f.device->last_error() != 0);
  f.queue.fail_allocation_after(0);
  CHECK(f.device->create_image(desc) == nullptr);
  f.queue.fail_allocation_after(0);
  CHECK(f.device->create_image(depth) == nullptr);
  // The allocator running out for the object itself: the memory goes back.
  f.arena.fail_after(0);
  CHECK(f.device->create_buffer(64, g::kBufferVertex) == nullptr);
  f.arena.clear_failures();
  CHECK(f.queue.live_blocks() == baseline);
}

void test_shaders_and_pipelines() {
  Fixture f;
  CHECK(f.device->initialize() == GdDeviceStatus::kOk);
  const uint32_t baseline = f.queue.live_blocks();
  g::IShaderModule* vs = shader(*f.device, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* ps = shader(*f.device, g::ShaderStage::Fragment, kFragment);
  CHECK(vs != nullptr && ps != nullptr);
  if (!vs || !ps) return;
  const auto* vm = static_cast<const AmdNavi4xGraphicsDevice::ShaderModule*>(vs);
  CHECK((vm->code_address() & 0xFF) == 0 && vm->metadata().target[isa::kTargetAbi] == isa::kAbiTgsiNgg);
  CHECK(vm->metadata().attributes_used == 3 && vm->metadata().target[isa::kTargetParamExports] == 1);
  // The code is in the queue's memory as the compiler made it (the first word is not the fill pattern).
  CHECK(f.queue.read32(vm->code_address()) != 0xA5A5A5A5u && f.queue.read32(vm->code_address()) != 0xDEADBEEFu);

  CHECK(shader(*f.device, g::ShaderStage::Vertex, "VERT\nDCL IN[0]\n  0: FROB OUT[0]\n") == nullptr && *f.device->last_error() != 0);
  CHECK(shader(*f.device, g::ShaderStage::Geometry, kVertex) == nullptr);
  CHECK(shader(*f.device, g::ShaderStage::Vertex, kFragment) == nullptr);   // a fragment program as a vertex shader
  CHECK(shader(*f.device, g::ShaderStage::Vertex, nullptr) == nullptr);
  g::ShaderModuleDesc feature;
  feature.stage = g::ShaderStage::Fragment;
  feature.tgsi = kFragment;
  feature.sample_shading = true;
  CHECK(f.device->create_shader_module(feature) == nullptr);

  g::GraphicsPipelineDesc p = two_attributes(vs, ps);
  g::IPipeline* pipe = f.device->create_graphics_pipeline(p);
  CHECK(pipe != nullptr);
  if (pipe) {
    const auto* own = static_cast<const AmdNavi4xGraphicsDevice::Pipeline*>(pipe);
    CHECK(own->attribute_count == 2 && own->strides[0] == 32 && own->parameters == 1 && own->color_format == 4);
    CHECK(own->registers.find(gfx::kVgtShaderStagesEn) && *own->registers.find(gfx::kVgtShaderStagesEn) == (1u << 22));
    CHECK(own->registers.find(gfx::kSpiShaderGsOutConfigPs) && *own->registers.find(gfx::kSpiShaderGsOutConfigPs) == (1u << 11));
    CHECK(own->registers.find(gfx::kSpiPsInputCntl0) && *own->registers.find(gfx::kSpiPsInputCntl0) == 0);
    CHECK(pipe->constant_bytes() == kGdPushConstantBytes);
  }
  // Refusals: a missing attribute for a used input, formats, slots, offsets, strides, duplicate locations, features, foreign shaders.
  g::GraphicsPipelineDesc q = p;
  q.attribute_count = 1;
  CHECK(f.device->create_graphics_pipeline(q) == nullptr);
  q = p;
  q.attributes[1].format = g::VertexFormat::Unorm8x4;
  CHECK(f.device->create_graphics_pipeline(q) == nullptr);
  q = p;
  q.attributes[1].slot = 8;
  CHECK(f.device->create_graphics_pipeline(q) == nullptr);
  q = p;
  q.attributes[1].offset = 6;
  CHECK(f.device->create_graphics_pipeline(q) == nullptr);
  q = p;
  q.vertex_stride = 30;
  CHECK(f.device->create_graphics_pipeline(q) == nullptr);
  q = p;
  q.attributes[1].location = 0;
  CHECK(f.device->create_graphics_pipeline(q) == nullptr);
  q = p;
  q.geometry_shader = vs;
  CHECK(f.device->create_graphics_pipeline(q) == nullptr);
  q = p;
  q.fragment_shader = vs;
  CHECK(f.device->create_graphics_pipeline(q) == nullptr);
  q = p;
  q.texture_count = 17;
  CHECK(f.device->create_graphics_pipeline(q) == nullptr);
  // A textured shader needs its units in texture_count.
  g::IShaderModule* tex = shader(*f.device, g::ShaderStage::Fragment, kTexFragment);
  CHECK(tex != nullptr);
  q = p;
  q.fragment_shader = tex;
  CHECK(f.device->create_graphics_pipeline(q) == nullptr);
  q.texture_count = 1;
  g::IPipeline* textured = f.device->create_graphics_pipeline(q);
  CHECK(textured != nullptr);
  // A shader that kills: late Z in the pipeline.
  g::IShaderModule* kill = shader(*f.device, g::ShaderStage::Fragment, kKillFragment);
  q = p;
  q.fragment_shader = kill;
  g::IPipeline* killing = f.device->create_graphics_pipeline(q);
  CHECK(killing != nullptr);
  if (killing) {
    const auto* own = static_cast<const AmdNavi4xGraphicsDevice::Pipeline*>(killing);
    const Optional<uint32_t> db = own->registers.find(gfx::kDbShaderControl);
    CHECK(db && gfx::kDbShaderControl_ZOrder.take(*db) == 0 && gfx::kDbShaderControl_KillEnable.take(*db) == 1);
  }
  // Allocation failure while the pipeline's registers are built.
  for (uint32_t n = 0; n < 6; ++n) {
    f.arena.fail_after(n);
    g::IPipeline* x = f.device->create_graphics_pipeline(p);
    f.arena.clear_failures();
    if (x) f.device->destroy_pipeline(x);
  }
  f.device->destroy_pipeline(pipe);
  f.device->destroy_pipeline(textured);
  f.device->destroy_pipeline(killing);
  f.device->destroy_shader_module(vs);
  f.device->destroy_shader_module(ps);
  f.device->destroy_shader_module(tex);
  f.device->destroy_shader_module(kill);
  CHECK(f.device->live_objects() == 0 && f.queue.live_blocks() == baseline);
}

struct Scene {
  Fixture f;
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* ps = nullptr;
  g::IPipeline* pipe = nullptr;
  g::IBuffer* vertices = nullptr;
  g::IImage* target = nullptr;
  g::ICommandBuffer* cb = nullptr;
  bool ok = false;
  Scene() {
    if (f.device->initialize() != GdDeviceStatus::kOk) return;
    vs = shader(*f.device, g::ShaderStage::Vertex, kVertex);
    ps = shader(*f.device, g::ShaderStage::Fragment, kFragment);
    if (!vs || !ps) return;
    pipe = f.device->create_graphics_pipeline(two_attributes(vs, ps));
    vertices = f.device->create_buffer(32 * 8, g::kBufferVertex);
    g::ImageDesc desc;
    desc.extent = {64, 48};
    desc.usage = g::kImageColorAttachment | g::kImageSampled;
    target = f.device->create_image(desc);
    cb = f.device->create_command_buffer();
    ok = pipe && vertices && target && cb;
  }
  uint64_t target_gpu() const { return static_cast<AmdNavi4xGraphicsDevice::Image*>(target)->gpu(); }
  uint64_t vertices_gpu() const { return static_cast<AmdNavi4xGraphicsDevice::Buffer*>(vertices)->gpu(); }
  const AmdNavi4xGraphicsDevice::ShaderModule& module(g::IShaderModule* m) const { return *static_cast<AmdNavi4xGraphicsDevice::ShaderModule*>(m); }
};

void test_submit_clear_and_draw() {
  Scene s;
  CHECK(s.ok);
  if (!s.ok) return;
  const uint32_t baseline = s.f.queue.live_blocks();
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.clear_color_value = g::Vec4{0.25f, 0.5f, 0.75f, 1.0f};
  s.cb->begin();
  s.cb->begin_render_pass(pass);
  s.cb->bind_pipeline(s.pipe);
  s.cb->bind_vertex_buffer(s.vertices, 64);
  s.cb->set_viewport(g::Viewport{10, 20, 40, 20, 0.0f, 1.0f});
  s.cb->set_scissor(g::Rect2D{-5, 4, 30, 100});
  s.cb->draw(3, 2);
  s.cb->end_render_pass();
  CHECK(s.cb->end());
  CHECK(s.f.device->submit(s.cb));
  CHECK(*s.f.device->last_error() == 0 && s.f.device->last_submit_failure() == 0);
  CHECK(s.f.queue.runs == 1 && s.f.queue.bad_runs == 0 && s.f.device->submits() == 1 && s.f.device->draws() == 2);
  CHECK(s.f.queue.last_ib.size() % 256 == 0);
  CHECK(s.f.queue.live_blocks() == baseline && s.f.queue.bad_releases == 0);   // the data and the IB went back

  const Decoded d = decode(s.f.queue.last_ib);
  CHECK(d.ok && d.draws.size() == 2);
  if (!d.ok || d.draws.size() != 2) return;
  // The preamble and the rings come first: the shader window's high bits in PGM_HI_ES, and the rings.
  CHECK(at(d.draws[0].regs, gfx::kSpiShaderPgmHiEs) == static_cast<uint32_t>(FakeGdQueue::kWindow >> 40));
  CHECK(d.draws[0].instances == 1);

  // The clear: the device's own shaders, the target, the colour in the constants, six vertices covering the pass.
  const DecodedDraw& clear = d.draws[0];
  CHECK(clear.opcode == gd::kOpDrawIndexAuto && clear.body[0] == 6);
  CHECK(at(clear.regs, gfx::kCbColor0Base) == static_cast<uint32_t>(s.target_gpu() >> 8));
  CHECK(at(clear.regs, gfx::kCbTargetMask) == 0xF && at(clear.regs, gfx::kDbDepthControl) == 0);
  CHECK(at(clear.regs, gfx::kVgtShaderStagesEn) == (1u << 22));
  CHECK(at(clear.regs, gfx::kVgtPrimitiveType) == 4);   // DI_PT_TRILIST
  const uint64_t clear_consts = pair(clear.regs, gfx::kSpiShaderUserDataGs0);
  const uint64_t clear_table = at_offset(clear.regs, gfx::kSpiShaderUserDataGs0.offset + 8) | uint64_t{at_offset(clear.regs, gfx::kSpiShaderUserDataGs0.offset + 12)} << 32;
  CHECK(pair(clear.regs, gfx::kSpiShaderUserDataPs0) == clear_consts && clear_table + kGdTableBytes == clear_consts);
  CHECK(s.f.queue.read32(clear_consts) == fbits(0.25f) && s.f.queue.read32(clear_consts + 4) == fbits(0.5f) &&
        s.f.queue.read32(clear_consts + 8) == fbits(0.75f) && s.f.queue.read32(clear_consts + 12) == fbits(1.0f));
  const uint64_t clear_vb = s.f.queue.read32(clear_table) | uint64_t{s.f.queue.read32(clear_table + 4) & 0xFFFF} << 32;
  CHECK(gfx::desc::kSqBufRsrcWord1_Stride.take(s.f.queue.read32(clear_table + 4)) == 16 && s.f.queue.read32(clear_table + 8) == 6);
  CHECK(s.f.queue.read32(clear_vb) == fbits(-1) && s.f.queue.read32(clear_vb + 4) == fbits(-1) && s.f.queue.read32(clear_vb + 80) == fbits(1) &&
        s.f.queue.read32(clear_vb + 84) == fbits(1) && s.f.queue.read32(clear_vb + 92) == fbits(1));
  CHECK(at(clear.regs, gfx::kSpiShaderPgmLoEs) != at(d.draws[1].regs, gfx::kSpiShaderPgmLoEs));
  CHECK(at(clear.regs, gfx::kPaClVportXscale) == fbits(32) && at_offset(clear.regs, gfx::kPaClVportXscale.offset + 8) == fbits(24));

  // The draw: the pipeline's shaders and link, the viewport and the clipped scissor, the table and the attribute ring.
  const DecodedDraw& draw = d.draws[1];
  CHECK(draw.opcode == gd::kOpDrawIndexAuto && draw.body[0] == 3);
  CHECK(at(draw.regs, gfx::kSpiShaderPgmLoEs) == static_cast<uint32_t>(s.module(s.vs).code_address() >> 8));
  CHECK(at(draw.regs, gfx::kSpiShaderPgmLoPs) == static_cast<uint32_t>(s.module(s.ps).code_address() >> 8));
  CHECK(at(draw.regs, gfx::kSpiShaderGsOutConfigPs) == (1u << 11));
  CHECK(at(draw.regs, gfx::kSpiPsInputCntl0) == 0);
  CHECK(at(draw.regs, gfx::kPaClVportXscale) == fbits(20) && at_offset(draw.regs, gfx::kPaClVportXscale.offset + 4) == fbits(30) &&
        at_offset(draw.regs, gfx::kPaClVportXscale.offset + 8) == fbits(10) && at_offset(draw.regs, gfx::kPaClVportXscale.offset + 12) == fbits(30));
  CHECK(at(draw.regs, gfx::kPaScVportScissor0Tl) == (0u | 4u << 16));
  CHECK(at(draw.regs, gfx::kPaScVportScissor0Br) == (25u | 48u << 16));
  CHECK(at(draw.regs, gfx::kSpiShaderColFormat) == 4 && at(draw.regs, gfx::kCbShaderMask) == 0xF && at(draw.regs, gfx::kDbDepthControl) == 0);
  const uint64_t table = at_offset(draw.regs, gfx::kSpiShaderUserDataGs0.offset + 8) | uint64_t{at_offset(draw.regs, gfx::kSpiShaderUserDataGs0.offset + 12)} << 32;
  CHECK((table & 0xFF) == 0);
  // V# 0: the bind offset 64 plus vertex 2 at a stride of 32; the records left: (256 - 128 - 16) / 32 + 1 = 4.
  const uint64_t base0 = s.f.queue.read32(table) | uint64_t{s.f.queue.read32(table + 4) & 0xFFFF} << 32;
  CHECK(base0 == s.vertices_gpu() + 64 + 2 * 32 && gfx::desc::kSqBufRsrcWord1_Stride.take(s.f.queue.read32(table + 4)) == 32);
  CHECK(s.f.queue.read32(table + 8) == 4);
  const uint64_t base1 = s.f.queue.read32(table + 16) | uint64_t{s.f.queue.read32(table + 20) & 0xFFFF} << 32;
  CHECK(base1 == base0 + 16 && s.f.queue.read32(table + 24) == 4);
  // The attribute ring descriptor in s[12:15]: one parameter, 16-byte records.
  CHECK(gfx::desc::kSqBufRsrcWord1_Stride.take(at_offset(draw.regs, gfx::kSpiShaderUserDataGs0.offset + 20)) == 16);
  // After the draws: the end-of-pass flush (RELEASE_MEM, WAIT_REG_MEM on its fence, ACQUIRE_MEM).
  uint32_t release = 0, wait = 0, acquire = 0;
  for (uint32_t i = 0; i < d.opcodes.size(); ++i) {
    if (d.opcodes[i] == kOpReleaseMem) release = i;
    if (d.opcodes[i] == kOpWaitRegMem) wait = i;
    if (d.opcodes[i] == kOpAcquireMem) acquire = i;
  }
  CHECK(release != 0 && wait == release + 1 && acquire == wait + 1);
  if (release) {
    const std::vector<uint32_t>& rel = d.bodies[release];
    const std::vector<uint32_t>& wt = d.bodies[wait];
    CHECK(rel[2] == wt[1] && rel[3] == wt[2] && rel[4] == 1 && wt[3] == 1);   // the fence address and the pass number
    CHECK(d.bodies[acquire][6] == job::kAcquireGcr);
  }

  // The same command buffer again: the same IB.
  const std::vector<uint32_t> first = s.f.queue.last_ib;
  CHECK(s.f.device->submit(s.cb));
  CHECK(decode(s.f.queue.last_ib).draws.size() == 2 && s.f.queue.last_ib.size() == first.size());
}

void test_constants_textures_indexed_depth() {
  Scene s;
  CHECK(s.ok);
  if (!s.ok) return;
  g::IShaderModule* cps = shader(*s.f.device, g::ShaderStage::Fragment, kConstFragment);
  g::IShaderModule* tps = shader(*s.f.device, g::ShaderStage::Fragment, kTexFragment);
  CHECK(cps && tps);
  if (!cps || !tps) return;
  g::GraphicsPipelineDesc cp = two_attributes(s.vs, cps);
  cp.depth_test = true;
  cp.depth_write = true;
  g::IPipeline* cpipe = s.f.device->create_graphics_pipeline(cp);
  g::GraphicsPipelineDesc tp = two_attributes(s.vs, tps);
  tp.texture_count = 1;
  g::IPipeline* tpipe = s.f.device->create_graphics_pipeline(tp);
  g::ImageDesc zd;
  zd.extent = {64, 64};
  zd.format = g::Format::D32Float;
  zd.usage = g::kImageDepthAttachment;
  g::IImage* z = s.f.device->create_image(zd);
  g::IBuffer* indices = s.f.device->create_buffer(64, g::kBufferIndex);
  CHECK(cpipe && tpipe && z && indices);
  if (!cpipe || !tpipe || !z || !indices) return;

  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.depth = z;
  pass.clear_color = false;
  pass.clear_depth_value = 0.5f;
  const float constants[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Linear;
  sampler.address_u = g::AddressMode::ClampToEdge;
  sampler.address_v = g::AddressMode::Repeat;
  s.cb->begin();
  s.cb->begin_render_pass(pass);
  s.cb->bind_pipeline(cpipe);
  s.cb->bind_vertex_buffer(s.vertices, 0);
  s.cb->push_constants(constants, sizeof(constants));
  s.cb->draw(6, 0);
  s.cb->bind_pipeline(tpipe);
  s.cb->bind_texture(0, s.target, sampler);
  s.cb->bind_index_buffer(indices, g::IndexType::Uint16, 8);
  s.cb->set_primitive_topology(g::PrimitiveTopology::LineList);
  s.cb->draw_indexed(10, 4, 1);
  s.cb->end_render_pass();
  CHECK(s.cb->end());
  CHECK(s.f.device->submit(s.cb));
  const Decoded d = decode(s.f.queue.last_ib);
  CHECK(d.ok && d.draws.size() == 3);
  if (d.draws.size() != 3) return;
  // The depth clear: colour writes off, depth test always and writing, the vertices at the clear depth.
  const DecodedDraw& clear = d.draws[0];
  CHECK(at(clear.regs, gfx::kCbTargetMask) == 0);
  CHECK(at(clear.regs, gfx::kDbDepthControl) == (1u << 1 | 1u << 2 | 7u << 4));
  CHECK(gfx::kDbZInfo_SwMode.take(at(clear.regs, gfx::kDbZInfo)) == gd::kSwMode64K2D);
  const uint64_t clear_table = at_offset(clear.regs, gfx::kSpiShaderUserDataGs0.offset + 8) | uint64_t{at_offset(clear.regs, gfx::kSpiShaderUserDataGs0.offset + 12)} << 32;
  const uint64_t clear_vb = s.f.queue.read32(clear_table) | uint64_t{s.f.queue.read32(clear_table + 4) & 0xFFFF} << 32;
  CHECK(s.f.queue.read32(clear_vb + 8) == fbits(0.5f) && s.f.queue.read32(clear_vb + 5 * 16 + 8) == fbits(0.5f));
  // The constants draw: LEQUAL depth test with writes; CONST[0..1] in the block after the table.
  const DecodedDraw& c = d.draws[1];
  CHECK(at(c.regs, gfx::kDbDepthControl) == (1u << 1 | 1u << 2 | 3u << 4));
  const uint64_t consts = pair(c.regs, gfx::kSpiShaderUserDataPs0);
  for (uint32_t i = 0; i < 8; ++i) CHECK(s.f.queue.read32(consts + 4 * i) == fbits(constants[i]));
  // The textured indexed draw: lines, DRAW_INDEX_2 from index 4 of the 16-bit buffer at offset 8, the vertex offset in the V#.
  const DecodedDraw& t = d.draws[2];
  CHECK(t.opcode == gd::kOpDrawIndex2);
  const uint64_t ib_base = static_cast<AmdNavi4xGraphicsDevice::Buffer*>(indices)->gpu() + 8;
  CHECK(t.index_base == ib_base && t.index_buffer_size == 28);
  CHECK(t.body[0] == 24 && (t.body[1] | uint64_t{t.body[2]} << 32) == ib_base + 8 && t.body[3] == 10 && t.body[4] == 0);
  CHECK(at(t.regs, gfx::kVgtPrimitiveType) == 2);   // DI_PT_LINELIST
  CHECK(at(t.regs, gfx::kVgtIndexType) == 0);       // 16-bit
  CHECK(at(t.regs, gfx::kDbDepthControl) == (3u << 4));   // the textured pipeline does not test depth (ZFUNC is left LEQUAL)
  const uint64_t table = at_offset(t.regs, gfx::kSpiShaderUserDataPs0.offset + 8) | uint64_t{at_offset(t.regs, gfx::kSpiShaderUserDataPs0.offset + 12)} << 32;
  const uint64_t v0 = s.f.queue.read32(table) | uint64_t{s.f.queue.read32(table + 4) & 0xFFFF} << 32;
  CHECK(v0 == s.vertices_gpu() + 32);   // vertex offset 1
  CHECK(s.f.queue.read32(table + 256) == static_cast<uint32_t>(s.target_gpu() >> 8));
  const uint32_t samp0 = s.f.queue.read32(table + 768);
  CHECK(gfx::desc::kSqImgSampWord0_ClampX.take(samp0) == 2 && gfx::desc::kSqImgSampWord0_ClampY.take(samp0) == 0);
  CHECK(gfx::desc::kSqImgSampWord2_XyMagFilter.take(s.f.queue.read32(table + 776)) == 1);
}

void test_submit_refusals() {
  Scene s;
  CHECK(s.ok);
  if (!s.ok) return;
  const uint32_t baseline = s.f.queue.live_blocks();
  g::RenderPassBegin pass;
  pass.color = s.target;
  const auto refused = [&](auto record) {
    s.cb->begin();
    record();
    const bool ok = s.f.device->submit(s.cb);
    const bool said = s.f.device->last_submit_failure() != 0 && *s.f.device->last_error() != 0;
    return !ok && said && s.f.queue.live_blocks() == baseline;
  };
  const uint32_t runs = s.f.queue.runs;
  CHECK(refused([&] { s.cb->draw(3); }));   // outside a pass
  CHECK(refused([&] { s.cb->begin_render_pass(pass); s.cb->begin_render_pass(pass); }));
  CHECK(refused([&] { s.cb->begin_render_pass(pass); }));   // never ended
  CHECK(refused([&] { s.cb->end_render_pass(); }));
  CHECK(refused([&] { s.cb->begin_render_pass(pass); s.cb->draw(3); s.cb->end_render_pass(); }));   // no pipeline
  CHECK(refused([&] { s.cb->begin_render_pass(pass); s.cb->bind_pipeline(s.pipe); s.cb->draw(3); s.cb->end_render_pass(); }));   // no vertex buffer
  CHECK(refused([&] {
    s.cb->begin_render_pass(pass);
    s.cb->bind_pipeline(s.pipe);
    s.cb->bind_vertex_buffer(s.vertices, 0);
    s.cb->draw_indexed(3);   // no index buffer
    s.cb->end_render_pass();
  }));
  CHECK(refused([&] {
    s.cb->begin_render_pass(pass);
    s.cb->bind_pipeline(s.pipe);
    s.cb->bind_vertex_buffer(s.vertices, 0);
    s.cb->bind_index_buffer(s.vertices, g::IndexType::Uint32, 0);
    s.cb->draw_indexed(64, 1);   // beyond the 64 indices of the buffer
    s.cb->end_render_pass();
  }));
  CHECK(refused([&] {
    s.cb->begin_render_pass(pass);
    s.cb->bind_pipeline(s.pipe);
    s.cb->bind_vertex_buffer(s.vertices, 0);
    s.cb->bind_index_buffer(s.vertices, g::IndexType::Uint32, 0);
    s.cb->draw_indexed(3, 0, -1);   // before the start of the vertex buffer
    s.cb->end_render_pass();
  }));
  CHECK(refused([&] { s.cb->bind_vertex_buffer(s.vertices, 2); }));   // misaligned
  // Objects of another device (the same class, another instance): refused, and destroying them here does nothing.
  Scene other;
  CHECK(other.ok);
  CHECK(refused([&] { s.cb->bind_pipeline(other.pipe); }));
  CHECK(refused([&] { s.cb->bind_vertex_buffer(other.vertices, 0); }));
  g::RenderPassBegin foreign;
  foreign.color = other.target;
  CHECK(refused([&] { s.cb->begin_render_pass(foreign); s.cb->end_render_pass(); }));
  g::GraphicsPipelineDesc mixed = two_attributes(other.vs, s.ps);
  CHECK(s.f.device->create_graphics_pipeline(mixed) == nullptr);
  s.f.device->destroy_image(other.target);
  s.f.device->destroy_buffer(other.vertices);
  s.f.device->destroy_pipeline(other.pipe);
  s.f.device->destroy_shader_module(other.vs);
  s.f.device->destroy_command_buffer(other.cb);
  CHECK(other.f.device->live_objects() == 6);
  CHECK(!s.f.device->submit(other.cb));
  CHECK(refused([&] { s.cb->set_primitive_topology(g::PrimitiveTopology::PatchList); }));
  CHECK(refused([&] { s.cb->set_scissor(g::Rect2D{0, 0, 4, 4}); }));   // outside a pass
  CHECK(refused([&] { s.cb->set_viewport(g::Viewport{0, 0, __builtin_nanf(""), 4, 0, 1}); }));
  CHECK(refused([&] { s.cb->set_viewport(g::Viewport{0, 0, 4, 4, 0, 2}); }));
  CHECK(refused([&] { s.cb->bind_texture(0, s.target, g::SamplerDesc{}); s.cb->bind_texture(1, other.target, g::SamplerDesc{}); }));
  g::RenderPassBegin none;
  none.color = nullptr;
  CHECK(refused([&] { s.cb->begin_render_pass(none); s.cb->end_render_pass(); }));
  g::RenderPassBegin nan_depth;
  g::ImageDesc zd;
  zd.extent = {64, 48};
  zd.format = g::Format::D32Float;
  zd.usage = g::kImageDepthAttachment;
  g::IImage* z = s.f.device->create_image(zd);
  zd.extent = {32, 48};
  g::IImage* small = s.f.device->create_image(zd);
  const uint32_t with_depth = s.f.queue.live_blocks();
  nan_depth.color = s.target;
  nan_depth.depth = z;
  nan_depth.clear_depth_value = __builtin_nanf("");
  s.cb->begin();
  s.cb->begin_render_pass(nan_depth);
  s.cb->end_render_pass();
  CHECK(!s.f.device->submit(s.cb) && s.f.queue.live_blocks() == with_depth);
  g::RenderPassBegin smaller = pass;
  smaller.depth = small;
  s.cb->begin();
  s.cb->begin_render_pass(smaller);
  s.cb->end_render_pass();
  CHECK(!s.f.device->submit(s.cb));
  g::RenderPassBegin depth_as_color;
  depth_as_color.color = z;
  s.cb->begin();
  s.cb->begin_render_pass(depth_as_color);
  s.cb->end_render_pass();
  CHECK(!s.f.device->submit(s.cb));
  // A textured pipeline drawn without its texture.
  g::IShaderModule* tps = shader(*s.f.device, g::ShaderStage::Fragment, kTexFragment);
  g::GraphicsPipelineDesc tp = two_attributes(s.vs, tps);
  tp.texture_count = 1;
  g::IPipeline* tpipe = s.f.device->create_graphics_pipeline(tp);
  s.cb->begin();
  s.cb->begin_render_pass(pass);
  s.cb->bind_pipeline(tpipe);
  s.cb->bind_vertex_buffer(s.vertices, 0);
  s.cb->draw(3);
  s.cb->end_render_pass();
  CHECK(!s.f.device->submit(s.cb));
  CHECK(s.f.queue.runs == runs);   // nothing reached the ring
  CHECK(!s.f.device->submit(nullptr));

  // Draws the interface lets go by: zero vertices, zero instances, a scissor that leaves nothing; ignored commands.
  s.cb->begin();
  s.cb->begin_render_pass(pass);
  s.cb->bind_pipeline(s.pipe);
  s.cb->bind_vertex_buffer(s.vertices, 0);
  s.cb->draw(0);
  s.cb->draw(3, 0, 0);
  s.cb->begin_query(0, g::QueryKind::Occlusion);
  s.cb->set_scissor(g::Rect2D{100, 100, 4, 4});
  s.cb->draw(3);
  s.cb->end_render_pass();
  CHECK(s.f.device->submit(s.cb));
  CHECK(decode(s.f.queue.last_ib).draws.size() == 1);   // the clear alone

  // The queue failing to run the IB, and failing to give memory for the data or the IB: refused, everything back.
  s.cb->begin();
  s.cb->begin_render_pass(pass);
  s.cb->bind_pipeline(s.pipe);
  s.cb->bind_vertex_buffer(s.vertices, 0);
  s.cb->draw(3);
  s.cb->end_render_pass();
  const uint32_t live = s.f.queue.live_blocks();
  s.f.queue.fail_run = true;
  CHECK(!s.f.device->submit(s.cb) && s.f.queue.live_blocks() == live);
  s.f.queue.fail_run = false;
  for (int64_t n = 0; n < 2; ++n) {
    s.f.queue.fail_allocation_after(n);
    CHECK(!s.f.device->submit(s.cb) && s.f.queue.live_blocks() == live);
    s.f.queue.fail_allocation_after(-1);
  }
  for (uint32_t n = 0; n < 6; ++n) {
    s.f.arena.fail_after(n);
    (void)s.f.device->submit(s.cb);
    s.f.arena.clear_failures();
    CHECK(s.f.queue.live_blocks() == live);
  }
  CHECK(s.f.device->submit(s.cb));
  CHECK(s.f.queue.bad_releases == 0 && s.f.queue.bad_runs == 0);
}

void test_varyings_by_semantic() {
  // Parameters matched by semantic and index, not by position: GENERIC[3] is the vertex shader's first parameter, GENERIC[0] its second,
  // and the pixel shader reads GENERIC[3] and a GENERIC[7] the vertex shader does not write (flat).
  Fixture f;
  CHECK(f.device->initialize() == GdDeviceStatus::kOk);
  g::IShaderModule* vs = shader(*f.device, g::ShaderStage::Vertex, kVertexTwo);
  g::IShaderModule* ps = shader(*f.device, g::ShaderStage::Fragment, kGenericThreeFragment);
  CHECK(vs && ps);
  if (!vs || !ps) return;
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = ps;
  p.vertex_stride = 16;
  p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float3, 0};
  p.attribute_count = 1;
  p.varying_count = 2;
  g::IPipeline* pipe = f.device->create_graphics_pipeline(p);
  CHECK(pipe != nullptr);
  if (!pipe) return;
  const auto* own = static_cast<const AmdNavi4xGraphicsDevice::Pipeline*>(pipe);
  const gpu::ShaderMetadata& vm = static_cast<const AmdNavi4xGraphicsDevice::ShaderModule*>(vs)->metadata();
  uint32_t param3 = 99;
  for (uint32_t i = 0; i < vm.output_count; ++i) {
    if (vm.outputs[i].semantic == gcn::TgsiSemantic::Generic && vm.outputs[i].semantic_index == 3) param3 = vm.outputs[i].location;
  }
  CHECK(param3 < 2);
  std::map<uint32_t, uint32_t> regs;
  for (const gd::RegWrite& w : own->registers.writes()) regs[w.offset] = w.value;
  CHECK(at(regs, gfx::kSpiShaderGsOutConfigPs) == (1u | 2u << 11));
  CHECK(at(regs, gfx::kSpiPsInputCntl0) == param3);
  CHECK(at_offset(regs, gfx::kSpiPsInputCntl0.offset + 4) == (0x20u | 1u << 10));
  // A Float3 attribute: three components, W reads 1.
  CHECK(own->attributes[0].components == 3 && own->attributes[0].format == gd::BufferFormat::k32_32_32Float);
}

}  // namespace

int main() {
  test_stage_encoders();
  test_initialise();
  test_resources();
  test_shaders_and_pipelines();
  test_submit_clear_and_draw();
  test_constants_textures_indexed_depth();
  test_submit_refusals();
  test_varyings_by_semantic();
  if (g_failed) {
    printf("AmdNavi4xGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xGraphicsDeviceTest: all passed\n");
  return 0;
}
