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

// AmdR600GraphicsDevice (docs/Hardware/AMD/R600R700.md 11, checklist F8b) on a fake GPU (FakeAmdR600Gd.hpp). The IBs it executes
// are read here, independently of the device, into the register state of each draw (PM4 type 3: SET_CONFIG_REG at 0x8000,
// SET_CONTEXT_REG at 0x28000, SET_RESOURCE in 7-dword slots, SET_SAMPLER in 3-dword slots, DRAW_INDEX and DRAW_INDEX_AUTO), and
// checked against the document: the targets at the images' GPU addresses (in 256-byte units), the programs inside the pipeline's code
// block, the vertex resources at the buffers with their strides, the constants in the upload block, the index address. Then the
// pixel paths, present, and every refusal and failure path, on R600, RV610, RV670, RS780 and RV770, with no leaks.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeAmdR600Alloc.hpp"
#include "FakeAmdR600Gd.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600StateRegisters.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using amd_r600_test::FakeAmdR600Alloc;
using amd_r600_test::FakeAmdR600Gd;
using amd_r600_test::FakeAmdR600Screen;
using hardware::amd_radeon::Family;
namespace g = graphics;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const AmdR600Chip kChips[] = {
    AmdR600Chip::for_tests(Family::R600, 0x9400),  AmdR600Chip::for_tests(Family::RV610, 0x94C1),
    AmdR600Chip::for_tests(Family::RV670, 0x9501), AmdR600Chip::for_tests(Family::RS780, 0x9610, true),
    AmdR600Chip::for_tests(Family::RV770, 0x9440),
};
const AmdR600Tiling kTiling{4, 2, 256};

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }

// --- An independent reading of the IBs (10.5, 11.6, 11.7, 11.8).
constexpr uint32_t kOpSetConfig = 0x68, kOpSetContext = 0x69, kOpSetResource = 0x6D, kOpSetSampler = 0x6E, kOpDrawIndex = 0x2B,
                   kOpDrawAuto = 0x2D, kOpNumInstances = 0x2F, kOpIndexType = 0x2A;

struct DrawRecord {
  std::map<uint32_t, uint32_t> regs;
  std::map<uint32_t, std::vector<uint32_t>> resources, samplers;
  bool indexed = false;
  uint32_t count = 0, initiator = 0, instances = 0, index_type = 0;
  uint64_t index_address = 0;
  uint32_t reg(uint32_t r) const {
    auto it = regs.find(r);
    return it == regs.end() ? 0xDEADBEEF : it->second;
  }
  std::vector<uint32_t> resource(uint32_t slot) const {
    auto it = resources.find(slot);
    return it == resources.end() ? std::vector<uint32_t>(7, 0xDEADBEEF) : it->second;
  }
  std::vector<uint32_t> sampler(uint32_t slot) const {
    auto it = samplers.find(slot);
    return it == samplers.end() ? std::vector<uint32_t>(3, 0xDEADBEEF) : it->second;
  }
};

struct Stream {
  bool ok = true;
  std::vector<DrawRecord> draws;
  DrawRecord state;

