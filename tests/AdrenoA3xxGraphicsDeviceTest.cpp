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

// Host test of the A3xx 3D device (AdrenoA3xxGraphicsDevice, checklist K11) on a running AdrenoA3xxGpu whose IBs the render model runs
// (FakeAdrenoA3xxRender.hpp: the command stream of docs/Hardware/Qualcomm/AdrenoA3xx.md 11 executed, shaders interpreted from the ir3 code the
// device compiled). Each case records a command buffer, submits it, and compares the pixels the job left in memory with what the API asks for:
// clears (one bin, many bins with hardware binning, bypass), triangles with interpolated varyings, culling and winding, depth test and write
// with clears and loads, textures (nearest, linear, repeat, clamp, both colour formats), blending (source-over, custom factors, the constant),
// several targets, indexed draws with a vertex offset, push constants, viewport and scissor, a pass that keeps its targets (restore), a pass split
// over several jobs, present(); then the refusals (features the device does not offer, foreign objects, bad passes) and that nothing leaks.
#include <math.h>
#include <stdio.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeAdrenoA3xxRender.hpp"
#include "FakeAdrenoA3xxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGraphicsDevice.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::A3xxRenderModel;
using drivertest::A3xxRig;
namespace g = graphics;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr const char* kColorVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[1]\n2: END\n";
constexpr const char* kColorFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
constexpr const char* kTexFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
                               "0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";
constexpr const char* kTwoTargetFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\n"
                                     "0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[0].zyxw\n2: END\n";
// Position + CONST[0] (an offset), the colour CONST[1].
constexpr const char* kConstVs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\n"
                                 "0: ADD OUT[0], IN[0], CONST[0]\n1: MOV OUT[1], CONST[1]\n2: END\n";

struct Vtx {
  float x, y, z, w;
  float r, g, b, a;
};

uint32_t argb(float r, float g, float b, float a) {
  auto c = [](float v) { return static_cast<uint32_t>(lrintf(fminf(fmaxf(v, 0), 1) * 255)); };
  return c(a) << 24 | c(r) << 16 | c(g) << 8 | c(b);
}
bool near(uint32_t got, uint32_t want, int tolerance = 1) {
  for (int s = 0; s < 32; s += 8) {
    const int a = static_cast<int>((got >> s) & 0xff), b = static_cast<int>((want >> s) & 0xff);
    if (a - b > tolerance || b - a > tolerance) return false;
  }
  return true;
}

struct Fixture {
  explicit Fixture(uint32_t gmem_override = ~0u, GdLimits limits = {}) {
    if (gpu.start(rig.configure()) != AdrenoA3xxGpu::StartError::None) {
      printf("FAILED: the GPU did not start\n");
      ++g_failed;
      return;
    }
    gmem = gmem_override == ~0u ? rig.chip.info->gmem_bytes : gmem_override;
    model = std::make_unique<A3xxRenderModel>(rig.chip.info->gmem_bytes);
    rig.gpu.run_ib = [this](uint32_t address, uint32_t dwords) { return model->run(address, dwords); };
    device = std::make_unique<AdrenoA3xxGraphicsDevice>(rig.arena, gpu, rig.chip, gmem, limits);
    ok = device->initialize();
    if (!ok) {
      printf("FAILED: initialize\n");
      ++g_failed;
    }
  }
  ~Fixture() {
    device.reset();
    gpu.stop();
  }
  AdrenoA3xxGraphicsDevice& dev() { return *device; }

  g::IImage* image(uint32_t w, uint32_t h, g::Format f = g::Format::B8G8R8A8Unorm, uint32_t usage = g::kImageColorAttachment | g::kImageSampled) {
    g::ImageDesc d;
    d.extent = {w, h};
    d.format = f;
    d.usage = usage;
    return dev().create_image(d);
  }
  g::IImage* depth(uint32_t w, uint32_t h) { return image(w, h, g::Format::D32Float, g::kImageDepthAttachment); }
  g::IShaderModule* shader(g::ShaderStage stage, const char* text) {
    g::ShaderModuleDesc d;
    d.stage = stage;
    d.tgsi = text;
    g::IShaderModule* m = dev().create_shader_module(d);
    if (!m) printf("shader: %s\n", dev().last_shader_message());
    return m;
  }
  g::IBuffer* buffer(const void* data, uint64_t bytes, uint32_t usage = g::kBufferVertex) {
    g::IBuffer* b = dev().create_buffer(bytes, usage);
    if (!b) return nullptr;
    ByteView v = b->map();
    for (uint64_t i = 0; i < bytes; ++i) v[i] = static_cast<const uint8_t*>(data)[i];
    b->unmap();
    return b;
  }
  // The colour pipeline: IN[0] position (Float4 at 0), IN[1] colour (Float4 at 16), stride 32.
  g::GraphicsPipelineDesc colour_desc(const char* fs_text = kColorFs) {
    g::GraphicsPipelineDesc p;
    p.vertex_shader = shader(g::ShaderStage::Vertex, kColorVs);
    p.fragment_shader = shader(g::ShaderStage::Fragment, fs_text);
    p.vertex_stride = sizeof(Vtx);
    p.attributes[0] = {0, g::VertexFormat::Float4, 0};
    p.attributes[1] = {1, g::VertexFormat::Float4, 16};
    p.attribute_count = 2;
    p.varying_count = 1;
    p.cull_mode = g::CullMode::None;
    return p;
  }
  std::vector<uint32_t> pixels(g::IImage* image) {
    std::vector<uint32_t> out(uint64_t{image->extent().width} * image->extent().height);
    if (!image->read_pixels(ArrayView<uint32_t>(out.data(), out.size()))) out.clear();
    return out;
  }
  bool model_clean(int line = __builtin_LINE()) {
    if (model->errors.empty()) return true;
    for (const std::string& e : model->errors) printf("line %d: model: %s\n", line, e.c_str());
    model->errors.clear();
    return false;
  }
  bool run(g::ICommandBuffer* cb, int line = __builtin_LINE()) {
    const bool done = dev().submit(cb);
    if (!done) printf("line %d: submit failed: %s (device line %u)\n", line, gd_failure_name(dev().failure()), dev().last_submit_failure());
    return done && model_clean(line);
  }

