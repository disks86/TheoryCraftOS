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

// AmdEvergreenGraphicsDevice (docs/Hardware/AMD/EvergreenNorthernIslands.md 11, checklist G8) on a fake GPU (FakeAmdEvergreenGd.hpp):
// the IBs it sends are parsed here, independently of the device, into the register state of each draw (the PM4 type-3 packets of 10.5:
// SET_CONFIG_REG at 0x8000, SET_CONTEXT_REG at 0x28000, SET_RESOURCE at 0x30000 in 8-dword slots, SET_SAMPLER at 0x3C000 in 3-dword
// slots, SET_CTL_CONST at 0x3CFF0, SET_LOOP_CONST at 0x3A200), and checked against the document: targets at the images' addresses,
// the viewport transform, the vertex resources at the buffers, the constants in memory, the draw packets. The uploaded programs are
// run on the shader-core model (FakeAmdEvergreenShaderCore.hpp) with the vertices read through the resource words the device wrote
// and the constants read through ALU_CONST_CACHE, so a wrong address or stride shows up as wrong outputs. The fake carries out the
// CP_DMA fills, so the clears are read back through read_pixels. Then every refusal and failure path.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenGd.hpp"
#include "FakeAmdEvergreenShaderCore.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"

using namespace hardware;
using namespace hardware::amd_evergreen;
using drivertest::DmaArena;
using drivertest::EvergreenShaderCore;
using drivertest::FakeEvergreenDisplay;
using drivertest::FakeEvergreenGdBackend;
using hardware::amd_radeon::Family;
using Vec = EvergreenShaderCore::Vec;
namespace g = graphics;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip_of(Family family) {
  for (const tables::DeviceRow& row : tables::kDevices) {
    if (static_cast<uint32_t>(Family::Cedar) + row.family != static_cast<uint32_t>(family)) continue;
    AmdEvergreenChip chip;
    if (AmdEvergreenChip::identify(row.device, &chip)) return chip;
  }
  printf("FAILED: no device of family %u\n", static_cast<unsigned>(family));
  ++g_failed;
  return AmdEvergreenChip{};
}

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }
float bf(uint32_t u) { return __builtin_bit_cast(float, u); }
bool near(float a, float b, float eps = 1e-5f) { return fabsf(a - b) <= eps; }

// --- An independent reading of the IBs (10.5, 11.6, 11.7).
constexpr uint32_t kOpSetConfig = 0x68, kOpSetContext = 0x69, kOpSetLoop = 0x6C, kOpSetResource = 0x6D, kOpSetSampler = 0x6E,
                   kOpSetCtl = 0x6F, kOpCpDma = 0x41, kOpDrawIndex = 0x2B, kOpDrawAuto = 0x2D, kOpNumInstances = 0x2F,
                   kOpIndexType = 0x2A;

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
    return it == resources.end() ? std::vector<uint32_t>() : it->second;
  }
  std::vector<uint32_t> sampler(uint32_t slot) const {
    auto it = samplers.find(slot);
    return it == samplers.end() ? std::vector<uint32_t>() : it->second;
  }
};
struct Fill {
  uint64_t dst = 0;
  uint32_t value = 0, bytes = 0;
};
struct Stream {
  bool ok = true;
  std::vector<DrawRecord> draws;
  std::vector<Fill> fills;
  std::vector<uint32_t> opcodes;
  DrawRecord state;   // after the last packet