  static Stream parse(const std::vector<uint32_t>& w) {
    Stream s;
    uint32_t instances = 1, index_type = 0;
    for (size_t i = 0; i < w.size();) {
      const uint32_t h = w[i];
      if (h >> 30 == 2) {   // type-2 filler
        ++i;
        continue;
      }
      if (h >> 30 != 3) {
        s.ok = false;
        break;
      }
      const uint32_t n = ((h >> 16) & 0x3FFF) + 1, op = (h >> 8) & 0xFF;
      if (i + n >= w.size()) {
        s.ok = false;
        break;
      }
      const uint32_t* b = &w[i + 1];
      auto regs = [&](uint32_t base) {
        for (uint32_t k = 1; k < n; ++k) s.state.regs[base + 4 * (b[0] + k - 1)] = b[k];
      };
      switch (op) {
        case kOpSetConfig: regs(0x8000); break;
        case kOpSetContext: regs(0x28000); break;
        case kOpSetResource:
          for (uint32_t k = 1; k + 7 <= n; k += 7) s.state.resources[b[0] / 7 + (k - 1) / 7] = std::vector<uint32_t>(b + k, b + k + 7);
          break;
        case kOpSetSampler:
          for (uint32_t k = 1; k + 3 <= n; k += 3) s.state.samplers[b[0] / 3 + (k - 1) / 3] = std::vector<uint32_t>(b + k, b + k + 3);
          break;
        case kOpNumInstances: instances = b[0]; break;
        case kOpIndexType: index_type = b[0]; break;
        case kOpDrawAuto: {
          DrawRecord d = s.state;
          d.count = b[0];
          d.initiator = b[1];
          d.instances = instances;
          s.draws.push_back(d);
          break;
        }
        case kOpDrawIndex: {
          DrawRecord d = s.state;
          d.indexed = true;
          d.index_address = b[0] | uint64_t{b[1] & 0xFF} << 32;
          d.count = b[2];
          d.initiator = b[3];
          d.instances = instances;
          d.index_type = index_type;
          s.draws.push_back(d);
          break;
        }
        default: break;
      }
      i += 1 + n;
    }
    return s;
  }
};

// --- Programs.
const char* kVs =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "DCL CONST[0..1]\n"
    "0: MOV OUT[0], IN[0]\n"
    "1: ADD OUT[1], IN[1], CONST[1]\n"
    "END\n";
const char* kFsColour =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "0: MOV OUT[0], IN[0]\n"
    "END\n";
const char* kFsTexture =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "DCL TEMP[0]\n"
    "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n"
    "1: MUL OUT[0], TEMP[0], IN[0]\n"
    "END\n";

g::IShaderModule* shader(g::IGraphicsDevice& d, g::ShaderStage stage, const char* text) {
  g::ShaderModuleDesc desc;
  desc.stage = stage;
  desc.tgsi = text;
  return d.create_shader_module(desc);
}

g::GraphicsPipelineDesc pipeline_desc(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 32;
  p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  p.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
  p.attribute_count = 2;
  p.varying_count = 1;
  p.cull_mode = g::CullMode::None;
  return p;
}

g::IImage* image(g::IGraphicsDevice& d, uint32_t w, uint32_t h, g::Format f, uint32_t usage, bool stencil = false) {
  g::ImageDesc desc;
  desc.extent = g::Extent2D{w, h};
  desc.format = f;
  desc.usage = usage;
  desc.stencil = stencil;
  return d.create_image(desc);
}

struct Rig {
  const AmdR600Chip& chip;
  FakeAmdR600Alloc alloc;
  FakeAmdR600Gd gpu;
  explicit Rig(const AmdR600Chip& c) : chip(c), gpu(c, kTiling) {}
};

uint32_t addr256(const AmdR600GdMemory* m, uint64_t offset = 0) { return static_cast<uint32_t>((m->gpu_address + offset) >> 8); }

// --- Tests -------------------------------------------------------------------------------------------------------------------