  A3xxRig rig;
  AdrenoA3xxGpu gpu;
  uint32_t gmem = 0;
  std::unique_ptr<A3xxRenderModel> model;
  std::unique_ptr<AdrenoA3xxGraphicsDevice> device;
  bool ok = false;
};

g::RenderPassBegin pass_of(g::IImage* colour, g::IImage* depth = nullptr, float r = 0, float gg = 0, float b = 0, float a = 1) {
  g::RenderPassBegin p;
  p.color = colour;
  p.depth = depth;
  p.clear_color_value = {r, gg, b, a};
  p.clear_depth_value = 1.0f;
  return p;
}

void test_info() {
  Fixture f;
  const g::DeviceInfo info = f.dev().info();
  CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu);
  CHECK(std::string(info.name) == "Qualcomm Adreno A320");
  CHECK((info.features & g::kFeatureBlendState) && (info.features & g::kFeatureMultipleTargets) && (info.features & g::kFeatureIndependentBlend));
  CHECK(!(info.features & (g::kFeatureLines | g::kFeatureInstancing | g::kFeatureOcclusionQueries | g::kFeatureAddressModes | g::kFeatureCompute)));
  CHECK(info.features2 == 0 && info.features3 == 0 && info.features4 == 0);
  CHECK(info.limits.color_targets == 4 && info.limits.texture_units == 16 && info.limits.vertex_buffers == 8 && info.limits.varyings == 8);
  CHECK(info.max_push_constant_bytes == 4096 && info.blend_constant);
  CHECK(f.dev().max_image_dimension() == 8192 && f.dev().buffers_in_place());
}

// A clear of one target, one bin.
void test_clear() {
  Fixture f;
  g::IImage* target = f.image(64, 48);
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  CHECK(target && cb);
  cb->begin();
  cb->begin_render_pass(pass_of(target, nullptr, 0.25f, 0.5f, 0.75f, 1.0f));
  cb->end_render_pass();
  CHECK(f.run(cb));
  const std::vector<uint32_t> px = f.pixels(target);
  bool all = !px.empty();
  for (uint32_t p : px) all = all && near(p, argb(0.25f, 0.5f, 0.75f, 1));
  CHECK(all);
  CHECK(f.dev().jobs_submitted() == 1 && f.dev().batches_bypass() == 0);
  CHECK(f.model->resolves >= 1 && f.model->rendered_draws >= 1);
}

// A triangle with interpolated colours over a cleared target: the corners take their vertex colours, outside stays clear.
void test_triangle(g::Format format) {
  Fixture f;
  g::IImage* target = f.image(64, 64, format);
  g::GraphicsPipelineDesc d = f.colour_desc();
  g::IPipeline* pipe = f.dev().create_graphics_pipeline(d);
  // Clip space: (-1,-1) is the top-left corner (Vulkan conventions).
  const Vtx v[3] = {{-1, -1, 0, 1, 1, 0, 0, 1}, {1, -1, 0, 1, 0, 1, 0, 1}, {-1, 1, 0, 1, 0, 0, 1, 1}};
  g::IBuffer* vb = f.buffer(v, sizeof(v));
  CHECK(pipe && vb);
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(target, nullptr, 0, 0, 0, 1));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(f.run(cb));
  const std::vector<uint32_t> px = f.pixels(target);
  CHECK(px.size() == 64 * 64);
  if (px.size() != 64 * 64) return;
  // Pixel (x, y) centre in NDC: (x + 0.5) / 32 - 1. Barycentrics of the colour: red at the top-left, green top-right, blue bottom-left.
  auto expected = [](uint32_t x, uint32_t y) {
    const float nx = (x + 0.5f) / 32 - 1, ny = (y + 0.5f) / 32 - 1;
    const float gw = (nx + 1) / 2, bw = (ny + 1) / 2, rw = 1 - gw - bw;
    return argb(rw, gw, bw, 1);
  };
  CHECK(near(px[0], expected(0, 0)));
  CHECK(near(px[10 * 64 + 20], expected(20, 10)));
  CHECK(near(px[62 * 64 + 0], expected(0, 62)));
  CHECK(near(px[0 * 64 + 62], expected(62, 0)));
  CHECK(near(px[63 * 64 + 63], argb(0, 0, 0, 1)));   // below the diagonal: the clear
  CHECK(near(px[40 * 64 + 40], argb(0, 0, 0, 1)));
  uint32_t covered = 0;
  for (uint32_t p : px) covered += !near(p, argb(0, 0, 0, 1), 0);
  CHECK(covered >= 64 * 63 / 2 - 64 && covered <= 64 * 65 / 2 + 64);
}