  static Stream parse(const std::vector<uint32_t>& w) {
    Stream s;
    uint32_t instances = 1, index_type = 0;
    for (size_t i = 0; i < w.size();) {
      const uint32_t h = w[i];
      if (h >> 30 != 3) {
        s.ok = false;
        break;
      }
      const uint32_t n = ((h >> 16) & 0x3FFF) + 1, op = (h >> 8) & 0xFF;
      if (i + n >= w.size()) {
        s.ok = false;
        break;
      }
      s.opcodes.push_back(op);
      const uint32_t* b = &w[i + 1];
      auto regs = [&](uint32_t base) {
        for (uint32_t k = 1; k < n; ++k) s.state.regs[base + 4 * (b[0] + k - 1)] = b[k];
      };
      switch (op) {
        case kOpSetConfig: regs(0x8000); break;
        case kOpSetContext: regs(0x28000); break;
        case kOpSetLoop: regs(0x3A200); break;
        case kOpSetCtl: regs(0x3CFF0); break;
        case kOpSetResource: s.state.resources[b[0] / 8] = std::vector<uint32_t>(b + 1, b + n); break;
        case kOpSetSampler: s.state.samplers[b[0] / 3] = std::vector<uint32_t>(b + 1, b + n); break;
        case kOpCpDma:
          if ((b[1] >> 29 & 3) == 2) s.fills.push_back(Fill{b[2] | uint64_t{b[3] & 0xFF} << 32, b[0], b[4] & 0x1FFFFF});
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
  size_t count(uint32_t op) const {
    size_t c = 0;
    for (uint32_t o : opcodes) c += o == op;
    return c;
  }
};

// Register addresses from the StateRegisters companion (typed here from the document, not taken from the generated header).
constexpr uint32_t kCbColor0Base = 0x28C60, kCbColor0Pitch = 0x28C64, kCbColor0Info = 0x28C70, kCbColorStride = 0x3C;
constexpr uint32_t kDbZInfo = 0x28040, kDbZReadBase = 0x28048, kDbStencilReadBase = 0x2804C, kDbZWriteBase = 0x28050,
                   kDbDepthControl = 0x28800, kDbStencilRefMask = 0x28430;
constexpr uint32_t kSqPgmStartPs = 0x28840, kSqPgmStartVs = 0x2885C, kSqPgmExportsPs = 0x2884C;
constexpr uint32_t kAluConstCachePs0 = 0x28940, kAluConstCacheVs0 = 0x28980, kAluConstSizePs0 = 0x28140, kAluConstSizeVs0 = 0x28180;
constexpr uint32_t kPaClVportXscale0 = 0x2843C, kPaScVportZmin0 = 0x282D0, kPaScVportZmax0 = 0x282D4;
constexpr uint32_t kPaScVportScissor0Tl = 0x28250, kPaScVportScissor0Br = 0x28254;
constexpr uint32_t kPaSuScModeCntl = 0x28814, kPaClClipCntl = 0x28810, kPaClVteCntl = 0x28818;
constexpr uint32_t kCbTargetMask = 0x28238, kCbShaderMask = 0x2823C, kCbBlend0Control = 0x28780, kCbBlendRed = 0x28414;
constexpr uint32_t kVgtPrimitiveType = 0x8958, kSqVtxBaseVtxLoc = 0x3CFF0, kSqVtxStartInstLoc = 0x3CFF4;
constexpr uint32_t kVsResourceBase = 176, kVertexResource = 144;   // 11.6: the VS block; AmdEvergreenShaderBackend's IN[i] slots

struct Rig {
  explicit Rig(Family family, uint32_t stream_dwords = kGdStreamDwords, uint64_t upload = kGdUploadBytes)
      : cayman(family == Family::Cayman || family == Family::Aruba),
        gpu(chip_of(family), 0x0013),   // 8 banks, 8 pipes, 256-byte groups, 1 KiB rows (9.5)
        device(arena, gpu, stream_dwords, upload) {
    CHECK(device.initialize());
  }
  bool cayman;
  DmaArena arena;
  FakeEvergreenGdBackend gpu;
  AmdEvergreenGraphicsDevice device;

  Stream last() const { return Stream::parse(gpu.ibs.empty() ? std::vector<uint32_t>() : gpu.ibs.back()); }
  uint64_t address(const g::IBuffer* b) const { return device.memory_of(b) ? device.memory_of(b)->gpu_address : 0; }
  uint64_t address(const g::IImage* i) const { return device.memory_of(i) ? device.memory_of(i)->gpu_address : 0; }
  g::IBuffer* buffer(const std::vector<float>& values, uint32_t usage = g::kBufferVertex) {
    g::IBuffer* b = device.create_buffer(values.size() * 4, usage);
    CHECK(b != nullptr);
    if (b) CHECK(b->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(values.data()), values.size() * 4), true));
    return b;
  }
  template <class T>
  g::IBuffer* indices(const std::vector<T>& values) {
    g::IBuffer* b = device.create_buffer(values.size() * sizeof(T), g::kBufferIndex);
    CHECK(b != nullptr);
    if (b) CHECK(b->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(values.data()), values.size() * sizeof(T)), true));
    return b;
  }
  g::IImage* image(uint32_t w, uint32_t h, g::Format format = g::Format::B8G8R8A8Unorm,
                   uint32_t usage = g::kImageColorAttachment | g::kImagePresent, bool stencil = false) {
    g::ImageDesc d;
    d.extent = {w, h};
    d.format = format;
    d.usage = usage;
    d.stencil = stencil;
    return device.create_image(d);
  }
  g::IShaderModule* shader(g::ShaderStage stage, const char* tgsi) {
    g::ShaderModuleDesc d;
    d.stage = stage;
    d.tgsi = tgsi;
    g::IShaderModule* m = device.create_shader_module(d);
    if (!m) printf("  shader refused: %s\n", device.last_shader_message());
    return m;
  }
  bool submit(g::ICommandBuffer* c) {
    const bool ok = device.submit(c);
    if (!ok) printf("  submit: %s (line %u)\n", amd_evergreen_gd_failure_name(device.failure()), device.last_submit_failure());
    return ok;
  }
  std::vector<uint32_t> code_words(uint64_t address, uint64_t max_words = 4096) const {
    std::vector<uint32_t> out;
    for (uint64_t i = 0; i < max_words; ++i) {
      const uint32_t w = gpu.read32(address + 4 * i);
      if (w == 0xDEADBEEF) break;
      out.push_back(w);
    }
    return out;
  }
};

const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\n"
    "0: MOV OUT[0], IN[0]\n1: ADD OUT[1], IN[1], CONST[1]\n2: END\n";
const char* kFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0]\n0: MUL OUT[0], IN[0], CONST[0]\n1: END\n";
const char* kTexFs =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SAMP[2]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[2], 2D, FLOAT\n"
    "DCL TEMP[0]\n0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: TEX OUT[0], TEMP[0], SAMP[2], 2D\n2: END\n";

g::GraphicsPipelineDesc pipeline_desc(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc d;
  d.vertex_shader = vs;
  d.fragment_shader = fs;
  d.vertex_stride = 32;
  d.attribute_count = 2;
  d.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  d.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
  d.varying_count = 1;
  d.cull_mode = g::CullMode::None;
  return d;
}

struct Constants {
  float rows[2][4] = {{0.5f, 1.0f, 2.0f, 0.25f}, {0.125f, 0.25f, -0.5f, 1.0f}};
};

const std::vector<float> kTriangle = {
    -0.5f, -0.5f, 0.25f, 1, 0.1f, 0.2f, 0.3f, 0.4f,   // position, then the colour-ish attribute
    0.5f,  -0.5f, 0.5f,  1, 0.5f, 0.6f, 0.7f, 0.8f,
    0.0f,  0.5f,  0.75f, 1, 0.9f, 1.0f, 0.0f, 0.5f,
};

struct Frame {
  g::IImage* color = nullptr;
  g::IImage* depth = nullptr;
  g::IBuffer* vertices = nullptr;
  g::IPipeline* pipeline = nullptr;
  g::ICommandBuffer* commands = nullptr;
};

Frame make_frame(Rig& r, uint32_t w, uint32_t h, const g::GraphicsPipelineDesc& desc, const std::vector<float>& vertices,
                 g::Format format = g::Format::B8G8R8A8Unorm) {
  Frame f;
  f.color = r.image(w, h, format, g::kImageColorAttachment | g::kImagePresent | g::kImageSampled);
  f.depth = r.image(w, h, g::Format::D32Float, g::kImageDepthAttachment, true);
  f.vertices = r.buffer(vertices);
  f.pipeline = r.device.create_graphics_pipeline(desc);
  f.commands = r.device.create_command_buffer();
  CHECK(f.color && f.depth && f.vertices && f.pipeline && f.commands);
  return f;
}

void begin(const Frame& f, bool depth = true) {
  g::RenderPassBegin pass;
  pass.color = f.color;
  pass.depth = depth ? f.depth : nullptr;
  pass.clear_color_value = g::Vec4{0.25f, 0.5f, 0.75f, 1.0f};
  pass.clear_depth_value = 0.75f;
  pass.clear_stencil = true;
  pass.clear_stencil_value = 7;
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->bind_pipeline(f.pipeline);
  f.commands->bind_vertex_buffer(f.vertices, 0);
  Constants k;
  f.commands->push_constants(k.rows, sizeof(k.rows));
}

