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

// Host test of the A7xx 3D device (AdrenoA7xxGraphicsDevice) on the CP/RB model of FakeAdrenoA7xxStream.hpp, whose queue runs each job's main
// buffer and the draw buffer it calls in every bin and carries out the loads, clears and stores in a GMEM array: the device information (every
// feature bit checked by a pass below), resources and their refusals, the pixel round trip of both colour formats (tiled, linear, mip levels,
// the component order in memory), shader modules and pipelines and their refusals, a cleared pass over several bins, a pass that loads, several
// colour targets with independent blending, depth and stencil (the S8 plane), draws with vertex buffers, instancing, push constants, textures,
// lines and points and indexed draws (their registers as the model holds them at each draw), every failure of submit(), GPU memory running out at
// every allocation, and that nothing leaks.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAdrenoA7xxCp.hpp"
#include "FakeAdrenoA7xxStream.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxUbwc.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using namespace hardware::adreno_a7xx::reg::gpu;
using drivertest::FakeA7xxAllocator;
using drivertest::FakeA7xxStreamModel;
namespace op = hardware::adreno_cs::op;
using graphics::Format;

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

// The queue: GPU memory from the GMU fake, jobs run on the model (a fresh one per job, kept for the checks).
class FakeQueue final : public IAdrenoA7xxGdQueue {
 public:
  explicit FakeQueue(const ChipConfig& c) : chip_(c) {}
  adreno_gmu::IAdrenoGmuGpuMemory& memory() override { return memory_; }
  bool run(uint64_t address, uint32_t dwords) override {
    ++runs;
    if (refuse) return false;
    at_run = memory_.buffers;   // the job's memory as the GPU saw it (the device releases its descriptor tables after the job)
    models.emplace_back(chip_.gmem_bytes);
    FakeA7xxStreamModel& m = models.back();
    UbwcValues ubwc;
    if (ubwc_values(chip_, chip_.ubwc, &ubwc)) m.eight_channel = ubwc.macrotile != 0;
    m.memory = [this](uint64_t a, uint64_t n) { return host(a, n); };
    const uint8_t* ib = host(address, uint64_t{dwords} * 4);
    if (!ib) return false;
    std::vector<uint32_t> words(dwords);
    memcpy(words.data(), ib, uint64_t{dwords} * 4);
    if (!m.run(words.data(), words.size())) {
      printf("model: %s\n", m.error ? m.error : "?");
      return false;
    }
    return true;
  }
  uint8_t* host(uint64_t address, uint64_t bytes) {
    auto it = memory_.buffers.upper_bound(address);
    if (it == memory_.buffers.begin()) return nullptr;
    --it;
    const uint64_t offset = address - it->first;
    if (offset > it->second.size() || bytes > it->second.size() - offset) return nullptr;
    return it->second.data() + offset;
  }
  // The same in the memory of the last job, as it was when the job ran.
  const uint8_t* host_at_run(uint64_t address, uint64_t bytes) const {
    auto it = at_run.upper_bound(address);
    if (it == at_run.begin()) return nullptr;
    --it;
    const uint64_t offset = address - it->first;
    if (offset > it->second.size() || bytes > it->second.size() - offset) return nullptr;
    return it->second.data() + offset;
  }
  drivertest::FakeAdrenoGmuGpuMemory memory_;
  decltype(memory_.buffers) at_run;
  std::vector<FakeA7xxStreamModel> models;
  uint32_t runs = 0;
  bool refuse = false;

 private:
  const ChipConfig& chip_;
};

const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
    "  0: ADD TEMP[0], IN[0], CONST[1]\n  1: MOV OUT[0], TEMP[0]\n  2: MOV OUT[1], IN[1]\n  3: END\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";
const char* kTextured = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
                        "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n  1: MUL OUT[0], TEMP[0], IN[0]\n  2: END\n";
const char* kAllTargets = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";

graphics::IShaderModule* module(AdrenoA7xxGraphicsDevice& d, graphics::ShaderStage stage, const char* text) {
  graphics::ShaderModuleDesc m;
  m.stage = stage;
  m.tgsi = text;
  graphics::IShaderModule* out = d.create_shader_module(m);
  if (!out) printf("shader: %s\n", d.last_shader_message());
  return out;
}