// Culling and winding: the same triangle drawn clockwise and counter-clockwise on screen.
void test_culling() {
  Fixture f;
  g::IImage* target = f.image(32, 32);
  g::GraphicsPipelineDesc d = f.colour_desc();
  d.cull_mode = g::CullMode::Back;
  d.front_face = g::FrontFace::Clockwise;
  g::IPipeline* cw_front = f.dev().create_graphics_pipeline(d);
  // Left half: clockwise on screen (y down): top-left, top-right... of the left square; right half counter-clockwise.
  const Vtx v[6] = {{-1, -1, 0, 1, 1, 1, 1, 1}, {0, -1, 0, 1, 1, 1, 1, 1}, {-1, 1, 0, 1, 1, 1, 1, 1},
                    {0, -1, 0, 1, 1, 1, 1, 1},  {0, 1, 0, 1, 1, 1, 1, 1},  {1, -1, 0, 1, 1, 1, 1, 1}};
  g::IBuffer* vb = f.buffer(v, sizeof(v));
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(target));
  cb->bind_pipeline(cw_front);
  cb->bind_vertex_buffer(vb);
  cb->draw(6);
  cb->end_render_pass();
  CHECK(f.run(cb));
  std::vector<uint32_t> px = f.pixels(target);
  CHECK(px.size() == 32 * 32);
  if (px.size() != 32 * 32) return;
  CHECK(near(px[2 * 32 + 2], argb(1, 1, 1, 1)));     // the clockwise triangle is front: drawn
  CHECK(near(px[2 * 32 + 20], argb(0, 0, 0, 1)));    // the counter-clockwise one is back: culled
  CHECK(f.model->culled == 1);
}

// Depth: a far triangle drawn after a near one does not show; clears and LessEqual.
void test_depth() {
  Fixture f;
  g::IImage* target = f.image(32, 32);
  g::IImage* depth = f.depth(32, 32);
  g::GraphicsPipelineDesc d = f.colour_desc();
  d.depth_test = d.depth_write = true;
  g::IPipeline* pipe = f.dev().create_graphics_pipeline(d);
  const Vtx v[6] = {{-1, -1, 0.25f, 1, 1, 0, 0, 1}, {3, -1, 0.25f, 1, 1, 0, 0, 1}, {-1, 3, 0.25f, 1, 1, 0, 0, 1},    // near, red, full screen
                    {-1, -1, 0.75f, 1, 0, 1, 0, 1}, {3, -1, 0.75f, 1, 0, 1, 0, 1}, {-1, 3, 0.75f, 1, 0, 1, 0, 1}};   // far, green
  g::IBuffer* vb = f.buffer(v, sizeof(v));
  CHECK(target && depth && pipe && vb);
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(target, depth));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(6);
  cb->end_render_pass();
  CHECK(f.run(cb));
  std::vector<uint32_t> px = f.pixels(target);
  bool red = px.size() == 32 * 32;
  for (uint32_t p : px) red = red && near(p, argb(1, 0, 0, 1));
  CHECK(red);

  // A second pass that keeps colour and depth (restore of both, the depth through the depth blit program): green at 0.75 still loses; blue at 0.1
  // over the left half wins.
  const Vtx w[6] = {{-1, -1, 0.75f, 1, 0, 1, 0, 1}, {3, -1, 0.75f, 1, 0, 1, 0, 1}, {-1, 3, 0.75f, 1, 0, 1, 0, 1},
                    {-1, -1, 0.1f, 1, 0, 0, 1, 1},  {0, -1, 0.1f, 1, 0, 0, 1, 1},  {-1, 1, 0.1f, 1, 0, 0, 1, 1}};
  g::IBuffer* vb2 = f.buffer(w, sizeof(w));
  g::RenderPassBegin keep = pass_of(target, depth);
  keep.clear_color = keep.clear_depth = false;
  cb->begin();
  cb->begin_render_pass(keep);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb2);
  cb->draw(6);
  cb->end_render_pass();
  CHECK(f.run(cb));
  px = f.pixels(target);
  CHECK(px.size() == 32 * 32);
  if (px.size() != 32 * 32) return;
  CHECK(near(px[1 * 32 + 1], argb(0, 0, 1, 1)));
  CHECK(near(px[30 * 32 + 30], argb(1, 0, 0, 1)));
  CHECK(near(px[1 * 32 + 30], argb(1, 0, 0, 1)));
}

// A large framebuffer with depth: many bins, hardware binning (the binning stream runs the binning program), every bin resolved.
void test_many_bins() {
  Fixture f;
  g::IImage* target = f.image(512, 384);
  g::IImage* depth = f.depth(512, 384);
  g::GraphicsPipelineDesc d = f.colour_desc();
  d.depth_test = d.depth_write = true;
  g::IPipeline* pipe = f.dev().create_graphics_pipeline(d);
  const Vtx v[3] = {{-1, -1, 0.5f, 1, 1, 1, 0, 1}, {1, -1, 0.5f, 1, 1, 1, 0, 1}, {-1, 1, 0.5f, 1, 1, 1, 0, 1}};
  g::IBuffer* vb = f.buffer(v, sizeof(v));
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(target, depth, 0, 0, 0.5f, 1));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(f.run(cb));
  CHECK(f.dev().batches_binned() == 1);
  CHECK(f.model->binning_draws == 1 && f.model->binning_vertices == 3);
  CHECK(f.model->resolves >= 4);
  const std::vector<uint32_t> px = f.pixels(target);
  CHECK(px.size() == 512 * 384);
  if (px.size() != 512 * 384) return;
  CHECK(near(px[5 * 512 + 5], argb(1, 1, 0, 1)));
  CHECK(near(px[383 * 512 + 511], argb(0, 0, 0.5f, 1)));
  CHECK(near(px[100 * 512 + 300], argb(1, 1, 0, 1)));   // left of the diagonal x + y < 512 * ...: (300 / 256 - 1) + (100 / 192 - 1) < 0
  CHECK(near(px[300 * 512 + 450], argb(0, 0, 0.5f, 1)));
  uint32_t yellow = 0;
  for (uint32_t p : px) yellow += near(p, argb(1, 1, 0, 1));
  CHECK(yellow > 512 * 384 / 2 - 1024 && yellow < 512 * 384 / 2 + 1024);
}