// The vertex program as uploaded, run on the shader-core model with the vertices read through the resources of the draw.
bool run_vertex(const Rig& r, const DrawRecord& d, uint32_t first_vertex, EvergreenShaderCore* core) {
  const std::vector<uint32_t> code = r.code_words(uint64_t{d.reg(kSqPgmStartVs)} << 8);
  core->vertex_buffers.assign(2, std::vector<Vec>(4));
  for (uint32_t a = 0; a < 2; ++a) {
    const std::vector<uint32_t> res = d.resource(kVsResourceBase + kVertexResource + a);
    if (res.size() != 8) return false;
    const uint64_t base = res[0] | uint64_t{res[2] & 0xFF} << 32;
    const uint32_t stride = res[2] >> 8 & 0x7FF;
    for (uint32_t v = 0; v < 4; ++v)
      for (uint32_t c = 0; c < 4; ++c) core->vertex_buffers[a][v].v[c] = r.gpu.read32(base + uint64_t{first_vertex + v} * stride + 4 * c);
  }
  const uint64_t constants = uint64_t{d.reg(kAluConstCacheVs0)} << 8;
  core->constants.assign(1, std::vector<Vec>(2));
  for (uint32_t n = 0; n < 2; ++n)
    for (uint32_t c = 0; c < 4; ++c) core->constants[0][n].v[c] = r.gpu.read32(constants + 16 * n + 4 * c);
  for (uint32_t l = 0; l < EvergreenShaderCore::kLanes; ++l) core->gpr0[l].v[0] = l;
  const bool ran = core->run(code);
  for (const std::string& n : core->notes) printf("  model: %s\n", n.c_str());
  return ran && core->problems == 0;
}

// --- Tests ---------------------------------------------------------------------------------------------------------------------

void test_conversions() {
  uint32_t code = 0, n = 0;
  CHECK(gd::vertex_format_code(g::VertexFormat::Float1, &code, &n) && code == 0x0E && n == 1);
  CHECK(gd::vertex_format_code(g::VertexFormat::Float2, &code, &n) && code == 0x1E && n == 2);
  CHECK(gd::vertex_format_code(g::VertexFormat::Float3, &code, &n) && code == 0x30 && n == 3);
  CHECK(gd::vertex_format_code(g::VertexFormat::Float4, &code, &n) && code == 0x23 && n == 4);
  CHECK(!gd::vertex_format_code(static_cast<g::VertexFormat>(static_cast<uint32_t>(g::VertexFormat::Float4) + 1), &code, &n));
  // Blend factor codes (StateRegisters companion: BLEND_ZERO 0, ONE 1, SRC_COLOR 2, ..., CONST_COLOR 13, ONE_MINUS_CONST_COLOR 14,
  // CONST_ALPHA 19? no: the companion's numbering is checked against the generated names only through their values here).
  CHECK(gd::blend_factor_code(g::BlendFactor::Zero, false, &code) && code == 0);
  CHECK(gd::blend_factor_code(g::BlendFactor::One, false, &code) && code == 1);
  CHECK(gd::blend_factor_code(g::BlendFactor::SrcAlpha, false, &code) && code == 4);
  CHECK(gd::blend_factor_code(g::BlendFactor::InvSrcAlpha, false, &code) && code == 5);
  uint32_t colour = 0, alpha = 0;
  CHECK(gd::blend_factor_code(g::BlendFactor::ConstantColor, false, &colour) && gd::blend_factor_code(g::BlendFactor::ConstantColor, true, &alpha));
  CHECK(colour != alpha);   // CONST_COLOR for colour, CONST_ALPHA for alpha
  CHECK(!gd::blend_factor_code(g::BlendFactor::Src1Color, false, &code));
  CHECK(gd::blend_op_code(g::BlendOp::Add) == 0 && gd::blend_op_code(g::BlendOp::Subtract) == 1 && gd::blend_op_code(g::BlendOp::Min) == 2 &&
        gd::blend_op_code(g::BlendOp::Max) == 3 && gd::blend_op_code(g::BlendOp::ReverseSubtract) == 4);
  CHECK(gd::compare_code(g::CompareOp::Never) == 0 && gd::compare_code(g::CompareOp::Less) == 1 && gd::compare_code(g::CompareOp::Always) == 7);
  CHECK(gd::stencil_op_code(g::StencilOp::Replace) == 2 && gd::stencil_op_code(g::StencilOp::IncrementWrap) == 6 &&
        gd::stencil_op_code(g::StencilOp::DecrementWrap) == 7);
  CHECK(gd::address_mode_code(g::AddressMode::Repeat) == 0 && gd::address_mode_code(g::AddressMode::MirrorRepeat) == 1 &&
        gd::address_mode_code(g::AddressMode::ClampToEdge) == 2 && gd::address_mode_code(g::AddressMode::MirrorOnce) == 3 &&
        gd::address_mode_code(g::AddressMode::ClampToBorder) == 6);
  // Colours: clamped, rounded to nearest, in the memory order of the format.
  const uint32_t rgba[4] = {fb(1.0f), fb(0.5f), fb(-3.0f), fb(2.0f)};
  CHECK(gd::pack_color(g::Format::B8G8R8A8Unorm, rgba) == 0xFFFF8000u);   // bytes B=0, G=0x80, R=0xFF, A=0xFF
  CHECK(gd::pack_color(g::Format::R8G8B8A8Unorm, rgba) == 0xFF0080FFu);
  const uint32_t nan[4] = {0x7FC00000u, fb(0.25f), fb(0.75f), fb(0.0f)};
  CHECK(gd::pack_color(g::Format::R8G8B8A8Unorm, nan) == 0x00BF4000u);
  // Viewport: Vulkan's mapping.
  const uint32_t vp[6] = {fb(10.f), fb(20.f), fb(64.f), fb(32.f), fb(0.25f), fb(0.75f)};
  uint32_t t[6];
  gd::viewport_transform(vp, t);
  CHECK(bf(t[0]) == 32.f && bf(t[1]) == 42.f && bf(t[2]) == 16.f && bf(t[3]) == 36.f && bf(t[4]) == 0.5f && bf(t[5]) == 0.25f);
  // Sampler LODs in 1/256.
  CHECK(gd::lod_fixed(fb(1.5f), 0, 3840) == 384 && gd::lod_fixed(fb(1000.f), 0, 3840) == 3840 && gd::lod_fixed(fb(-2.f), -4096, 4096) == -512 &&
        gd::lod_fixed(0x7FC00000u, 0, 3840) == 0);
  g::SamplerDesc s;
  s.filter = g::Filter::Linear;
  s.address_u = g::AddressMode::ClampToBorder;
  s.border = g::BorderColor::OpaqueWhite;
  s.mip_filter = g::MipFilter::Linear;
  const shader_state::SamplerState state = gd::sampler_state(s);
  CHECK(state.clamp_x == 6 && state.clamp_y == 0 && state.min_filter == 1 && state.mag_filter == 1 && state.mip_filter == 2 &&
        state.border_type == shader_state::kBorderOpaqueWhite && state.max_lod == 3840);
}