graphics::GraphicsPipelineDesc pipeline_desc(graphics::IShaderModule* vs, graphics::IShaderModule* fs) {
  graphics::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 32;
  p.attribute_count = 2;
  p.attributes[0] = {0, graphics::VertexFormat::Float4, 0};
  p.attributes[1] = {1, graphics::VertexFormat::Float4, 16};
  p.varying_count = 1;
  p.cull_mode = graphics::CullMode::None;
  return p;
}

graphics::IImage* image(AdrenoA7xxGraphicsDevice& d, uint32_t w, uint32_t h, Format f, uint32_t usage, uint32_t levels = 1, bool stencil = false) {
  graphics::ImageDesc desc;
  desc.extent = {w, h};
  desc.format = f;
  desc.usage = usage;
  desc.mip_levels = levels;
  desc.stencil = stencil;
  return d.create_image(desc);
}

void test_info_and_resources() {
  FakeA7xxAllocator allocator;
  FakeQueue queue(chip(kA730));
  {
    AdrenoA7xxGraphicsDevice d(allocator, chip(kA730), queue);
    CHECK(!d.create_buffer(16, graphics::kBufferVertex));   // not initialised
    CHECK(d.initialize());
    CHECK(d.initialize());
    const graphics::DeviceInfo info = d.info();
    CHECK(info.kind == graphics::DeviceKind::Gpu && info.accelerated);
    CHECK_EQ(info.features, graphics::kFeatureLines | graphics::kFeatureBlendState | graphics::kFeatureInstancing | graphics::kFeatureMultipleTargets |
                                graphics::kFeatureIndependentBlend);
    CHECK((info.features & graphics::kFeatureCompute) == 0);
    CHECK(info.blend_constant);
    CHECK(info.limits.stencil);
    CHECK_EQ(info.limits.color_targets, 8);
    CHECK_EQ(info.limits.vertex_buffers, 8);
    CHECK_EQ(info.max_push_constant_bytes, kGdPushConstantBytes);
    CHECK_EQ(d.max_image_dimension(), 16384);

    // Buffers.
    graphics::IBuffer* b = d.create_buffer(100, graphics::kBufferVertex | graphics::kBufferIndex);
    CHECK(b && b->size() == 100 && b->map().size() == 100);
    CHECK(d.gpu_address(b) != 0);
    CHECK(!d.create_buffer(0, graphics::kBufferVertex));
    CHECK(!d.create_buffer(16, graphics::kBufferStorage));
    d.destroy_buffer(b);

    // Images and their refusals.
    CHECK(!image(d, 0, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment));
    CHECK(!image(d, 16385, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment));
    CHECK(!image(d, 4, 4, Format::R16G16B16A16Float, graphics::kImageColorAttachment));
    CHECK(!image(d, 4, 4, Format::B8G8R8A8Srgb, graphics::kImageColorAttachment));
    CHECK(!image(d, 4, 4, Format::D32Float, graphics::kImageDepthAttachment | graphics::kImageSampled));
    CHECK(!image(d, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment, 4));   // 4 x 4 has 3 levels
    CHECK(!image(d, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImageStorage));
    CHECK(!image(d, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment, 1, true));
    graphics::ImageDesc ms;
    ms.extent = {4, 4};
    ms.samples = 4;
    CHECK(!d.create_image(ms));
    graphics::IImage* depth = image(d, 64, 64, Format::D32Float, graphics::kImageDepthAttachment, 1, true);
    CHECK(depth && d.stencil_address(depth) != 0);
    uint32_t px[16];
    CHECK(!depth->read_pixels(ArrayView<uint32_t>(px, 16)));
    d.destroy_image(depth);

    // Shader modules.
    CHECK(module(d, graphics::ShaderStage::Vertex, kVertex));
    graphics::ShaderModuleDesc m;
    m.stage = graphics::ShaderStage::Compute;
    m.tgsi = "COMP\nEND\n";
    CHECK(!d.create_shader_module(m));
    m.stage = graphics::ShaderStage::Fragment;
    m.tgsi = kFragment;
    m.sampler_constants = true;
    CHECK(!d.create_shader_module(m));
    m.sampler_constants = false;
    m.tgsi_gl = true;
    CHECK(!d.create_shader_module(m));
    m.tgsi_gl = false;
    m.tgsi = "FRAG\nNOT TGSI\n";
    CHECK(!d.create_shader_module(m));
    CHECK(strlen(d.last_shader_message()) > 0);
    m.tgsi = nullptr;
    CHECK(!d.create_shader_module(m));
  }
  // Everything given back.
  CHECK_EQ(queue.memory_.buffers.size(), 0);
}