// Bypass rendering (an A330 without OCMEM): colour straight to memory.
void test_bypass() {
  Fixture f(0);
  g::IImage* target = f.image(64, 32);
  g::IPipeline* pipe = f.dev().create_graphics_pipeline(f.colour_desc());
  const Vtx v[3] = {{-1, -1, 0, 1, 0, 1, 1, 1}, {3, -1, 0, 1, 0, 1, 1, 1}, {-1, 3, 0, 1, 0, 1, 1, 1}};
  g::IBuffer* vb = f.buffer(v, sizeof(v));
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(target, nullptr, 1, 0, 0, 1));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(f.run(cb));
  CHECK(f.dev().batches_bypass() == 1 && f.model->resolves == 0);
  const std::vector<uint32_t> px = f.pixels(target);
  bool cyan = px.size() == 64 * 32;
  for (uint32_t p : px) cyan = cyan && near(p, argb(0, 1, 1, 1));
  CHECK(cyan);
  // A depth pass cannot be rendered without GMEM.
  g::IImage* depth = f.depth(64, 32);
  cb->begin();
  cb->begin_render_pass(pass_of(target, depth));
  cb->end_render_pass();
  CHECK(!f.dev().submit(cb) && f.dev().failure() == GdFailure::StateRefused);
}

// Textures: nearest and linear filters, repeat and clamp, both formats.
void test_texture(g::Format texture_format) {
  Fixture f;
  g::IImage* target = f.image(32, 32);
  g::IImage* texture = f.image(4, 4, texture_format, g::kImageSampled);
  CHECK(texture);
  std::vector<uint32_t> texels(16);
  for (uint32_t i = 0; i < 16; ++i) texels[i] = 0xff000000u | (i * 16) << 16 | (255 - i * 16) << 8 | (i & 1 ? 0xff : 0);
  CHECK(texture->write_pixels(ArrayView<const uint32_t>(texels.data(), texels.size())));
  std::vector<uint32_t> back(16);
  CHECK(texture->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == texels);
  g::GraphicsPipelineDesc d = f.colour_desc(kTexFs);
  d.texture_count = 1;
  g::IPipeline* pipe = f.dev().create_graphics_pipeline(d);
  // A full-screen triangle whose GENERIC[0] is (s, t) = 0..1 over the screen (2 at the far corners).
  const Vtx v[3] = {{-1, -1, 0, 1, 0, 0, 0, 0}, {3, -1, 0, 1, 2, 0, 0, 0}, {-1, 3, 0, 1, 0, 2, 0, 0}};
  g::IBuffer* vb = f.buffer(v, sizeof(v));
  CHECK(pipe && vb);
  g::SamplerDesc nearest;
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(target));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->bind_texture(0, texture, nearest);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(f.run(cb));
  std::vector<uint32_t> px = f.pixels(target);
  CHECK(px.size() == 32 * 32);
  if (px.size() != 32 * 32) return;
  bool exact = true;
  for (uint32_t y = 0; y < 32; ++y)
    for (uint32_t x = 0; x < 32; ++x) exact = exact && near(px[y * 32 + x], texels[(y / 8) * 4 + x / 8], 0);
  CHECK(exact);

  // Repeat: s, t from 0 to 2 over the screen shows the texture twice; clamp shows it once, then the edge.
  const Vtx twice[3] = {{-1, -1, 0, 1, 0, 0, 0, 0}, {3, -1, 0, 1, 4, 0, 0, 0}, {-1, 3, 0, 1, 0, 4, 0, 0}};
  g::IBuffer* vb2 = f.buffer(twice, sizeof(twice));
  g::SamplerDesc clamp;
  clamp.address_u = clamp.address_v = g::AddressMode::ClampToEdge;
  for (int mode = 0; mode < 2; ++mode) {
    cb->begin();
    cb->begin_render_pass(pass_of(target));
    cb->bind_pipeline(pipe);
    cb->bind_vertex_buffer(vb2);
    cb->bind_texture(0, texture, mode == 0 ? nearest : clamp);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(f.run(cb));
    px = f.pixels(target);
    if (px.size() != 32 * 32) return;
    // Pixel 20 of 32 is at s = 20.5 / 16 = 1.28: texel 1 with repeat, texel 3 with clamp.
    CHECK(near(px[20 * 32 + 20], mode == 0 ? texels[1 * 4 + 1] : texels[3 * 4 + 3], 0));
    CHECK(near(px[4 * 32 + 4], texels[1 * 4 + 1], 0));
  }

  // Linear: between two texel centres the colour is their average.
  g::SamplerDesc linear;
  linear.filter = g::Filter::Linear;
  linear.address_u = linear.address_v = g::AddressMode::ClampToEdge;
  cb->begin();
  cb->begin_render_pass(pass_of(target));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->bind_texture(0, texture, linear);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(f.run(cb));
  px = f.pixels(target);
  if (px.size() != 32 * 32) return;
  // Pixel x = 7.5 / 32 * 4 = 0.9375 texels: u = 0.4375 between texel 0 and 1 (row 0 at v clamp: y = 0 -> v = 0.0625 * 4 - 0.5 < 0).
  const uint32_t a = texels[0], b = texels[1];
  auto mix = [](uint32_t p, uint32_t q, float t, int shift) { return ((p >> shift) & 0xff) * (1 - t) + ((q >> shift) & 0xff) * t; };
  const float t = 7.5f / 32 * 4 - 0.5f;
  const uint32_t want = 0xff000000u | static_cast<uint32_t>(lrintf(mix(a, b, t, 16))) << 16 | static_cast<uint32_t>(lrintf(mix(a, b, t, 8))) << 8 |
                        static_cast<uint32_t>(lrintf(mix(a, b, t, 0)));
  CHECK(near(px[0 * 32 + 7], want, 2));
  // Binding a sampled target of the pass, or a mode the device does not offer, fails the submit.
  g::SamplerDesc mirror;
  mirror.address_u = g::AddressMode::MirrorRepeat;
  cb->begin();
  cb->begin_render_pass(pass_of(target));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->bind_texture(0, texture, mirror);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(!f.dev().submit(cb) && f.dev().failure() == GdFailure::TextureRefused);
  cb->begin();
  cb->begin_render_pass(pass_of(target));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->bind_texture(0, target, nearest);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(!f.dev().submit(cb) && f.dev().failure() == GdFailure::BadPass);
  // A draw whose texture unit is not bound.
  cb->begin();
  cb->begin_render_pass(pass_of(target));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(!f.dev().submit(cb) && f.dev().failure() == GdFailure::TextureRefused);
}