void test_resources(Family family) {
  Rig r(family);
  const g::DeviceInfo info = r.device.info();
  CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu);
  CHECK((info.features & g::kFeatureBlendState) && (info.features & g::kFeatureLines) && (info.features & g::kFeatureMultipleTargets));
  CHECK(!(info.features & g::kFeatureInstancing) && !(info.features & g::kFeatureCompute) && !(info.features & g::kFeatureMultisample));
  CHECK(info.limits.stencil && info.blend_constant && info.limits.texture_units == 16 && info.limits.color_targets == 8);
  CHECK(info.max_push_constant_bytes == 1024);
  // Images: linear colour images (pitch a multiple of 64 pixels at 4 bytes: 9.5 linear aligned), tiled depth with a stencil plane.
  g::IImage* c = r.image(100, 30);
  CHECK(c != nullptr);
  const surface::SurfaceLayout* layout = r.device.layout_of(c);
  CHECK(layout && layout->mode == surface::ArrayMode::LinearAligned && layout->level[0].nblk_x % 64 == 0 && layout->level[0].nblk_x >= 100);
  g::IImage* d = r.image(100, 30, g::Format::D32Float, g::kImageDepthAttachment, true);
  CHECK(d != nullptr);
  const surface::SurfaceLayout* dl = r.device.layout_of(d);
  CHECK(dl && dl->mode == surface::ArrayMode::Tiled1D && dl->has_stencil && dl->stencil_offset >= dl->bytes);
  // Pixels go through the CPU view in both formats (row 0 at the top).
  std::vector<uint32_t> px(100 * 30);
  for (uint32_t i = 0; i < px.size(); ++i) px[i] = 0xFF000000u | i * 2654435761u >> 8;
  CHECK(c->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  std::vector<uint32_t> back(px.size());
  CHECK(c->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == px);
  CHECK(r.gpu.read32(r.address(c) + layout->level[0].nblk_x * 4) == px[100]);   // row 1 starts at the pitch
  g::IImage* rgba = r.image(4, 4, g::Format::R8G8B8A8Unorm);
  std::vector<uint32_t> one(16, 0x80112233u);
  CHECK(rgba && rgba->write_pixels(ArrayView<const uint32_t>(one.data(), one.size())));
  CHECK(r.gpu.read32(r.address(rgba)) == 0x80332211u);   // R in byte 0
  CHECK(!c->read_pixels(ArrayView<uint32_t>(back.data(), 10)));
  CHECK(!d->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  // Refusals.
  g::ImageDesc bad;
  bad.extent = {16, 16};
  bad.format = g::Format::B8G8R8A8Unorm;
  bad.usage = g::kImageColorAttachment;
  bad.mip_levels = 2;
  CHECK(r.device.create_image(bad) == nullptr);
  bad.mip_levels = 1;
  bad.samples = 4;
  CHECK(r.device.create_image(bad) == nullptr);
  bad.samples = 1;
  bad.format = g::Format::R16G16B16A16Float;
  CHECK(r.device.create_image(bad) == nullptr);
  bad.format = g::Format::D32Float;
  bad.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(r.device.create_image(bad) == nullptr);
  bad.extent = {0, 16};
  bad.usage = g::kImageDepthAttachment;
  CHECK(r.device.create_image(bad) == nullptr);
  bad.extent = {surface::kMaxDimension + 1, 16};
  CHECK(r.device.create_image(bad) == nullptr);
  CHECK(r.device.create_buffer(0, g::kBufferVertex) == nullptr);
  CHECK(r.device.create_buffer(64, g::kBufferStorage) == nullptr);
  // Buffers map in place.
  g::IBuffer* b = r.device.create_buffer(64, g::kBufferVertex | g::kBufferIndex);
  CHECK(b && b->size() == 64 && b->map().size() == 64);
  // Allocation failure leaves nothing behind.
  const int live = r.gpu.live;
  r.gpu.fail_allocations = 1;
  CHECK(r.image(8, 8) == nullptr && r.device.create_buffer(16, g::kBufferVertex) != nullptr);
  CHECK(r.gpu.live == live + 1);
  // Shaders.
  CHECK(r.shader(g::ShaderStage::Fragment, "FRAG\nDCL OUT[0], COLOR\n0: BOGUS OUT[0]\n1: END\n") == nullptr);
  g::ShaderModuleDesc compute;
  compute.stage = g::ShaderStage::Compute;
  compute.tgsi = "COMP\n0: END\n";
  CHECK(r.device.create_shader_module(compute) == nullptr);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  CHECK(vs && fs);
  // Pipelines: the code in one block, the PS at a 256-byte boundary.
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs);
  g::IPipeline* p = r.device.create_graphics_pipeline(desc);
  CHECK(p != nullptr && r.device.code_of(p) != nullptr && p->constant_bytes() == 32);
  g::GraphicsPipelineDesc wrong = desc;
  wrong.attribute_count = 1;   // IN[1] without an attribute
  CHECK(r.device.create_graphics_pipeline(wrong) == nullptr);
  wrong = desc;
  wrong.attributes[1].per_instance = true;
  CHECK(r.device.create_graphics_pipeline(wrong) == nullptr);
  wrong = desc;
  wrong.vertex_stride = 4096;
  CHECK(r.device.create_graphics_pipeline(wrong) == nullptr);
  wrong = desc;
  wrong.attributes[1].format = g::VertexFormat::Unorm8x4;
  CHECK(r.device.create_graphics_pipeline(wrong) == nullptr);
  wrong = desc;
  wrong.blend.custom = wrong.blend.enable = true;
  wrong.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(r.device.create_graphics_pipeline(wrong) == nullptr);
  wrong = desc;
  wrong.vertex_shader = fs;
  CHECK(r.device.create_graphics_pipeline(wrong) == nullptr);
  wrong = desc;
  wrong.multisample = true;
  CHECK(r.device.create_graphics_pipeline(wrong) == nullptr);
  r.device.destroy_pipeline(p);
  r.device.destroy_image(c);
  r.device.destroy_image(d);
  r.device.destroy_buffer(b);
  CHECK(r.gpu.bad_releases == 0);
}