void test_pixels() {
  FakeA7xxAllocator allocator;
  for (uint32_t id : {kA730, kA750}) {
    FakeQueue queue(chip(id));
    AdrenoA7xxGraphicsDevice d(allocator, chip(id), queue);
    CHECK(d.initialize());
    for (Format f : {Format::B8G8R8A8Unorm, Format::R8G8B8A8Unorm}) {
      graphics::IImage* img = image(d, 40, 20, f, graphics::kImageSampled, 3);
      CHECK(img != nullptr);
      if (!img) continue;
      for (uint32_t level = 0; level < 3; ++level) {
        const uint32_t w = 40 >> level, h = 20 >> level;
        std::vector<uint32_t> in(w * h), out(w * h);
        for (uint32_t i = 0; i < w * h; ++i) in[i] = 0x80000000u | i * 2654435761u >> 8;
        CHECK(img->write_mip_pixels(level, ArrayView<const uint32_t>(in.data(), in.size())));
        CHECK(img->read_mip_pixels(level, ArrayView<uint32_t>(out.data(), out.size())));
        CHECK(in == out);
      }
      // TILE6_3 keeps R, G, B, A in memory whatever the format (WZYX).
      const uint32_t red = 0xff102030u;
      std::vector<uint32_t> full(40 * 20, red);
      CHECK(img->write_pixels(ArrayView<const uint32_t>(full.data(), full.size())));
      const uint8_t* raw = queue.host(d.gpu_address(img), 4);
      CHECK(raw && raw[0] == 0x10 && raw[1] == 0x20 && raw[2] == 0x30 && raw[3] == 0xff);
      CHECK(!img->write_pixels(ArrayView<const uint32_t>(full.data(), 10)));
      CHECK(!img->write_mip_pixels(3, ArrayView<const uint32_t>(full.data(), 1)));
      d.destroy_image(img);
    }
    // An image narrower than 16 is linear: B8G8R8A8 keeps B, G, R, A.
    graphics::IImage* narrow = image(d, 8, 4, Format::B8G8R8A8Unorm, graphics::kImageSampled);
    CHECK(narrow && d.layout(narrow)->tile_mode() == kTile6Linear);
    std::vector<uint32_t> px(32, 0xff102030u);
    CHECK(narrow && narrow->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
    const uint8_t* raw = narrow ? queue.host(d.gpu_address(narrow), 4) : nullptr;
    CHECK(raw && raw[0] == 0x30 && raw[1] == 0x20 && raw[2] == 0x10 && raw[3] == 0xff);
  }
}

graphics::RenderPassBegin clear_pass(graphics::IImage* color, float r, float g, float b, float a) {
  graphics::RenderPassBegin pass;
  pass.color = color;
  pass.clear_color = true;
  pass.clear_color_value = {r, g, b, a};
  return pass;
}

void test_clear_and_load() {
  FakeA7xxAllocator allocator;
  FakeQueue queue(chip(kA730));
  AdrenoA7xxGraphicsDevice d(allocator, chip(kA730), queue);
  CHECK(d.initialize());
  // 1500 x 1200: more than one bin.
  graphics::IImage* color = image(d, 1500, 1200, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImagePresent);
  graphics::IImage* depth = image(d, 1500, 1200, Format::D32Float, graphics::kImageDepthAttachment, 1, true);
  CHECK(color && depth);
  graphics::ICommandBuffer* cb = d.create_command_buffer();
  cb->begin();
  graphics::RenderPassBegin pass = clear_pass(color, 1.0f, 0.5f, 0.0f, 1.0f);
  pass.depth = depth;
  pass.clear_depth_value = 0.25f;
  pass.clear_stencil_value = 0x5a;
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(cb->end());
  CHECK(d.submit(cb));
  CHECK_EQ(d.jobs_run(), 1);
  CHECK(d.last_bins().bins() > 1);
  std::vector<uint32_t> out(1500 * 1200);
  CHECK(color->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
  bool all = true;
  for (uint32_t v : out) all &= v == 0xffff8000u;   // 0.5 rounds to 128
  CHECK(all);
  // Depth and stencil were cleared and stored: the S8 plane holds 0x5a, the depth plane 0.25.
  const SurfaceLayout* dl = d.layout(depth);
  CHECK(dl != nullptr);
  const uint8_t* z = queue.host(d.gpu_address(depth), 4);
  const uint8_t* st = queue.host(d.stencil_address(depth), 1);
  CHECK(z && z[0] == 0x00 && z[1] == 0x00 && z[2] == 0x80 && z[3] == 0x3e);
  CHECK(st && st[0] == 0x5a);
  const FakeA7xxStreamModel& m = queue.models.back();
  size_t depth_stores = 0, stencil_clears = 0;
  for (const auto& r : m.resolves) {
    depth_stores += r.buffer_id == 8 && r.type == hw::kBlitStore;
    stencil_clears += r.buffer_id == 9 && r.type == hw::kBlitClear && r.format == kFmt8Uint;
  }
  CHECK_EQ(depth_stores, d.last_bins().bins());
  CHECK_EQ(stencil_clears, d.last_bins().bins());
  // The start state came first (CP_THREAD_CONTROL ... SP_MODE_CNTL), then the pass.
  CHECK(m.has(kSpModeCntl));
  CHECK_EQ(m.reg(kRbCcuCacheCntl) != 0, 1);

  // A pass that does not clear loads what is there.
  std::vector<uint32_t> pattern(1500 * 1200);
  for (uint32_t i = 0; i < pattern.size(); ++i) pattern[i] = 0xff000000u | i;
  CHECK(color->write_pixels(ArrayView<const uint32_t>(pattern.data(), pattern.size())));
  cb->begin();
  graphics::RenderPassBegin keep;
  keep.color = color;
  keep.clear_color = false;
  cb->begin_render_pass(keep);
  cb->end_render_pass();
  CHECK(cb->end());
  CHECK(d.submit(cb));
  CHECK(color->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
  CHECK(out == pattern);
  size_t loads = 0;
  for (const auto& r : queue.models.back().resolves) loads += r.type == hw::kBlitLoad;
  CHECK_EQ(loads, d.last_bins().bins());
}

struct DrawSetup {
  graphics::IShaderModule* vs = nullptr;
  graphics::IShaderModule* fs = nullptr;
  graphics::IShaderModule* tex = nullptr;
  graphics::IBuffer* vertices = nullptr;
  graphics::IBuffer* indices = nullptr;
};

DrawSetup setup(AdrenoA7xxGraphicsDevice& d) {
  DrawSetup s;
  s.vs = module(d, graphics::ShaderStage::Vertex, kVertex);
  s.fs = module(d, graphics::ShaderStage::Fragment, kFragment);
  s.tex = module(d, graphics::ShaderStage::Fragment, kTextured);
  s.vertices = d.create_buffer(32 * 6, graphics::kBufferVertex);
  s.indices = d.create_buffer(64, graphics::kBufferIndex);
  return s;
}

void test_draws() {
  FakeA7xxAllocator allocator;
  FakeQueue queue(chip(kA730));
  AdrenoA7xxGraphicsDevice d(allocator, chip(kA730), queue);
  CHECK(d.initialize());
  DrawSetup s = setup(d);
  CHECK(s.vs && s.fs && s.tex && s.vertices && s.indices);
  graphics::IImage* color = image(d, 256, 128, Format::R8G8B8A8Unorm, graphics::kImageColorAttachment);
  graphics::IImage* color2 = image(d, 256, 128, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
  graphics::IImage* depth = image(d, 256, 128, Format::D32Float, graphics::kImageDepthAttachment, 1, true);
  graphics::IImage* texture = image(d, 64, 64, Format::B8G8R8A8Unorm, graphics::kImageSampled, 7);
  CHECK(color && color2 && depth && texture);

  // Pipeline 1: textured, depth LESS, stencil, back culling, alpha blending, per-instance attribute with step rate 2.
  graphics::GraphicsPipelineDesc pd = pipeline_desc(s.vs, s.tex);
  pd.texture_count = 1;
  pd.depth_test = true;
  pd.depth_write = true;
  pd.depth_compare = graphics::CompareOp::Less;
  pd.cull_mode = graphics::CullMode::Back;
  pd.front_face = graphics::FrontFace::Clockwise;
  pd.stencil.enable = true;
  pd.stencil.compare = graphics::CompareOp::Equal;
  pd.stencil.pass_op = graphics::StencilOp::IncrementWrap;
  pd.stencil.reference = 7;
  pd.alpha_blend = true;
  pd.attributes[1].per_instance = true;
  pd.attributes[1].step_rate = 2;
  pd.attributes[1].slot = 1;
  pd.attributes[1].offset = 0;
  pd.slot_strides[1] = 16;
  graphics::IPipeline* textured = d.create_graphics_pipeline(pd);
  CHECK(textured != nullptr);
  // Pipeline 2: two targets, independent blending with the constant factors.
  graphics::IShaderModule* all = module(d, graphics::ShaderStage::Fragment, kAllTargets);
  graphics::GraphicsPipelineDesc pd2 = pipeline_desc(s.vs, all);
  pd2.color_target_count = 2;
  pd2.independent_blend = true;
  pd2.blend.custom = true;
  pd2.blend.enable = true;
  pd2.blend.src_color = graphics::BlendFactor::ConstantColor;
  pd2.blend.dst_color = graphics::BlendFactor::Zero;
  pd2.blend.constant[0] = 0.5f;
  pd2.target_blend[0].custom = true;
  pd2.target_blend[0].enable = true;
  pd2.target_blend[0].color_op = graphics::BlendOp::Max;
  pd2.target_blend[0].write_mask = 0x3;
  graphics::IPipeline* two = d.create_graphics_pipeline(pd2);
  CHECK(two != nullptr);

  graphics::ICommandBuffer* cb = d.create_command_buffer();
  cb->begin();
  graphics::SamplerDesc sampler;
  sampler.filter = graphics::Filter::Linear;
  sampler.mip_filter = graphics::MipFilter::Linear;
  sampler.address_u = graphics::AddressMode::ClampToEdge;
  cb->bind_texture(0, texture, sampler);
  graphics::RenderPassBegin pass = clear_pass(color, 0, 0, 0, 1);
  pass.extra_colors[0] = color2;
  pass.depth = depth;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(textured);
  cb->bind_vertex_buffer_slot(0, s.vertices, 0);
  cb->bind_vertex_buffer_slot(1, s.vertices, 64);
  const float constants[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  cb->push_constants(constants, sizeof(constants));
  cb->set_viewport({0, 0, 256, 128, 0, 1});
  cb->draw(3, 0, 4, 1);
  cb->bind_pipeline(two);
  cb->set_primitive_topology(graphics::PrimitiveTopology::LineList);
  cb->set_scissor({10, 20, 30, 40});
  cb->bind_index_buffer(s.indices, graphics::IndexType::Uint32, 8);
  cb->draw_indexed(4, 2, -1, 1, 0);
  cb->set_primitive_topology(graphics::PrimitiveTopology::PointList);
  cb->draw(5, 1);
  cb->end_render_pass();
  CHECK(cb->end());
  CHECK(d.submit(cb));
  if (queue.models.empty()) return;
  const FakeA7xxStreamModel& m = queue.models.back();
  const uint32_t bins = d.last_bins().bins();
  CHECK_EQ(m.draws.size(), 3u * bins);
  if (m.draws.size() < 3) return;
  const auto& a = m.draws[0];
  const auto reg = [](const FakeA7xxStreamModel::Draw& dr, uint32_t r) {
    auto it = dr.regs.find(r);
    return it == dr.regs.end() ? 0u : it->second;
  };
  // Draw 1: triangles, 4 instances from 1, two buffers, the second per instance with step rate 2.
  CHECK_EQ(a.payload[0] & 0x3f, hw::kPrimTriList);
  CHECK_EQ(a.payload[1], 4);
  CHECK_EQ(a.payload[2], 3);
  CHECK_EQ(reg(a, kVfdInstanceStartOffset), 1);
  CHECK_EQ(reg(a, kVfdVertexBufferBase) | uint64_t{reg(a, kVfdVertexBufferBase + 1)} << 32, d.gpu_address(s.vertices));
  CHECK_EQ(reg(a, kVfdVertexBufferBase + 3), 32);
  CHECK_EQ(reg(a, kVfdVertexBufferBase + kVfdVertexBufferBaseStride) | uint64_t{reg(a, kVfdVertexBufferBase + kVfdVertexBufferBaseStride + 1)} << 32,
           d.gpu_address(s.vertices) + 64);
  CHECK_EQ(reg(a, kVfdVertexBufferBase + kVfdVertexBufferBaseStride + 3), 16);
  const uint32_t fetch1 = reg(a, kVfdFetchInstrInstr + kVfdFetchInstrInstrStride);
  CHECK_EQ(kVfdFetchInstrInstr_Instanced.take(fetch1), 1);
  CHECK_EQ(kVfdFetchInstrInstr_Idx.take(fetch1), 1);
  CHECK_EQ(reg(a, kVfdFetchInstrStepRate + kVfdFetchInstrStepRateStride), 2);
  // Raster and depth/stencil.
  CHECK_EQ(kGrasSuCntl_CullBack.take(reg(a, kGrasSuCntl)), 1);
  CHECK_EQ(kGrasSuCntl_FrontCw.take(reg(a, kGrasSuCntl)), 1);
  CHECK_EQ(kRbDepthCntl_Zfunc.take(reg(a, kRbDepthCntl)), hw::kFuncLess);
  CHECK_EQ(kRbDepthCntl_ZTestEnable.take(reg(a, kRbDepthCntl)), 1);
  CHECK_EQ(kRbStencilCntl_Func.take(reg(a, kRbStencilCntl)), hw::kFuncEqual);
  CHECK_EQ(kRbStencilCntl_Zpass.take(reg(a, kRbStencilCntl)), hw::kStencilIncrWrap);
  CHECK_EQ(kRbStencilRefCntl_Ref.take(reg(a, kRbStencilRefCntl)), 7);
  // Alpha blending on target 0 (and target 1 the same: not independent).
  CHECK_EQ(kRbMrtBlendControl_RgbSrcFactor.take(reg(a, kRbMrtBlendControl)), hw::kFactorSrcAlpha);
  CHECK_EQ(kRbMrtControl_ColorBlendEn.take(reg(a, kRbMrtControl)), 1);
  // The viewport: scale (128, 64, 1), offset (128, 64, 0).
  CHECK_EQ(reg(a, kGrasClViewportXoffset), 0x43000000);
  CHECK_EQ(reg(a, kGrasClViewportXoffset + 1), 0x43000000);
  CHECK_EQ(reg(a, kGrasClViewportXoffset + 3), 0x42800000);
  CHECK_EQ(reg(a, kGrasClViewportXoffset + 5), 0x3f800000);
  CHECK_EQ(reg(a, kGrasScViewportScissorBr), 255u | 127u << 16);
  // The texture: its descriptor in GPU memory names the image's address and format.
  const uint64_t tex_base = reg(a, kSpPsTexmemobjBase) | uint64_t{reg(a, kSpPsTexmemobjBase + 1)} << 32;
  const uint8_t* desc = queue.host_at_run(tex_base, kTextureDescriptorBytes);
  CHECK(desc != nullptr);
  if (desc) {
    uint32_t dw[16];
    memcpy(dw, desc, sizeof(dw));
    CHECK_EQ(dw[0] >> 22 & 0xff, kFmt8888Unorm);
    CHECK_EQ((dw[0] >> 16 & 0xf) + 1, 7);   // the levels
    CHECK_EQ(dw[4] | uint64_t{dw[5] & 0x1ffff} << 32, d.gpu_address(texture));
  }
  CHECK_EQ(reg(a, kSpPsTsize), 1);
  const uint64_t samp_base = reg(a, kSpPsSamplerBase) | uint64_t{reg(a, kSpPsSamplerBase + 1)} << 32;
  const uint8_t* smp = queue.host_at_run(samp_base, kSamplerDescriptorBytes);
  CHECK(smp != nullptr && (smp[0] & 1) == 1 && (smp[0] >> 1 & 3) == hw::kTexLinear && (smp[0] >> 5 & 7) == hw::kTexClampToEdge);
  // Draw 2: lines, indexed 32-bit from offset 8 + 2 * 4, base vertex -1; two targets with independent blending and the constant.
  const auto& b = m.draws[1];
  CHECK_EQ(b.payload[0] & 0x3f, hw::kPrimLineList);
  CHECK_EQ(b.payload.size(), 7);
  CHECK_EQ(b.payload[4] | uint64_t{b.payload[5]} << 32, d.gpu_address(s.indices) + 16);
  CHECK_EQ(b.payload[6], (64 - 16) / 4);
  CHECK_EQ(reg(b, kVfdIndexOffset), 0xffffffffu);
  CHECK_EQ(kRbMrtBlendControl_RgbSrcFactor.take(reg(b, kRbMrtBlendControl)), hw::kFactorConstantColor);
  CHECK_EQ(kRbMrtBlendControl_RgbBlendOpcode.take(reg(b, kRbMrtBlendControl + kRbMrtBlendControlStride)), hw::kBlendMaxDstSrc);
  CHECK_EQ(kRbMrtControl_ComponentEnable.take(reg(b, kRbMrtControl + kRbMrtControlStride)), 0x3);
  CHECK_EQ(kRbBlendCntl_IndependentBlend.take(reg(b, kRbBlendCntl)), 1);
  CHECK_EQ(reg(b, kRbBlendConstantRedFp32), 0x3f000000);
  CHECK_EQ(kRbPsMrtCntl_Mrt.take(reg(b, kRbPsMrtCntl)), 2);
  CHECK_EQ(reg(b, kGrasScScreenScissorTl), 10u | 20u << 16);
  CHECK_EQ(reg(b, kGrasScScreenScissorBr), 39u | 59u << 16);
  // Draw 3: points.
  CHECK_EQ(m.draws[2].payload[0] & 0x3f, hw::kPrimPointList);
  // Both colour targets and the depth/stencil planes went through GMEM.
  size_t color_stores[2] = {0, 0};
  for (const auto& r : m.resolves)
    if (r.type == hw::kBlitStore && r.buffer_id < 2) ++color_stores[r.buffer_id];
  CHECK_EQ(color_stores[0], bins);
  CHECK_EQ(color_stores[1], bins);
  CHECK_EQ(kRbMrtBufInfo_ColorFormat.take(m.reg(kRbMrtBufInfo + kRbMrtBufInfoStride)), kFmt8888Unorm);
  // The constants reached both stages (CP_LOAD_STATE6_GEOM and _FRAG direct loads carry them).
  bool found = false;
  for (const auto& o : m.ops)
    if (o.payload.size() >= 7 && o.payload[3] == 0x3f800000u && o.payload[4] == 0x40000000u) found = true;
  CHECK(found);
  // The descriptor tables of the pass were released with the job.
  const size_t live = queue.memory_.buffers.size();
  CHECK(d.submit(cb));
  CHECK_EQ(queue.memory_.buffers.size(), live);
}

void test_pipeline_refusals() {
  FakeA7xxAllocator allocator;
  FakeQueue queue(chip(kA730));
  AdrenoA7xxGraphicsDevice d(allocator, chip(kA730), queue);
  CHECK(d.initialize());
  DrawSetup s = setup(d);
  graphics::GraphicsPipelineDesc p = pipeline_desc(s.vs, s.fs);
  CHECK(d.create_graphics_pipeline(p) != nullptr);
  p.geometry_shader = s.vs;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.attributes[0].format = graphics::VertexFormat::Unorm8x4;   // kFeatureVertexFormats is not offered
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.blend.custom = p.blend.enable = true;
  p.blend.src_color = graphics::BlendFactor::Src1Color;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.color_target_count = 9;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.tex);   // samples unit 0 without declaring it
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.fs, s.vs);    // stages swapped
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.multisample = true;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.attributes[1].slot = 8;
  CHECK(!d.create_graphics_pipeline(p));
}

void test_submit_failures() {
  FakeA7xxAllocator allocator;
  FakeQueue queue(chip(kA730));
  AdrenoA7xxGraphicsDevice d(allocator, chip(kA730), queue);
  CHECK(d.initialize());
  DrawSetup s = setup(d);
  graphics::IImage* color = image(d, 64, 64, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImageSampled);
  graphics::IImage* other = image(d, 32, 64, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
  graphics::IPipeline* p = d.create_graphics_pipeline(pipeline_desc(s.vs, s.fs));
  graphics::GraphicsPipelineDesc td = pipeline_desc(s.vs, s.tex);
  td.texture_count = 1;
  graphics::IPipeline* tp = d.create_graphics_pipeline(td);
  graphics::ICommandBuffer* cb = d.create_command_buffer();
  const auto expect = [&](GdFailure f, int line) {
    if (d.submit(cb) || d.failure() != f) {
      printf("FAILED line %d: failure %s, expected %s\n", line, gd_failure_name(d.failure()), gd_failure_name(f));
      ++g_failed;
    }
    CHECK(d.last_submit_failure() != 0);
  };
  // Not this device's command buffer.
  CHECK(!d.submit(nullptr) && d.failure() == GdFailure::NotRecorded);
  // A draw outside a pass.
  cb->begin();
  cb->bind_pipeline(p);
  cb->draw(3);
  CHECK(cb->end());
  expect(GdFailure::BadDraw, __LINE__);
  // A pass that never ends.
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  // Targets of different sizes.
  cb->begin();
  graphics::RenderPassBegin mixed = clear_pass(color, 0, 0, 0, 0);
  mixed.extra_colors[0] = other;
  cb->begin_render_pass(mixed);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  // Sampling the pass's target.
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_texture(0, color, graphics::SamplerDesc());
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  // A draw without its vertex buffer.
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(p);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadDraw, __LINE__);
  // An unbound texture unit, and an address mode that is not offered.
  graphics::IImage* tex = image(d, 16, 16, Format::B8G8R8A8Unorm, graphics::kImageSampled);
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(tp);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::TextureRefused, __LINE__);
  graphics::SamplerDesc border;
  border.address_u = graphics::AddressMode::ClampToBorder;
  cb->begin();
  cb->bind_texture(0, tex, border);
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(tp);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::TextureRefused, __LINE__);
  // An indexed draw past its index buffer.
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_index_buffer(s.indices, graphics::IndexType::Uint16, 0);
  cb->draw_indexed(33);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadDraw, __LINE__);
  // Compute is not offered.
  cb->begin();
  cb->dispatch(1, 1, 1);
  CHECK(cb->end());
  expect(GdFailure::Unsupported, __LINE__);
  // The queue refuses the job.
  queue.refuse = true;
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::JobFailed, __LINE__);
  queue.refuse = false;
  CHECK(d.submit(cb));
  // Nothing of the jobs stays allocated.
  const size_t live = queue.memory_.buffers.size();
  CHECK(d.submit(cb));
  CHECK_EQ(queue.memory_.buffers.size(), live);
}