// Blending: source-over, custom factors with the constant, a write mask; min / max.
void test_blend() {
  Fixture f;
  g::IImage* target = f.image(32, 32);
  const Vtx v[3] = {{-1, -1, 0, 1, 1, 0, 0, 0.25f}, {3, -1, 0, 1, 1, 0, 0, 0.25f}, {-1, 3, 0, 1, 1, 0, 0, 0.25f}};
  g::IBuffer* vb = f.buffer(v, sizeof(v));
  struct Case {
    g::BlendState blend;
    bool alpha_blend;
    uint32_t want;
  } cases[4];
  // Source over (alpha_blend): 0.25 red over blue (0, 0, 1, 1).
  cases[0].alpha_blend = true;
  cases[0].want = argb(0.25f, 0, 0.75f, 0.25f * 0.25f + 0.75f);
  // ONE * src + CONSTANT_COLOR * dst with constant (0.5, 0.5, 0.5, 1).
  cases[1].blend.custom = cases[1].blend.enable = true;
  cases[1].blend.src_color = g::BlendFactor::One;
  cases[1].blend.dst_color = g::BlendFactor::ConstantColor;
  cases[1].blend.src_alpha = g::BlendFactor::One;
  cases[1].blend.dst_alpha = g::BlendFactor::Zero;
  for (int k = 0; k < 3; ++k) cases[1].blend.constant[k] = 0.5f;
  cases[1].blend.constant[3] = 1;
  cases[1].alpha_blend = false;
  cases[1].want = argb(1, 0, 0.5f, 0.25f);
  // Max of src and dst.
  cases[2].blend.custom = cases[2].blend.enable = true;
  cases[2].blend.color_op = cases[2].blend.alpha_op = g::BlendOp::Max;
  cases[2].alpha_blend = false;
  cases[2].want = argb(1, 0, 1, 1);
  // No blending, only green and alpha written: the red source is not written, blue stays.
  cases[3].blend.custom = true;
  cases[3].blend.write_mask = 0x2 | 0x8;
  cases[3].alpha_blend = false;
  cases[3].want = argb(0, 0, 1, 0.25f);
  for (const Case& c : cases) {
    g::GraphicsPipelineDesc d = f.colour_desc();
    d.blend = c.blend;
    d.alpha_blend = c.alpha_blend;
    g::IPipeline* pipe = f.dev().create_graphics_pipeline(d);
    CHECK(pipe);
    g::ICommandBuffer* cb = f.dev().create_command_buffer();
    cb->begin();
    cb->begin_render_pass(pass_of(target, nullptr, 0, 0, 1, 1));
    cb->bind_pipeline(pipe);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(f.run(cb));
    const std::vector<uint32_t> px = f.pixels(target);
    CHECK(px.size() == 32 * 32 && near(px[16 * 32 + 16], c.want, 2));
    if (px.size() == 32 * 32 && !near(px[16 * 32 + 16], c.want, 2)) printf("  got %08x want %08x\n", px[16 * 32 + 16], c.want);
    f.dev().destroy_command_buffer(cb);
  }
  // Dual-source factors and a second constant colour are refused.
  g::GraphicsPipelineDesc d = f.colour_desc();
  d.blend.custom = d.blend.enable = true;
  d.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(f.dev().create_graphics_pipeline(d) == nullptr);
  d = f.colour_desc();
  d.color_target_count = 2;
  d.independent_blend = true;
  d.blend.custom = d.blend.enable = true;
  d.blend.dst_color = g::BlendFactor::ConstantColor;
  d.target_blend[0] = d.blend;
  d.target_blend[0].constant[0] = 0.75f;
  CHECK(f.dev().create_graphics_pipeline(d) == nullptr);
}

// Two targets of different formats; the second gets the colour's zyxw.
void test_two_targets() {
  Fixture f;
  g::IImage* a = f.image(32, 32, g::Format::B8G8R8A8Unorm);
  g::IImage* b = f.image(32, 32, g::Format::R8G8B8A8Unorm);
  g::GraphicsPipelineDesc d = f.colour_desc(kTwoTargetFs);
  d.color_target_count = 2;
  g::IPipeline* pipe = f.dev().create_graphics_pipeline(d);
  const Vtx v[3] = {{-1, -1, 0, 1, 1, 0.5f, 0, 1}, {3, -1, 0, 1, 1, 0.5f, 0, 1}, {-1, 3, 0, 1, 1, 0.5f, 0, 1}};
  g::IBuffer* vb = f.buffer(v, sizeof(v));
  CHECK(a && b && pipe && vb);
  g::RenderPassBegin p = pass_of(a);
  p.extra_colors[0] = b;
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  cb->begin();
  cb->begin_render_pass(p);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(f.run(cb));
  const std::vector<uint32_t> pa = f.pixels(a), pb = f.pixels(b);
  CHECK(pa.size() == 1024 && pb.size() == 1024);
  if (pa.size() != 1024 || pb.size() != 1024) return;
  CHECK(near(pa[300], argb(1, 0.5f, 0, 1)));
  CHECK(near(pb[300], argb(0, 0.5f, 1, 1)));
  // A pipeline writing two targets in a pass of one is refused at the draw.
  cb->begin();
  cb->begin_render_pass(pass_of(a));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(!f.dev().submit(cb) && f.dev().failure() == GdFailure::BadDraw);
}