void test_frame(Family family) {
  Rig r(family);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs);
  desc.depth_test = desc.depth_write = true;
  desc.depth_compare = g::CompareOp::Less;
  desc.stencil.enable = true;
  desc.stencil.compare = g::CompareOp::Equal;
  desc.stencil.pass_op = g::StencilOp::Replace;
  desc.stencil.reference = 7;
  desc.stencil.compare_mask = 0x0F;
  desc.stencil.write_mask = 0xF0;
  desc.cull_mode = g::CullMode::Back;
  desc.front_face = g::FrontFace::Clockwise;
  Frame f = make_frame(r, 64, 32, desc, kTriangle);
  begin(f);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(f.commands->end());
  CHECK(r.submit(f.commands));
  CHECK(r.gpu.ibs.size() == 1 && r.device.batches() == 1 && r.device.submits() == 1);
  const Stream s = r.last();
  CHECK(s.ok && s.draws.size() == 1);
  if (s.draws.size() != 1) return;
  const DrawRecord& d = s.draws[0];
  // Clears: CP_DMA fills of the whole colour surface, the depth miptree and the stencil plane, carried out by the fake.
  const surface::SurfaceLayout* cl = r.device.layout_of(f.color);
  const surface::SurfaceLayout* dl = r.device.layout_of(f.depth);
  CHECK(s.fills.size() == 3 && r.gpu.fills == 3 && r.gpu.bad_fills == 0);
  if (s.fills.size() == 3) {
    CHECK(s.fills[0].dst == r.address(f.color) && s.fills[0].bytes == cl->bytes && s.fills[0].value == 0xFF4080BFu);
    CHECK(s.fills[1].dst == r.address(f.depth) && s.fills[1].bytes == dl->bytes && s.fills[1].value == fb(0.75f));
    CHECK(s.fills[2].dst == r.address(f.depth) + dl->stencil_offset && s.fills[2].value == 0x07070707u);
  }
  std::vector<uint32_t> px(64 * 32);
  CHECK(f.color->read_pixels(ArrayView<uint32_t>(px.data(), px.size())) && px[0] == 0xFF4080BFu && px[64 * 32 - 1] == 0xFF4080BFu);
  // The targets (11.2, 11.3).
  CHECK(d.reg(kCbColor0Base) == r.address(f.color) >> 8);
  CHECK((d.reg(kCbColor0Info) >> 2 & 0x3F) == 0x1A && (d.reg(kCbColor0Info) >> 15 & 3) == 1);   // COLOR_8_8_8_8, SWAP_ALT
  CHECK((d.reg(kCbColor0Pitch) & 0x7FF) == cl->level[0].nblk_x / 8 - 1);
  CHECK((d.reg(kCbColor0Info + kCbColorStride) >> 2 & 0x3F) == 0);   // target 1 unused: COLOR_INVALID
  CHECK(d.reg(kDbZReadBase) == r.address(f.depth) >> 8 && d.reg(kDbZWriteBase) == r.address(f.depth) >> 8);
  CHECK(d.reg(kDbStencilReadBase) == (r.address(f.depth) + dl->stencil_offset) >> 8);
  CHECK((d.reg(kDbZInfo) & 3) == 3);   // Z_32_FLOAT
  // Depth and stencil (11.3): Z enable, write, LESS; stencil EQUAL, pass REPLACE; ref/mask/writemask.
  const uint32_t dc = d.reg(kDbDepthControl);
  CHECK((dc & 1) == 1 && (dc >> 1 & 1) == 1 && (dc >> 2 & 1) == 1 && (dc >> 4 & 7) == 1 && (dc >> 8 & 7) == 2 && (dc >> 14 & 7) == 2);
  CHECK(d.reg(kDbStencilRefMask) == (7u | 0x0Fu << 8 | 0xF0u << 16));
  // Programs and constants (11.6).
  const AmdEvergreenGdMemory* code = r.device.code_of(f.pipeline);
  CHECK(code && d.reg(kSqPgmStartVs) == code->gpu_address >> 8 && (d.reg(kSqPgmStartPs) << 8) > code->gpu_address);
  CHECK((d.reg(kSqPgmExportsPs) >> 1 & 0xF) == 1);
  CHECK(d.reg(kAluConstCacheVs0) == d.reg(kAluConstCachePs0) && d.reg(kAluConstSizeVs0) == d.reg(kAluConstSizePs0) &&
        d.reg(kAluConstSizeVs0) == 1);   // 32 bytes in 256-byte units (16 constants)
  const uint64_t k = uint64_t{d.reg(kAluConstCacheVs0)} << 8;
  CHECK(near(r.gpu.readf(k), 0.5f) && near(r.gpu.readf(k + 16), 0.125f) && near(r.gpu.readf(k + 28), 1.0f));
  // Vertex resources at the buffer (11.7): base = buffer + attribute offset, stride 32, FMT_32_32_32_32_FLOAT, TYPE valid buffer.
  const std::vector<uint32_t> r0 = d.resource(kVsResourceBase + kVertexResource), r1 = d.resource(kVsResourceBase + kVertexResource + 1);
  CHECK(r0.size() == 8 && r1.size() == 8);
  if (r0.size() == 8 && r1.size() == 8) {
    CHECK(r0[0] == static_cast<uint32_t>(r.address(f.vertices)) && r1[0] == static_cast<uint32_t>(r.address(f.vertices) + 16));
    CHECK((r0[2] >> 8 & 0x7FF) == 32 && (r0[2] >> 20 & 0x3F) == 0x23 && (r0[7] >> 30) == 3);
    CHECK(r0[1] == kTriangle.size() * 4 - 1 && r1[1] == kTriangle.size() * 4 - 16 - 1);
  }
  // The rasterizer (11.5): viewport of the whole target, depth 0..1, back faces culled with clockwise front faces, Vulkan clip space.
  CHECK(bf(d.reg(kPaClVportXscale0)) == 32.f && bf(d.reg(kPaClVportXscale0 + 4)) == 32.f && bf(d.reg(kPaClVportXscale0 + 8)) == 16.f &&
        bf(d.reg(kPaClVportXscale0 + 12)) == 16.f && bf(d.reg(kPaClVportXscale0 + 16)) == 1.f && bf(d.reg(kPaClVportXscale0 + 20)) == 0.f);
  CHECK(bf(d.reg(kPaScVportZmin0)) == 0.f && bf(d.reg(kPaScVportZmax0)) == 1.f);
  CHECK(d.reg(kPaScVportScissor0Tl) == 0 && d.reg(kPaScVportScissor0Br) == (64u | 32u << 16));
  CHECK((d.reg(kPaSuScModeCntl) & 7) == (2u | 4u));   // CULL_BACK, FACE = clockwise
  CHECK((d.reg(kPaClClipCntl) >> 19 & 1) == 1 && (d.reg(kPaClVteCntl) & 0x43F) == 0x43F);
  CHECK(d.reg(kCbTargetMask) == 0xF && (d.reg(kCbShaderMask) & 0xF) == 0xF);
  // The draw.
  CHECK(!d.indexed && d.count == 3 && d.initiator == 2 && d.instances == 1 && d.reg(kVgtPrimitiveType) == 4 && d.reg(kSqVtxBaseVtxLoc) == 0 &&
        d.reg(kSqVtxStartInstLoc) == 0);
  // The programs on the model: OUT[0] = IN[0], OUT[1] = IN[1] + CONST[1]; the pixel colour = the interpolated IN[0] * CONST[0].
  EvergreenShaderCore vcore(r.cayman);
  CHECK(run_vertex(r, d, 0, &vcore));
  const EvergreenShaderCore::Export* pos = vcore.find_export(1, 60);
  const EvergreenShaderCore::Export* param = vcore.find_export(2, 0);
  CHECK(pos && param);
  if (pos && param) {
    const Constants kc;
    for (uint32_t v = 0; v < 3; ++v) {
      for (uint32_t c = 0; c < 4; ++c) {
        CHECK(near(bf(pos->lane[v].v[c]), kTriangle[v * 8 + c]));
        CHECK(near(bf(param->lane[v].v[c]), kTriangle[v * 8 + 4 + c] + kc.rows[1][c]));
      }
    }
    EvergreenShaderCore pcore(r.cayman);
    const uint64_t pk = uint64_t{d.reg(kAluConstCachePs0)} << 8;
    pcore.constants.assign(1, std::vector<Vec>(1));
    for (uint32_t c = 0; c < 4; ++c) pcore.constants[0][0].v[c] = r.gpu.read32(pk + 4 * c);
    for (uint32_t v = 0; v < 3; ++v) pcore.params[v] = {param->lane[v]};
    static const float ij[4][2] = {{0.f, 0.f}, {1.f, 0.f}, {0.f, 1.f}, {0.25f, 0.5f}};
    for (uint32_t l = 0; l < 4; ++l) pcore.gpr0[l] = EvergreenShaderCore::fvec(ij[l][0], ij[l][1], 0, 0);
    CHECK(pcore.run(r.code_words(uint64_t{d.reg(kSqPgmStartPs)} << 8)) && pcore.problems == 0);
    const EvergreenShaderCore::Export* colour = pcore.find_export(0, 0);
    CHECK(colour != nullptr);
    if (colour) {
      for (uint32_t c = 0; c < 4; ++c) {
        const float at0 = bf(param->lane[0].v[c]), at1 = bf(param->lane[1].v[c]);
        CHECK(near(bf(colour->lane[0].v[c]), at0 * kc.rows[0][c]));
        CHECK(near(bf(colour->lane[1].v[c]), at1 * kc.rows[0][c]));
      }
    }
  }
  // Present: no display yet (H5), then a display that receives the pixels.
  CHECK(!r.device.present(f.color) && r.device.failure() == AmdEvergreenGdFailure::Unsupported);
  FakeEvergreenDisplay display(32, 16);
  r.gpu.display_ = &display;
  CHECK(r.device.present(f.color) && display.presents == 1 && display.blits == 16 && display.pixels[0] == 0xFF4080BFu);
  CHECK(!r.device.present(f.depth));
}