void test_info_and_init(const AmdR600Chip& chip) {
  Rig r(chip);
  {
    AmdR600GraphicsDevice d(r.alloc, r.gpu);
    CHECK(!d.ready());
    CHECK(d.create_buffer(64, g::kBufferVertex) == nullptr);   // nothing before initialize
    CHECK(d.initialize() && d.ready() && d.initialize());
    const g::DeviceInfo info = d.info();
    CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu && strstr(info.name, "AMD Radeon") != nullptr);
    CHECK((info.features & g::kFeatureBlendState) && (info.features & g::kFeatureMultipleTargets) && (info.features & g::kFeatureLines));
    CHECK(((info.features & g::kFeatureIndependentBlend) != 0) == !chip.is(Family::R600));
    CHECK(info.limits.color_targets == 8 && info.limits.texture_units == 16 && info.limits.stencil && info.max_push_constant_bytes == 1024);
    CHECK(r.gpu.live() == 3);   // the IB, the upload area, the blit programs
  }
  CHECK(r.gpu.live() == 0 && r.gpu.bad_releases() == 0 && r.alloc.live() == 0);

  // Every block allocation of initialize failing in turn: refused, nothing left behind.
  for (int64_t n = 0; n < 3; ++n) {
    FakeAmdR600Gd gpu(chip, kTiling);
    gpu.fail_after(n);
    {
      AmdR600GraphicsDevice d(r.alloc, gpu);
      CHECK(!d.initialize() && !d.ready());
    }
    CHECK(gpu.live() == 0 && gpu.bad_releases() == 0);
  }
  // Heap failures during initialize.
  for (int64_t n = 0; n < 64; ++n) {
    FakeAmdR600Gd gpu(chip, kTiling);
    r.alloc.fail_after(n);
    bool ok = false;
    {
      AmdR600GraphicsDevice d(r.alloc, gpu);
      ok = d.initialize();
    }
    r.alloc.fail_after(-1);
    CHECK(gpu.live() == 0 && r.alloc.live() == 0);
    if (ok) break;
  }
  // A stream or upload area too small for one draw is refused.
  AmdR600GraphicsDevice small(r.alloc, r.gpu, 1024, 1 << 20);
  CHECK(!small.initialize());
  AmdR600GraphicsDevice small_upload(r.alloc, r.gpu, kGdStreamDwords, 4096);
  CHECK(!small_upload.initialize());
}