// Indexed draws (16- and 32-bit) with a vertex offset, push constants, viewport and scissor.
void test_indexed_constants_viewport() {
  Fixture f;
  g::IImage* target = f.image(32, 32);
  // Four corners of a square, drawn as two triangles by index, starting at vertex 2 (the first two are filler).
  const float corners[6][4] = {{9, 9, 9, 1}, {9, 9, 9, 1}, {-1, -1, 0, 1}, {1, -1, 0, 1}, {1, 1, 0, 1}, {-1, 1, 0, 1}};
  g::IBuffer* vb = f.buffer(corners, sizeof(corners));
  const uint16_t i16[6] = {0, 1, 2, 0, 2, 3};
  const uint32_t i32[6] = {0, 1, 2, 0, 2, 3};
  g::IBuffer* ib16 = f.buffer(i16, sizeof(i16), g::kBufferIndex);
  g::IBuffer* ib32 = f.buffer(i32, sizeof(i32), g::kBufferIndex);
  g::GraphicsPipelineDesc d;
  d.vertex_shader = f.shader(g::ShaderStage::Vertex, kConstVs);
  d.fragment_shader = f.shader(g::ShaderStage::Fragment, kColorFs);
  d.vertex_stride = 16;
  d.attributes[0] = {0, g::VertexFormat::Float4, 0};
  d.attribute_count = 1;
  d.varying_count = 1;
  d.cull_mode = g::CullMode::None;
  g::IPipeline* pipe = f.dev().create_graphics_pipeline(d);
  CHECK(pipe && vb && ib16 && ib32);
  const float constants[8] = {0, 0, 0, 0, 0.5f, 0.25f, 1, 1};   // offset 0, colour (0.5, 0.25, 1, 1)
  for (int width = 0; width < 2; ++width) {
    g::ICommandBuffer* cb = f.dev().create_command_buffer();
    cb->begin();
    cb->begin_render_pass(pass_of(target));
    cb->bind_pipeline(pipe);
    cb->bind_vertex_buffer(vb);
    cb->bind_index_buffer(width ? ib32 : ib16, width ? g::IndexType::Uint32 : g::IndexType::Uint16);
    cb->push_constants(constants, sizeof(constants));
    // The viewport is the right half, the scissor its top half.
    g::Viewport vp;
    vp.x = 16;
    vp.y = 0;
    vp.width = 16;
    vp.height = 32;
    cb->set_viewport(vp);
    cb->set_scissor(g::Rect2D{16, 0, 16, 16});
    cb->draw_indexed(6, 0, 2);
    cb->end_render_pass();
    CHECK(f.run(cb));
    const std::vector<uint32_t> px = f.pixels(target);
    CHECK(px.size() == 1024);
    if (px.size() != 1024) return;
    CHECK(near(px[4 * 32 + 20], argb(0.5f, 0.25f, 1, 1)));
    CHECK(near(px[4 * 32 + 10], argb(0, 0, 0, 1)));    // left of the viewport
    CHECK(near(px[24 * 32 + 20], argb(0, 0, 0, 1)));   // below the scissor
    uint32_t lit = 0;
    for (uint32_t p : px) lit += near(p, argb(0.5f, 0.25f, 1, 1));
    CHECK(lit == 16 * 16);
    f.dev().destroy_command_buffer(cb);
  }
  // An index range past the buffer is refused.
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(target));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->bind_index_buffer(ib16, g::IndexType::Uint16);
  cb->draw_indexed(6, 1);
  cb->end_render_pass();
  CHECK(!f.dev().submit(cb) && f.dev().failure() == GdFailure::BadDraw);
}

// A pass longer than the streams: split over several jobs, the later batches restore what the earlier stored; the result is the same.
void test_split_pass() {
  GdLimits small;
  small.rendering_dwords = 2048;
  small.binning_dwords = 2048;
  Fixture f(~0u, small);
  g::IImage* target = f.image(64, 64);
  g::IPipeline* pipe = f.dev().create_graphics_pipeline(f.colour_desc());
  // 16 thin vertical strips of different colours, each its own draw.
  std::vector<Vtx> v;
  for (int i = 0; i < 16; ++i) {
    const float x0 = -1 + i / 8.0f, x1 = x0 + 1 / 8.0f, c = i / 15.0f;
    v.push_back({x0, -1, 0, 1, c, 1 - c, 0, 1});
    v.push_back({x1, -1, 0, 1, c, 1 - c, 0, 1});
    v.push_back({x0, 1, 0, 1, c, 1 - c, 0, 1});
    v.push_back({x1, -1, 0, 1, c, 1 - c, 0, 1});
    v.push_back({x1, 1, 0, 1, c, 1 - c, 0, 1});
    v.push_back({x0, 1, 0, 1, c, 1 - c, 0, 1});
  }
  g::IBuffer* vb = f.buffer(v.data(), v.size() * sizeof(Vtx));
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(target));
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  for (int i = 0; i < 16; ++i) cb->draw(6, 6 * i);
  cb->end_render_pass();
  CHECK(f.run(cb));
  CHECK(f.dev().jobs_submitted() > 1);
  const std::vector<uint32_t> px = f.pixels(target);
  CHECK(px.size() == 64 * 64);
  if (px.size() != 64 * 64) return;
  bool right = true;
  for (int i = 0; i < 16; ++i) {
    const float c = i / 15.0f;
    right = right && near(px[32 * 64 + 4 * i + 1], argb(c, 1 - c, 0, 1)) && near(px[2 * 64 + 4 * i + 2], argb(c, 1 - c, 0, 1));
  }
  CHECK(right);
}