void test_draw_variants(Family family) {
  Rig r(family);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs);
  desc.blend.custom = desc.blend.enable = true;
  desc.blend.src_color = g::BlendFactor::ConstantColor;
  desc.blend.dst_color = g::BlendFactor::InvSrcAlpha;
  desc.blend.color_op = g::BlendOp::ReverseSubtract;
  desc.blend.src_alpha = g::BlendFactor::One;
  desc.blend.dst_alpha = g::BlendFactor::Zero;
  desc.blend.write_mask = 0x5;
  desc.blend.constant[0] = 0.5f;
  desc.blend.constant[3] = 0.25f;
  std::vector<float> many;
  for (int rep = 0; rep < 3; ++rep) many.insert(many.end(), kTriangle.begin(), kTriangle.end());
  Frame f = make_frame(r, 40, 24, desc, many, g::Format::R8G8B8A8Unorm);
  g::IBuffer* ib16 = r.indices<uint16_t>({0, 1, 2, 2, 1, 0});
  g::IBuffer* ib32 = r.indices<uint32_t>({0, 1, 2, 3, 4, 5});
  begin(f, false);
  g::Viewport vp;
  vp.x = 4, vp.y = 2, vp.width = 16, vp.height = 8, vp.min_depth = 0.25f, vp.max_depth = 0.5f;
  f.commands->set_viewport(vp);
  f.commands->set_scissor(g::Rect2D{-5, 3, 30, 100});
  f.commands->set_primitive_topology(g::PrimitiveTopology::LineList);
  f.commands->draw(2, 3, 4, 1);
  f.commands->set_primitive_topology(g::PrimitiveTopology::PointList);
  f.commands->bind_index_buffer(ib16, g::IndexType::Uint16, 2);
  f.commands->draw_indexed(4, 1, 3, 2, 0);
  f.commands->set_primitive_topology(g::PrimitiveTopology::TriangleList);
  f.commands->bind_index_buffer(ib32, g::IndexType::Uint32, 0);
  f.commands->draw_indexed(3, 3, 0);
  f.commands->draw(0, 0);   // nothing
  f.commands->end_render_pass();
  CHECK(r.submit(f.commands));
  const Stream s = r.last();
  CHECK(s.ok && s.draws.size() == 3 && s.fills.size() == 1);   // the colour clear only (no depth target)
  if (s.draws.size() != 3) return;
  const DrawRecord& a = s.draws[0];
  CHECK(a.reg(kVgtPrimitiveType) == 2 && a.count == 3 - 1 && a.instances == 4 && a.reg(kSqVtxBaseVtxLoc) == 3 && a.reg(kSqVtxStartInstLoc) == 1);
  CHECK((a.reg(kCbColor0Info) >> 15 & 3) == 0);   // R8G8B8A8: SWAP_STD
  CHECK(bf(a.reg(kPaClVportXscale0)) == 8.f && bf(a.reg(kPaClVportXscale0 + 4)) == 12.f && bf(a.reg(kPaClVportXscale0 + 8)) == 4.f &&
        bf(a.reg(kPaClVportXscale0 + 12)) == 6.f && bf(a.reg(kPaClVportXscale0 + 16)) == 0.25f && bf(a.reg(kPaClVportXscale0 + 20)) == 0.25f);
  CHECK(bf(a.reg(kPaScVportZmin0)) == 0.25f && bf(a.reg(kPaScVportZmax0)) == 0.5f);
  CHECK(a.reg(kPaScVportScissor0Tl) == (0u | 3u << 16) && a.reg(kPaScVportScissor0Br) == (25u | 24u << 16));   // clipped to the target
  CHECK(a.reg(kCbTargetMask) == 0x5);
  const uint32_t blend = a.reg(kCbBlend0Control);
  CHECK((blend & 0x1F) == 13 && (blend >> 5 & 7) == 4 && (blend >> 8 & 0x1F) == 5 && (blend >> 29 & 1) == 1 && (blend >> 30 & 1) == 1);
  CHECK(bf(a.reg(kCbBlendRed)) == 0.5f && bf(a.reg(kCbBlendRed + 12)) == 0.25f);
  CHECK((a.reg(kDbDepthControl) & 7) == 0);   // no depth target: no test
  // The vertex program reads vertex 3 onwards (base vertex 3): its first lane sees the second triangle's first vertex.
  EvergreenShaderCore core(r.cayman);
  CHECK(run_vertex(r, a, a.reg(kSqVtxBaseVtxLoc), &core));
  const EvergreenShaderCore::Export* pos = core.find_export(1, 60);
  CHECK(pos && near(bf(pos->lane[0].v[0]), many[24]));
  const DrawRecord& b = s.draws[1];
  CHECK(b.indexed && b.reg(kVgtPrimitiveType) == 1 && b.index_type == 0 && b.index_address == r.address(ib16) + 2 + 2 && b.count == 4 &&
        b.instances == 2 && b.reg(kSqVtxBaseVtxLoc) == 3 && b.initiator == 0);
  const DrawRecord& c = s.draws[2];
  CHECK(c.indexed && c.reg(kVgtPrimitiveType) == 4 && c.index_type == 1 && c.index_address == r.address(ib32) + 12 && c.count == 3);
  // Out of range: an index range past the buffer.
  f.commands->begin();
  begin(f, false);
  f.commands->bind_index_buffer(ib16, g::IndexType::Uint16, 0);
  f.commands->draw_indexed(7, 0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::StateRefused);
}