void test_resources(const AmdR600Chip& chip) {
  Rig r(chip);
  AmdR600GraphicsDevice d(r.alloc, r.gpu);
  CHECK(d.initialize());
  // Buffers.
  g::IBuffer* b = d.create_buffer(100, g::kBufferVertex | g::kBufferIndex);
  CHECK(b && b->size() == 100 && b->map().size() == 100);
  CHECK(d.memory_of(b) && (d.memory_of(b)->gpu_address & 4095) == 0);
  CHECK(d.create_buffer(0, g::kBufferVertex) == nullptr);
  CHECK(d.create_buffer(64, g::kBufferStorage) == nullptr);   // storage buffers are not offered
  // Images: colour (linear aligned), depth (1D tiled), with and without stencil; refusals.
  g::IImage* c = image(d, 100, 37, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImageSampled);
  CHECK(c && c->extent().width == 100 && d.layout_of(c));
  CHECK(d.layout_of(c)->levels[0].pitch >= 100 && d.layout_of(c)->levels[0].pitch % 64 == 0);
  g::IImage* z = image(d, 100, 37, g::Format::D32Float, g::kImageDepthAttachment);
  g::IImage* zs = image(d, 100, 37, g::Format::D32Float, g::kImageDepthAttachment, true);
  CHECK(z && zs && d.memory_of(zs)->bytes >= d.memory_of(z)->bytes);
  CHECK(d.memory_of(z)->tiling == kCsTilingMicro && d.memory_of(c)->tiling == 0);
  CHECK(image(d, 0, 4, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment) == nullptr);
  CHECK(image(d, 8193, 4, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment) == nullptr);
  CHECK(image(d, 4, 4, g::Format::D32Float, g::kImageDepthAttachment | g::kImageSampled) == nullptr);
  CHECK(image(d, 4, 4, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment, true) == nullptr);
  g::ImageDesc mips;
  mips.extent = g::Extent2D{16, 16};
  mips.mip_levels = 2;
  CHECK(d.create_image(mips) == nullptr);
  // Pixels round trip, both channel orders (R8G8B8A8 memory has red in the low byte).
  std::vector<uint32_t> in(100 * 37), out(100 * 37);
  for (size_t i = 0; i < in.size(); ++i) in[i] = 0x80000000u | static_cast<uint32_t>(i * 2654435761u >> 8);
  CHECK(c->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
  CHECK(c->read_pixels(ArrayView<uint32_t>(out.data(), out.size())) && out == in);
  const ByteView cbytes = d.memory_of(c)->cpu;
  CHECK((cbytes[0] | cbytes[1] << 8 | cbytes[2] << 16 | uint32_t{cbytes[3]} << 24) == in[0]);
  CHECK(!c->read_pixels(ArrayView<uint32_t>(out.data(), out.size() - 1)));
  CHECK(!z->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
  g::IImage* rgba = image(d, 2, 1, g::Format::R8G8B8A8Unorm, g::kImageColorAttachment);
  const uint32_t px[2] = {0x11223344u, 0xAABBCCDDu};
  uint32_t back[2] = {};
  CHECK(rgba->write_pixels(ArrayView<const uint32_t>(px, 2)) && rgba->read_pixels(ArrayView<uint32_t>(back, 2)));
  CHECK(back[0] == px[0] && back[1] == px[1]);
  const ByteView rbytes = d.memory_of(rgba)->cpu;
  CHECK(rbytes[0] == 0x22 && rbytes[1] == 0x33 && rbytes[2] == 0x44 && rbytes[3] == 0x11);
  // Shaders: compile errors carry a message; other stages refused.
  CHECK(shader(d, g::ShaderStage::Vertex, "VERT\n0: BOGUS OUT[0]\nEND\n") == nullptr && d.last_shader_message()[0] != 0);
  CHECK(shader(d, g::ShaderStage::Compute, kVs) == nullptr);
  g::ShaderModuleDesc none;
  CHECK(d.create_shader_module(none) == nullptr);
  // Destroying releases the blocks; foreign objects are ignored.
  const size_t live = r.gpu.live();
  d.destroy_buffer(b);
  d.destroy_image(c);
  d.destroy_image(nullptr);
  CHECK(r.gpu.live() == live - 2 && r.gpu.bad_releases() == 0);
  // GPU memory exhausted.
  r.gpu.fail_after(0);
  CHECK(d.create_buffer(64, g::kBufferVertex) == nullptr);
  CHECK(image(d, 4, 4, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment) == nullptr);
  r.gpu.fail_after(-1);
}

struct Scene {
  g::IImage* target = nullptr;
  g::IImage* depth = nullptr;
  g::IImage* texture = nullptr;
  g::IBuffer* vertices = nullptr;
  g::IBuffer* indices = nullptr;
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* fs = nullptr;
  g::IShaderModule* fs_texture = nullptr;
  g::IPipeline* pipeline = nullptr;
  g::IPipeline* textured = nullptr;
  bool make(AmdR600GraphicsDevice& d) {
    target = image(d, 64, 48, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImagePresent);
    depth = image(d, 64, 48, g::Format::D32Float, g::kImageDepthAttachment, true);
    texture = image(d, 16, 16, g::Format::B8G8R8A8Unorm, g::kImageSampled);
    vertices = d.create_buffer(32 * 64, g::kBufferVertex);
    indices = d.create_buffer(256, g::kBufferIndex);
    vs = shader(d, g::ShaderStage::Vertex, kVs);
    fs = shader(d, g::ShaderStage::Fragment, kFsColour);
    fs_texture = shader(d, g::ShaderStage::Fragment, kFsTexture);
    if (!target || !depth || !texture || !vertices || !indices || !vs || !fs || !fs_texture) return false;
    g::GraphicsPipelineDesc p = pipeline_desc(vs, fs);
    p.depth_test = true;
    p.depth_write = true;
    pipeline = d.create_graphics_pipeline(p);
    p = pipeline_desc(vs, fs_texture);
    p.texture_count = 1;
    textured = d.create_graphics_pipeline(p);
    return pipeline && textured;
  }
};

void record_frame(g::ICommandBuffer* cb, Scene& s, uint32_t draws = 1) {
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.depth = s.depth;
  pass.clear_color_value = g::Vec4{0.25f, 0.5f, 0.75f, 1.0f};
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 64);
  const float constants[8] = {0, 0, 0, 0, 0.5f, 0.25f, 0.125f, 1.0f};
  cb->push_constants(constants, sizeof(constants));
  for (uint32_t i = 0; i < draws; ++i) cb->draw(3, 2, 1, 0);
  cb->bind_index_buffer(s.indices, g::IndexType::Uint16, 8);
  cb->draw_indexed(6, 1, 2, 4, 1);
  cb->bind_pipeline(s.textured);
  cb->bind_texture(0, s.texture, g::SamplerDesc{});
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(cb->end());
}

void test_frame(const AmdR600Chip& chip) {
  Rig r(chip);
  {
    AmdR600GraphicsDevice d(r.alloc, r.gpu);
    CHECK(d.initialize());
    Scene s;
    CHECK(s.make(d));
    if (!s.pipeline) return;
    g::ICommandBuffer* cb = d.create_command_buffer();
    record_frame(cb, s);
    CHECK(d.submit(cb));
    CHECK(d.failure() == AmdR600GdFailure::None && d.submits() == 1 && d.batches() == 1 && r.gpu.ibs.size() == 1);
    if (r.gpu.ibs.size() != 1) return;
    const Stream st = Stream::parse(r.gpu.ibs[0]);
    CHECK(st.ok);
    // The clear (a draw of the blitter) and the three draws.
    CHECK(st.draws.size() >= 4);
    if (st.draws.size() < 4) return;
    const DrawRecord& a = st.draws[st.draws.size() - 3];
    const DrawRecord& ix = st.draws[st.draws.size() - 2];
    const DrawRecord& t = st.draws[st.draws.size() - 1];
    const AmdR600GdMemory* code = d.code_of(s.pipeline);
    CHECK(code != nullptr);
    // Targets (11.3): the image addresses in 256-byte units.
    CHECK(a.reg(st::kCbColor0Base) == addr256(d.memory_of(s.target)));
    CHECK(a.reg(st::kDbDepthBase) == addr256(d.memory_of(s.depth)));
    CHECK(st::kCbColor0Info_ArrayMode.take(a.reg(st::kCbColor0Info)) == 1);   // linear aligned
    // Programs (11.6): the fetch shader at the start of the code block, VS and PS inside it.
    CHECK(a.reg(st::kSqPgmStartFs) == addr256(code));
    const uint32_t vs = a.reg(st::kSqPgmStartVs), ps = a.reg(st::kSqPgmStartPs);
    CHECK(vs > addr256(code) && ps > vs && ps < addr256(code, code->bytes));
    // Depth test on, written (11.4).
    CHECK(st::kDbDepthControl_ZEnable.take(a.reg(st::kDbDepthControl)) == 1);
    CHECK(st::kDbDepthControl_ZWriteEnable.take(a.reg(st::kDbDepthControl)) == 1);
    // The vertex buffer (11.7): FS resource 320, at buffer + 64, stride 32.
    const std::vector<uint32_t> vb = a.resource(320);
    const AmdR600GdMemory* vm = d.memory_of(s.vertices);
    CHECK(vb[0] == static_cast<uint32_t>(vm->gpu_address + 64));
    CHECK(vb[1] == 32 * 64 - 64 - 1);
    CHECK(st::kSqVtxConstantWord2_0_Stride.take(vb[2]) == 32);
    // The constants (11.7): VS and PS cache 0 at the same place in the upload block, holding what was pushed.
    const uint32_t cvs = a.reg(0x28980), cps = a.reg(0x28940);
    CHECK(cvs == cps && cvs != 0xDEADBEEF);
    const AmdR600GdMemory* upload = r.gpu.find(uint64_t{cvs} << 8);
    CHECK(upload != nullptr);
    if (upload) {
      const uint64_t at = (uint64_t{cvs} << 8) - upload->gpu_address;
      float v[8];
      memcpy(v, upload->cpu.data() + at, sizeof(v));
      CHECK(v[4] == 0.5f && v[5] == 0.25f && v[6] == 0.125f && v[7] == 1.0f && v[0] == 0.0f);
    }
    // Non-indexed: 3 vertices from vertex 2 (the index offset), auto-index source.
    CHECK(!a.indexed && a.count == 3 && a.reg(st::kVgtIndxOffset) == 2 && a.instances == 1);
    // Indexed: 6 indices from index 1 at offset 8 (16-bit), vertex offset 2, 4 instances.
    CHECK(ix.indexed && ix.count == 6 && ix.instances == 4 && ix.reg(st::kVgtIndxOffset) == 2);
    CHECK(ix.index_address == d.memory_of(s.indices)->gpu_address + 8 + 2);
    CHECK((ix.index_type & 3) == 0);
    // The texture (11.7, 11.14): PS resource 0 at the texture's address, sampler 0 set.
    const std::vector<uint32_t> tr = t.resource(0);
    CHECK(tr[2] == addr256(d.memory_of(s.texture)));
    CHECK(t.sampler(0)[0] != 0xDEADBEEF);
    CHECK(t.reg(st::kSqPgmStartPs) != ps);   // the textured pipeline's own programs
    // A second submit reuses the IB.
    CHECK(d.submit(cb));
    CHECK(d.submits() == 2 && r.gpu.ibs.size() == 2 && r.gpu.ibs[0] == r.gpu.ibs[1]);
    // Present: the target's pixels on the screen (clipped to it), then present.
    FakeAmdR600Screen screen(32, 32);
    CHECK(!d.present(s.target) && d.failure() == AmdR600GdFailure::Unsupported);   // no display
    r.gpu.set_display(&screen);
    std::vector<uint32_t> px(64 * 48);
    for (size_t i = 0; i < px.size(); ++i) px[i] = static_cast<uint32_t>(i) | 0xFF000000u;
    CHECK(s.target->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
    CHECK(d.present(s.target) && screen.presents == 1);
    CHECK((screen.at(0, 0) & 0xFFFFFF) == (px[0] & 0xFFFFFF) && (screen.at(31, 31) & 0xFFFFFF) == (px[31 * 64 + 31] & 0xFFFFFF));
    CHECK(!d.present(s.depth) && !d.present(s.texture));   // not presentable
  }
  CHECK(r.gpu.live() == 0 && r.gpu.bad_releases() == 0 && r.alloc.live() == 0);
}

void test_flush_when_full(const AmdR600Chip& chip) {
  // A stream of the smallest size and many draws: the device sends several IBs, each checked, each re-establishing the pass.
  Rig r(chip);
  AmdR600GraphicsDevice d(r.alloc, r.gpu, kGdDrawReserve * 2, 1 << 16);
  CHECK(d.initialize());
  Scene s;
  CHECK(s.make(d));
  g::ICommandBuffer* cb = d.create_command_buffer();
  record_frame(cb, s, 200);
  CHECK(d.submit(cb));
  CHECK(d.batches() > 1 && r.gpu.ibs.size() == d.batches() && d.submits() == 1);
  uint32_t draws = 0;
  for (const std::vector<uint32_t>& ib : r.gpu.ibs) {
    CHECK(ib.size() <= kGdDrawReserve * 2);
    const Stream st = Stream::parse(ib);
    CHECK(st.ok);
    for (const DrawRecord& dr : st.draws) {
      if (dr.reg(st::kSqPgmStartFs) == addr256(d.code_of(s.pipeline)) && !dr.indexed && dr.count == 3) {
        ++draws;
        CHECK(dr.reg(st::kCbColor0Base) == addr256(d.memory_of(s.target)));
      }
    }
  }
  CHECK(draws == 200);
}

void test_pipeline_refusals(const AmdR600Chip& chip) {
  Rig r(chip);
  AmdR600GraphicsDevice d(r.alloc, r.gpu);
  CHECK(d.initialize());
  g::IShaderModule* vs = shader(d, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(d, g::ShaderStage::Fragment, kFsColour);
  CHECK(vs && fs);
  g::GraphicsPipelineDesc p = pipeline_desc(vs, fs);
  CHECK(d.create_graphics_pipeline(p) != nullptr);
  g::GraphicsPipelineDesc q = p;
  q.attribute_count = 1;   // IN[1] without an attribute
  CHECK(d.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.attributes[1].format = g::VertexFormat::Unorm8x4;   // not offered (kFeatureVertexFormats)
  CHECK(d.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.attributes[1].per_instance = true;
  CHECK(d.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.vertex_stride = 2048;
  CHECK(d.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.vertex_shader = fs;   // swapped stages
  q.fragment_shader = vs;
  CHECK(d.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.blend.custom = true;
  q.blend.enable = true;
  q.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(d.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.independent_blend = true;
  q.color_target_count = 2;
  CHECK((d.create_graphics_pipeline(q) != nullptr) == !chip.is(Family::R600));
  q = p;
  q.color_target_count = 0;
  CHECK(d.create_graphics_pipeline(q) == nullptr);
  // Code block allocation fails.
  r.gpu.fail_after(0);
  CHECK(d.create_graphics_pipeline(p) == nullptr);
  r.gpu.fail_after(-1);
  // Heap failures throughout pipeline creation: refused or made, never leaking.
  for (int64_t n = 0; n < 400; ++n) {
    r.alloc.fail_after(n);
    g::IPipeline* made = d.create_graphics_pipeline(p);
    r.alloc.fail_after(-1);
    if (made) {
      d.destroy_pipeline(made);
      break;
    }
  }
}

void test_submit_failures(const AmdR600Chip& chip) {
  Rig r(chip);
  AmdR600GraphicsDevice d(r.alloc, r.gpu);
  CHECK(d.initialize());
  Scene s;
  CHECK(s.make(d));
  g::ICommandBuffer* cb = d.create_command_buffer();
  auto expect = [&](AmdR600GdFailure f, int line) {
    const bool ok = d.submit(cb);
    if (ok || d.failure() != f) {
      printf("FAILED line %d: submit gave %s (%s)\n", line, ok ? "ok" : "failure", amd_r600_gd_failure_name(d.failure()));
      ++g_failed;
    }
  };
  // Not a command buffer of this device.
  g::CommandRecorder foreign(r.alloc);
  foreign.begin();
  CHECK(foreign.end());
  CHECK(!d.submit(&foreign) && d.failure() == AmdR600GdFailure::NotRecorded);
  CHECK(!d.submit(nullptr) && d.failure() == AmdR600GdFailure::NotRecorded);
  // A draw outside a pass; a pass not ended; a pass inside a pass.
  cb->begin();
  cb->bind_pipeline(s.pipeline);
  cb->draw(3, 0, 1, 0);
  CHECK(cb->end());
  expect(AmdR600GdFailure::BadDraw, __LINE__);
  g::RenderPassBegin pass;
  pass.color = s.target;
  cb->begin();
  cb->begin_render_pass(pass);
  CHECK(cb->end());
  expect(AmdR600GdFailure::BadPass, __LINE__);
  cb->begin();
  cb->begin_render_pass(pass);
  cb->begin_render_pass(pass);
  CHECK(cb->end());
  expect(AmdR600GdFailure::BadPass, __LINE__);
  // A pass on an image that is not a colour target; mismatched sizes.
  g::RenderPassBegin bad = pass;
  bad.color = s.texture;
  cb->begin();
  cb->begin_render_pass(bad);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(AmdR600GdFailure::BadPass, __LINE__);
  g::IImage* small_depth = image(d, 8, 8, g::Format::D32Float, g::kImageDepthAttachment);
  bad = pass;
  bad.depth = small_depth;
  cb->begin();
  cb->begin_render_pass(bad);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(AmdR600GdFailure::BadPass, __LINE__);
  // A draw without the vertex buffer its pipeline reads.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(AmdR600GdFailure::BadDraw, __LINE__);
  // Indices past the end of the index buffer.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->bind_index_buffer(s.indices, g::IndexType::Uint32, 0);
  cb->draw_indexed(65, 0, 0, 1, 0);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(AmdR600GdFailure::StateRefused, __LINE__);
  // A textured draw without its texture; a texture that is not sampled.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.textured);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(AmdR600GdFailure::TextureRefused, __LINE__);
  cb->begin();
  cb->bind_texture(0, s.target, g::SamplerDesc{});
  CHECK(cb->end());
  expect(AmdR600GdFailure::TextureRefused, __LINE__);
  // A topology this device does not draw.
  cb->begin();
  cb->set_primitive_topology(g::PrimitiveTopology::TriangleListAdjacency);
  CHECK(cb->end());
  expect(AmdR600GdFailure::Unsupported, __LINE__);
  // A viewport of infinite size.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  g::Viewport vp;
  vp.width = __builtin_inff();
  vp.height = 4;
  cb->set_viewport(vp);
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(AmdR600GdFailure::StateRefused, __LINE__);
  // The GPU not running; the GPU not finishing.
  record_frame(cb, s);
  r.gpu.set_running(false);
  expect(AmdR600GdFailure::NotRunning, __LINE__);
  r.gpu.set_running(true);
  r.gpu.fail_execute(true);
  expect(AmdR600GdFailure::GpuFailed, __LINE__);
  r.gpu.fail_execute(false);
  CHECK(d.submit(cb) && d.failure() == AmdR600GdFailure::None);
  // Heap failures during a submit: refused or done, never leaking, never an IB the checker did not pass.
  for (int64_t n = 0; n < 200; ++n) {
    r.alloc.fail_after(n);
    const bool ok = d.submit(cb);
    r.alloc.fail_after(-1);
    CHECK(ok || d.failure() == AmdR600GdFailure::OutOfMemory);
    if (ok) break;
  }
  CHECK(r.gpu.bad_ibs() == 0);
  // Viewport and scissor that are set: the scissor clamped into the target.
  r.gpu.ibs.clear();
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  g::Viewport v2;
  v2.x = 4;
  v2.y = 2;
  v2.width = 32;
  v2.height = 16;
  cb->set_viewport(v2);
  cb->set_scissor(g::Rect2D{-5, 10, 500, 20});
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(cb->end());
  CHECK(d.submit(cb) && r.gpu.ibs.size() == 1);
  if (r.gpu.ibs.size() == 1) {
    const Stream st = Stream::parse(r.gpu.ibs[0]);
    CHECK(!st.draws.empty());
    if (!st.draws.empty()) {
      const DrawRecord& dr = st.draws.back();
      CHECK(dr.reg(st::kPaClVportXscale_0) == fb(16.0f));
      CHECK(dr.reg(st::kPaClVportXscale_0 + 4) == fb(20.0f));   // XOFFSET = x + width / 2
    }
  }
}

}  // namespace

int main() {
  for (const AmdR600Chip& chip : kChips) {
    test_info_and_init(chip);
    test_resources(chip);
    test_frame(chip);
    test_flush_when_full(chip);
    test_pipeline_refusals(chip);
    test_submit_failures(chip);
  }
  if (g_failed) {
    printf("AmdR600GraphicsDeviceTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdR600GraphicsDeviceTest: all passed\n");
  return 0;
}