void test_present() {
  Fixture f;
  g::IImage* shown = f.image(16, 8, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImagePresent);
  std::vector<uint32_t> pixels(16 * 8);
  for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xff000000u | i * 0x010203u;
  CHECK(shown->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  CHECK(!f.dev().present(shown));   // no display yet
  struct Screen final : hardware::IGraphicsProcessingUnit {
    std::vector<uint32_t> got;
    uint32_t presents = 0;
    const char* name() const override { return "screen"; }
    bool initialize() override { return true; }
    void shutdown() override {}
    uint32_t mode_count() const override { return 1; }
    bool mode_info(uint32_t, hardware::DisplayMode*) const override { return false; }
    uint32_t current_mode() const override { return 0; }
    bool set_mode(uint32_t) override { return true; }
    uint32_t width() const override { return 16; }
    uint32_t height() const override { return 8; }
    void put_pixel(uint32_t, uint32_t, uint32_t) override {}
    void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void clear(uint32_t) override {}
    uint32_t glyph_width() const override { return 8; }
    uint32_t glyph_height() const override { return 16; }
    void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
    void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
    void blit(uint32_t, uint32_t, uint32_t w, uint32_t h, const uint32_t* p, uint32_t pitch) override {
      got.clear();
      for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) got.push_back(p[y * pitch + x]);
    }
    void present() override { ++presents; }
  } screen;
  f.dev().set_display(&screen);
  CHECK(f.dev().present(shown) && screen.got == pixels && screen.presents == 1);
  g::IImage* not_shown = f.image(16, 8);
  CHECK(!f.dev().present(not_shown));
}

// What the device does not offer, and objects that are not its own.
void test_refusals() {
  Fixture f;
  g::IImage* target = f.image(32, 32);
  // Images: formats, mip levels, samples, stencil, kinds, sizes, depth usages.
  g::ImageDesc d;
  d.extent = {32, 32};
  d.format = g::Format::R16G16B16A16Float;
  CHECK(f.dev().create_image(d) == nullptr);
  d.format = g::Format::B8G8R8A8Unorm;
  d.mip_levels = 2;
  CHECK(f.dev().create_image(d) == nullptr);
  d.mip_levels = 1;
  d.samples = 4;
  CHECK(f.dev().create_image(d) == nullptr);
  d.samples = 1;
  d.extent = {9000, 4};
  CHECK(f.dev().create_image(d) == nullptr);
  d.extent = {0, 4};
  CHECK(f.dev().create_image(d) == nullptr);
  d.extent = {32, 32};
  d.format = g::Format::D32Float;
  d.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(f.dev().create_image(d) == nullptr);
  d.usage = g::kImageDepthAttachment;
  d.stencil = true;
  CHECK(f.dev().create_image(d) == nullptr);
  // Buffers of other kinds.
  CHECK(f.dev().create_buffer(64, g::kBufferStorage) == nullptr && f.dev().create_buffer(0, g::kBufferVertex) == nullptr);
  // Shaders: no TGSI, a geometry stage, a syntax error (with the compiler's message).
  g::ShaderModuleDesc sd;
  CHECK(f.dev().create_shader_module(sd) == nullptr);
  sd.stage = g::ShaderStage::Geometry;
  sd.tgsi = "GEOM\n0: END\n";
  CHECK(f.dev().create_shader_module(sd) == nullptr);
  sd.stage = g::ShaderStage::Vertex;
  sd.tgsi = "VERT\n0: FROB OUT[0]\n";
  CHECK(f.dev().create_shader_module(sd) == nullptr && std::string(f.dev().last_shader_message()) != "");
  // Pipelines: stencil, multisample, a geometry shader, depth bias, a fill mode, a missing attribute, a non-float vertex format, stages swapped.
  g::GraphicsPipelineDesc base = f.colour_desc();
  g::GraphicsPipelineDesc p = base;
  p.stencil.enable = true;
  CHECK(f.dev().create_graphics_pipeline(p) == nullptr);
  p = base;
  p.multisample = true;
  CHECK(f.dev().create_graphics_pipeline(p) == nullptr);
  p = base;
  p.geometry_shader = base.vertex_shader;
  CHECK(f.dev().create_graphics_pipeline(p) == nullptr);
  p = base;
  p.depth_bias_units = 2;
  CHECK(f.dev().create_graphics_pipeline(p) == nullptr);
  p = base;
  p.fill_mode = g::FillMode::Wireframe;
  CHECK(f.dev().create_graphics_pipeline(p) == nullptr);
  p = base;
  p.attribute_count = 1;
  CHECK(f.dev().create_graphics_pipeline(p) == nullptr);
  p = base;
  p.attributes[1].format = g::VertexFormat::Unorm8x4;
  CHECK(f.dev().create_graphics_pipeline(p) == nullptr);
  p = base;
  std::swap(p.vertex_shader, p.fragment_shader);
  CHECK(f.dev().create_graphics_pipeline(p) == nullptr);
  p = base;
  p.color_target_count = 5;
  CHECK(f.dev().create_graphics_pipeline(p) == nullptr);
  g::IPipeline* pipe = f.dev().create_graphics_pipeline(base);
  CHECK(pipe != nullptr);
  const Vtx v[3] = {{-1, -1, 0, 1, 1, 1, 1, 1}, {1, -1, 0, 1, 1, 1, 1, 1}, {-1, 1, 0, 1, 1, 1, 1, 1}};
  g::IBuffer* vb = f.buffer(v, sizeof(v));
  g::ICommandBuffer* cb = f.dev().create_command_buffer();
  // Lines, instancing, a draw outside a pass, a pass inside a pass, a recording that ends inside a pass, a draw past the vertex buffer.
  struct Bad {
    int kind;
    GdFailure want;
  } bad[] = {{0, GdFailure::Unsupported}, {1, GdFailure::Unsupported}, {2, GdFailure::BadDraw}, {3, GdFailure::BadPass},
             {4, GdFailure::BadPass},     {5, GdFailure::BadDraw},     {6, GdFailure::Unsupported}, {7, GdFailure::BadPass}};
  for (const Bad& b : bad) {
    cb->begin();
    if (b.kind != 2) cb->begin_render_pass(pass_of(target));
    if (b.kind == 3) cb->begin_render_pass(pass_of(target));
    cb->bind_pipeline(pipe);
    cb->bind_vertex_buffer(vb);
    if (b.kind == 0) cb->set_primitive_topology(g::PrimitiveTopology::LineList);
    if (b.kind == 6) cb->begin_occlusion_query(0);
    cb->draw(b.kind == 5 ? 4 : 3, 0, b.kind == 1 ? 2 : 1);
    if (b.kind == 7) {
      g::RenderPassBegin gap = pass_of(target);
      gap.extra_colors[1] = target;   // a gap at extra_colors[0]
      cb->end_render_pass();
      cb->begin_render_pass(gap);
    }
    if (b.kind != 2 && b.kind != 4) cb->end_render_pass();
    const bool done = f.dev().submit(cb);
    CHECK(!done);
    if (f.dev().failure() != b.want) printf("  case %d: %s\n", b.kind, gd_failure_name(f.dev().failure()));
    CHECK(f.dev().failure() == b.want && f.dev().last_submit_failure() != 0);
  }
  // Images of different sizes in one pass; a depth image as colour.
  g::IImage* other = f.image(16, 16);
  g::IImage* depth = f.depth(32, 32);
  g::RenderPassBegin mixed = pass_of(target);
  mixed.extra_colors[0] = other;
  cb->begin();
  cb->begin_render_pass(mixed);
  cb->end_render_pass();
  CHECK(!f.dev().submit(cb) && f.dev().failure() == GdFailure::BadPass);
  cb->begin();
  cb->begin_render_pass(pass_of(depth));
  cb->end_render_pass();
  CHECK(!f.dev().submit(cb) && f.dev().failure() == GdFailure::BadPass);
  // Another device's objects.
  Fixture other_device;
  g::IImage* foreign = other_device.image(32, 32);
  cb->begin();
  cb->begin_render_pass(pass_of(foreign));
  cb->end_render_pass();
  CHECK(!f.dev().submit(cb) && f.dev().failure() == GdFailure::BadPass);
  CHECK(!f.dev().submit(other_device.dev().create_command_buffer()) && f.dev().failure() == GdFailure::NotRecorded);
  CHECK(f.dev().gpu_address(foreign) == 0 && f.dev().gpu_address(target) != 0);
  // After all of it the device still renders.
  cb->begin();
  cb->begin_render_pass(pass_of(target, nullptr, 1, 1, 1, 1));
  cb->end_render_pass();
  CHECK(f.run(cb));
  CHECK(near(f.pixels(target)[33], argb(1, 1, 1, 1)));
}