void test_textures(Family family) {
  Rig r(family);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kTexFs);
  CHECK(vs && fs);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs);
  desc.texture_count = 3;
  Frame f = make_frame(r, 16, 16, desc, kTriangle);
  g::IImage* t0 = r.image(8, 4, g::Format::B8G8R8A8Unorm, g::kImageSampled);
  g::IImage* t2 = r.image(4, 4, g::Format::R8G8B8A8Unorm, g::kImageSampled);
  CHECK(t0 && t2);
  g::SamplerDesc s0;
  s0.filter = g::Filter::Linear;
  s0.address_u = g::AddressMode::MirrorRepeat;
  g::SamplerDesc s2;
  s2.address_v = g::AddressMode::ClampToBorder;
  s2.border = g::BorderColor::OpaqueBlack;
  begin(f);
  f.commands->bind_texture(0, t0, s0);
  f.commands->bind_texture(2, t2, s2);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(r.submit(f.commands));
  const Stream s = r.last();
  CHECK(s.draws.size() == 1);
  if (s.draws.size() != 1) return;
  const DrawRecord& d = s.draws[0];
  // PS resources 0 and 2 (11.6: the PS block starts at slot 0), samplers 0 and 2.
  const std::vector<uint32_t> r0 = d.resource(0), r2 = d.resource(2);
  CHECK(r0.size() == 8 && r2.size() == 8 && d.resource(1).empty());
  if (r0.size() == 8 && r2.size() == 8) {
    CHECK(r0[2] == r.address(t0) >> 8 && r2[2] == r.address(t2) >> 8);
    CHECK((r0[0] >> 18 & 0x3FFF) + 1 == 8 && (r0[1] & 0x3FFF) + 1 == 4);   // TEX_WIDTH, TEX_HEIGHT
    CHECK((r0[4] >> 16 & 7) == 2 && (r0[4] >> 22 & 7) == 0);   // B8G8R8A8: DST_SEL_X = Z, DST_SEL_Z = X
    CHECK((r2[4] >> 16 & 7) == 0 && (r2[4] >> 22 & 7) == 2);
    CHECK((r0[7] & 0x3F) == 0x1A && (r0[7] >> 30) == 2);   // FMT_8_8_8_8, TYPE valid texture
  }
  const std::vector<uint32_t> s0w = d.sampler(0), s2w = d.sampler(2);
  CHECK(s0w.size() == 3 && s2w.size() == 3);
  if (s0w.size() == 3 && s2w.size() == 3) {
    CHECK((s0w[0] & 7) == 1 && (s0w[0] >> 9 & 3) == 1 && (s0w[0] >> 11 & 3) == 1);   // MIRROR, bilinear
    CHECK((s2w[0] >> 3 & 7) == 6 && (s2w[0] >> 20 & 3) == 1 && (s2w[0] >> 9 & 3) == 0);   // CLAMP_BORDER, opaque black, point
  }
  // A unit the program samples without an image, and a texture that is not sampled.
  f.commands->begin();
  begin(f);
  f.commands->bind_texture(0, t0, s0);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::TextureRefused);
  begin(f);
  f.commands->bind_texture(0, f.depth, s0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::TextureRefused);
}

void test_multiple_targets(Family family) {
  Rig r(family);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment,
                                  "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\n"
                                  "0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[0]\n2: END\n");
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs);
  desc.color_target_count = 2;
  desc.independent_blend = true;
  desc.target_blend[0].custom = true;
  desc.target_blend[0].write_mask = 0x8;
  Frame f = make_frame(r, 16, 8, desc, kTriangle);
  g::IImage* second = r.image(16, 8, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::IImage* small = r.image(8, 8, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::IImage* other = r.image(16, 8, g::Format::R8G8B8A8Unorm, g::kImageColorAttachment);
  g::RenderPassBegin pass;
  pass.color = f.color;
  pass.extra_colors[0] = second;
  pass.color_target_count = 2;
  pass.clear_color = false;
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->bind_pipeline(f.pipeline);
  f.commands->bind_vertex_buffer(f.vertices, 0);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(r.submit(f.commands));
  const Stream s = r.last();
  CHECK(s.draws.size() == 1 && s.fills.empty());
  if (s.draws.size() == 1) {
    const DrawRecord& d = s.draws[0];
    CHECK(d.reg(kCbColor0Base + kCbColorStride) == r.address(second) >> 8);
    CHECK(d.reg(kCbTargetMask) == (0xFu | 0x8u << 4));
    CHECK((d.reg(kSqPgmExportsPs) >> 1 & 0xF) == 2);
  }
  // Targets of different sizes or formats, and a pipeline with more outputs than the pass has targets.
  for (g::IImage* bad : {small, other}) {
    pass.extra_colors[0] = bad;
    f.commands->begin();
    f.commands->begin_render_pass(pass);
    f.commands->end_render_pass();
    CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::BadPass);
  }
  pass.color_target_count = 1;
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->bind_pipeline(f.pipeline);
  f.commands->bind_vertex_buffer(f.vertices, 0);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::BadDraw);
}