// GPU memory running out at every allocation of a textured draw's submit, then of the device's own setup.
void test_out_of_memory() {
  FakeA7xxAllocator allocator;
  for (uint32_t fail = 0; fail < 16; ++fail) {
    FakeQueue queue(chip(kA730));
    {
      AdrenoA7xxGraphicsDevice d(allocator, chip(kA730), queue);
      CHECK(d.initialize());
      DrawSetup s = setup(d);
      graphics::IImage* color = image(d, 64, 64, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
      graphics::IImage* tex = image(d, 16, 16, Format::B8G8R8A8Unorm, graphics::kImageSampled);
      graphics::GraphicsPipelineDesc td = pipeline_desc(s.vs, s.tex);
      td.texture_count = 1;
      graphics::IPipeline* tp = d.create_graphics_pipeline(td);
      graphics::ICommandBuffer* cb = d.create_command_buffer();
      cb->begin();
      cb->bind_texture(0, tex, graphics::SamplerDesc());
      cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
      cb->bind_pipeline(tp);
      cb->bind_vertex_buffer(s.vertices);
      cb->draw(3);
      cb->end_render_pass();
      CHECK(cb->end());
      const size_t live = queue.memory_.buffers.size();
      queue.memory_.fail_at = queue.memory_.allocations + fail;
      const bool ok = d.submit(cb);
      CHECK(ok || d.failure() == GdFailure::OutOfMemory);
      CHECK_EQ(queue.memory_.buffers.size(), live);
      queue.memory_.fail_at = ~0u;
      CHECK(d.submit(cb));
    }
    CHECK_EQ(queue.memory_.buffers.size(), 0);
  }
  for (uint32_t fail = 0; fail < 2; ++fail) {
    FakeQueue queue(chip(kA730));
    queue.memory_.fail_at = fail;
    {
      AdrenoA7xxGraphicsDevice d(allocator, chip(kA730), queue);
      const bool ok = d.initialize();
      CHECK(fail >= 1 ? ok : !ok);
    }
    CHECK_EQ(queue.memory_.buffers.size(), 0);
  }
  // The host allocator failing at every allocation of initialise.
  for (int64_t fail = 0; fail < 64; ++fail) {
    FakeA7xxAllocator limited;
    limited.fail_at = fail;
    FakeQueue queue(chip(kA730));
    {
      AdrenoA7xxGraphicsDevice d(limited, chip(kA730), queue);
      if (d.initialize()) break;
    }
    CHECK_EQ(queue.memory_.buffers.size(), 0);
  }
  // A702: an A6xx design, no A7xx CCU placement.
  FakeQueue queue(chip(0x07000200));
  AdrenoA7xxGraphicsDevice a702(allocator, chip(0x07000200), queue);
  CHECK(!a702.initialize());
}

}  // namespace

int main() {
  test_info_and_resources();
  test_pixels();
  test_clear_and_load();
  test_draws();
  test_pipeline_refusals();
  test_submit_failures();
  test_out_of_memory();
  if (g_failed) {
    printf("AdrenoA7xxGraphicsDeviceTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxGraphicsDeviceTest: all passed\n");
  return 0;
}