// Every object goes back to the allocator; initialize() fails cleanly when memory runs out at any allocation.
void test_lifetime() {
  A3xxRig rig;
  AdrenoA3xxGpu gpu;
  CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
  const uint64_t before = (rig.arena.live_device_allocations() + rig.arena.live_heap_allocations());
  {
    AdrenoA3xxGraphicsDevice device(rig.arena, gpu, rig.chip, rig.chip.info->gmem_bytes);
    CHECK(device.initialize());
    g::ImageDesc d;
    d.extent = {32, 32};
    CHECK(device.create_image(d) != nullptr);
    CHECK(device.create_command_buffer() != nullptr);
    CHECK(device.create_buffer(64, g::kBufferVertex) != nullptr);
  }
  CHECK((rig.arena.live_device_allocations() + rig.arena.live_heap_allocations()) == before);
  bool all_failed_cleanly = true;
  for (uint32_t n = 0; n < 40; ++n) {
    rig.arena.fail_after(n);
    AdrenoA3xxGraphicsDevice device(rig.arena, gpu, rig.chip, rig.chip.info->gmem_bytes);
    const bool ok = device.initialize();
    rig.arena.clear_failures();
    if (ok) break;
    all_failed_cleanly = all_failed_cleanly && !device.ready();
  }
  CHECK(all_failed_cleanly && (rig.arena.live_device_allocations() + rig.arena.live_heap_allocations()) == before);
  // A device on a GPU that is not running does not start.
  AdrenoA3xxGpu stopped;
  AdrenoA3xxGraphicsDevice idle(rig.arena, stopped, rig.chip, rig.chip.info->gmem_bytes);
  CHECK(!idle.initialize() && idle.create_command_buffer() == nullptr);
  gpu.stop();
}

}  // namespace

int main() {
  test_info();
  test_clear();
  test_triangle(g::Format::B8G8R8A8Unorm);
  test_triangle(g::Format::R8G8B8A8Unorm);
  test_culling();
  test_depth();
  test_many_bins();
  test_bypass();
  test_texture(g::Format::B8G8R8A8Unorm);
  test_texture(g::Format::R8G8B8A8Unorm);
  test_blend();
  test_two_targets();
  test_indexed_constants_viewport();
  test_split_pass();
  test_present();
  test_refusals();
  test_lifetime();
  if (g_failed) {
    printf("AdrenoA3xxGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxGraphicsDeviceTest: all passed\n");
  return 0;
}