// A small IB: the device sends what it has when the reserve does not fit, and each IB starts with the start state and the pass's
// targets again; every IB passes the register check and the clears are not repeated.
void test_mid_submit_flush(Family family) {
  Rig r(family, kGdDrawReserve * 2 + 2048, 8192);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  Frame f = make_frame(r, 32, 32, pipeline_desc(vs, fs), kTriangle);
  begin(f);
  for (int i = 0; i < 60; ++i) {
    Constants k;
    k.rows[0][0] = float(i);
    f.commands->push_constants(k.rows, sizeof(k.rows));
    f.commands->draw(3, 0);
  }
  f.commands->end_render_pass();
  CHECK(r.submit(f.commands));
  CHECK(r.device.batches() > 1 && r.gpu.ibs.size() == r.device.batches());
  size_t draws = 0, fills = 0;
  for (const std::vector<uint32_t>& ib : r.gpu.ibs) {
    const Stream s = Stream::parse(ib);
    CHECK(s.ok);
    draws += s.draws.size();
    fills += s.fills.size();
    if (!s.draws.empty()) CHECK(s.draws[0].reg(kCbColor0Base) == r.address(f.color) >> 8 && s.draws[0].reg(kDbZReadBase) == r.address(f.depth) >> 8);
    // Each draw reads its own constants: the upload area is reused only after the IB that read it finished.
    for (size_t i = 0; i + 1 < s.draws.size(); ++i) CHECK(s.draws[i].reg(kAluConstCacheVs0) != s.draws[i + 1].reg(kAluConstCacheVs0));
  }
  CHECK(draws == 60 && fills == 3);
}

void test_failures(Family family) {
  Rig r(family);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  Frame f = make_frame(r, 16, 16, pipeline_desc(vs, fs), kTriangle);
  // A draw outside a pass, without a pipeline, without the vertex buffer.
  f.commands->begin();
  f.commands->bind_pipeline(f.pipeline);
  f.commands->draw(3, 0);
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::BadDraw);
  g::RenderPassBegin pass;
  pass.color = f.color;
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::BadDraw);
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->bind_pipeline(f.pipeline);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::BadDraw);
  // A pass that is not ended, a pass without targets, a depth image as colour.
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::BadPass);
  g::RenderPassBegin none;
  none.color = nullptr;
  f.commands->begin();
  f.commands->begin_render_pass(none);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::BadPass);
  g::RenderPassBegin wrong;
  wrong.color = f.depth;
  f.commands->begin();
  f.commands->begin_render_pass(wrong);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::BadPass);
  // A command the device does not offer.
  f.commands->begin();
  f.commands->dispatch(1, 1, 1);
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::Unsupported);
  f.commands->begin();
  f.commands->set_primitive_topology(g::PrimitiveTopology::PatchList);
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::Unsupported);
  // A viewport that is not a whole pixel box in range.
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->bind_pipeline(f.pipeline);
  f.commands->bind_vertex_buffer(f.vertices, 0);
  g::Viewport vp;
  vp.width = 0;
  vp.height = 16;
  f.commands->set_viewport(vp);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::StateRefused);
  // Not one of this device's command buffers; the GPU stopped; the GPU failed.
  Rig other(family);
  g::ICommandBuffer* foreign = other.device.create_command_buffer();
  foreign->begin();
  CHECK(!r.device.submit(foreign) && r.device.failure() == AmdEvergreenGdFailure::NotRecorded);
  CHECK(!r.device.submit(nullptr) && r.device.failure() == AmdEvergreenGdFailure::NotRecorded);
  begin(f);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  r.gpu.run = false;
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::NotRunning);
  r.gpu.run = true;
  r.gpu.execute_ok = false;
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdEvergreenGdFailure::GpuFailed);
  r.gpu.execute_ok = true;
  CHECK(r.submit(f.commands));   // the device recovers
  // A device whose IB or upload area cannot be allocated is not ready, keeps nothing and refuses everything.
  for (int succeed = 0; succeed <= 1; ++succeed) {
    DmaArena arena;
    FakeEvergreenGdBackend gpu(chip_of(family), 0x0013);
    gpu.allow_allocations = succeed;
    AmdEvergreenGraphicsDevice device(arena, gpu);
    CHECK(!device.initialize() && !device.ready() && gpu.live == 0);
    gpu.allow_allocations = -1;
    CHECK(device.create_buffer(16, g::kBufferVertex) == nullptr && device.create_image(g::ImageDesc{}) == nullptr);
    CHECK(device.initialize() && device.ready());   // and works once memory is there
  }
  {
    DmaArena arena;
    FakeEvergreenGdBackend gpu(chip_of(family), 0xFFFF);   // a tiling the decoder refuses
    AmdEvergreenGraphicsDevice device(arena, gpu);
    CHECK(!device.initialize() && gpu.live == 0);
  }
  // Destroying everything gives every block back.
  r.device.destroy_command_buffer(f.commands);
  r.device.destroy_pipeline(f.pipeline);
  r.device.destroy_image(f.color);
  r.device.destroy_image(f.depth);
  r.device.destroy_buffer(f.vertices);
  r.device.destroy_shader_module(vs);
  r.device.destroy_shader_module(fs);
  CHECK(r.gpu.live == 2 && r.gpu.bad_releases == 0);   // the IB and the upload area
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_conversions();
  const Family families[] = {Family::Cypress, Family::Cedar, Family::Barts, Family::Cayman, Family::Aruba};
  for (const Family family : families) {
    printf("family %u\n", static_cast<unsigned>(family));
    test_resources(family);
    test_frame(family);
    test_draw_variants(family);
    test_textures(family);
    test_multiple_targets(family);
    test_mid_submit_flush(family);
    test_failures(family);
  }
  if (g_failed) {
    printf("AmdEvergreenGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenGraphicsDeviceTest: all passed\n");
  return 0;
}
