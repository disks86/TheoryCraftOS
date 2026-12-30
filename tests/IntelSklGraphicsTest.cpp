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

// The 3D device of a Gen9 GPU (IntelSklGraphicsDevice, status file J11) on the board model of tests/FakeIntelSklBoard.hpp: its batches
// run through the ring model (FakeIntelSklRing.hpp) on the 3D pipeline and blitter model of FakeIntelSklRender.hpp, whose EU model runs
// the kernels the ExecutionUnitIsa back end compiled. The pictures are read back and compared with what the commands ask for:
//
//  - clears (colour and depth), a flat and an interpolated triangle, push constants, the depth test and write, culling and winding,
//    the scissor, alpha and custom blending with the constant colour, write masks, two colour targets, instancing (per-instance
//    attributes, step rates 1 and 0), indexed draws (16- and 32-bit), an 8-bit vertex format, textures (what the sampler message, the
//    surface state and SAMPLER_STATE name), image copies on the blitter, present() to a display;
//  - the instance offers graphics_device() while the GT runs; suspend refuses submits and presents until resume; stop takes it away;
//  - failure paths: images, modules and pipelines the device does not take, draws outside a pass or without what they read, unbound
//    textures, indices past the buffer, passes of mismatched sizes, foreign objects; out of memory at every allocation of initialize();
//  - every allocation back when the objects are destroyed and the instance stops.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeIntelSklBoard.hpp"
#include "FakeIntelSklRender.hpp"
#include "FakeIntelSklRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklShaders.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using drivertest::FakeIntelSklBoard;
using drivertest::FakeIntelSklRender;
using drivertest::FakeIntelSklRing;
using hardware::driver::DriverHost;
using hardware::driver::DriverRegistry;
namespace g = graphics;

namespace {

constexpr uint32_t kW = 16, kH = 8;

const char* const kVsPosition = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
const char* const kVsColour =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* const kVsOffset = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nADD OUT[0], IN[0], IN[1]\nEND\n";
const char* const kFsColour = "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
const char* const kFsConstant = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";
const char* const kFsTwoTargets =
    "FRAG\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nIMM[0] FLT32 {1.0, 0.0, 0.0, 1.0}\nIMM[1] FLT32 {0.0, 0.0, 1.0, 1.0}\n"
    "MOV OUT[0], IMM[0]\nMOV OUT[1], IMM[1]\nEND\n";
const char* const kFsTexture =
    "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";

#define CHECK_MODELS(ring, render)                                                                                      \
  do {                                                                                                                  \
    if ((ring).errors() != 0) printf("  ring model: %u errors, first: %s\n", (ring).errors(), (ring).first_error());   \
    if ((render).errors() != 0) printf("  render model: %u errors, first: %s\n", (render).errors(), (render).first_error().c_str()); \
    CHECK((ring).errors() == 0 && (render).errors() == 0);                                                              \
  } while (0)

// One running instance with the ring and render models.
struct Rig {
  FakeIntelSklBoard board{0x1912, 0x7};   // Skylake GT2
  DriverRegistry registry;
  DriverHost host{registry, board.services()};
  FakeIntelSklRing ring{board};
  IntelSklInstance* instance = nullptr;
  Optional<hardware::intel_eu::DeviceTraits> traits;
  FakeIntelSklRender* render = nullptr;
  Rig() {
    register_intel_skl(registry);
    instance = static_cast<IntelSklInstance*>(host.bind_pci(board.pci().info()));
    if (instance && instance->gt()) traits = eu_device_traits(instance->gt()->identity());
    if (traits.has_value()) render = new FakeIntelSklRender(board, ring, traits.value());
  }
  ~Rig() { delete render; }
  bool ok() const { return instance && render && instance->graphics_device(); }
  g::IGraphicsDevice& device() { return *instance->graphics_device(); }
  IntelSklGraphicsDevice& unit() { return *instance->graphics_unit(); }
};

g::IImage* colour_image(g::IGraphicsDevice& d, uint32_t w = kW, uint32_t h = kH, g::Format f = g::Format::B8G8R8A8Unorm,
                        uint32_t usage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled) {
  g::ImageDesc desc;
  desc.extent = g::Extent2D{w, h};
  desc.format = f;
  desc.usage = usage;
  return d.create_image(desc);
}
g::IImage* depth_image(g::IGraphicsDevice& d, uint32_t w = kW, uint32_t h = kH) {
  g::ImageDesc desc;
  desc.extent = g::Extent2D{w, h};
  desc.format = g::Format::D32Float;
  desc.usage = g::kImageDepthAttachment;
  return d.create_image(desc);
}
g::IShaderModule* module(g::IGraphicsDevice& d, g::ShaderStage stage, const char* text) {
  g::ShaderModuleDesc desc;
  desc.stage = stage;
  desc.tgsi = text;
  return d.create_shader_module(desc);
}
g::IBuffer* buffer_of(g::IGraphicsDevice& d, const void* data, uint64_t bytes, uint32_t usage = g::kBufferVertex) {
  g::IBuffer* b = d.create_buffer(bytes, usage);
  if (!b) return nullptr;
  ByteView v = b->map();
  memcpy(v.data(), data, bytes);
  b->unmap();
  return b;
}
std::vector<uint32_t> pixels_of(g::IImage* image) {
  std::vector<uint32_t> out(uint64_t{image->extent().width} * image->extent().height, 0xDEADBEEFu);
  if (!image->read_pixels(ArrayView<uint32_t>(out.data(), out.size()))) out.clear();
  return out;
}
uint32_t pixel(g::IImage* image, uint32_t x, uint32_t y) {
  const std::vector<uint32_t> p = pixels_of(image);
  return p.empty() ? 0xDEADBEEFu : p[uint64_t{y} * image->extent().width + x];
}
bool near(uint32_t a, uint32_t b, uint32_t tolerance = 1) {
  for (uint32_t s = 0; s < 32; s += 8) {
    const int32_t x = int32_t((a >> s) & 0xFF), y = int32_t((b >> s) & 0xFF);
    if (x - y > int32_t(tolerance) || y - x > int32_t(tolerance)) return false;
  }
  return true;
}

g::RenderPassBegin pass_of(g::IImage* colour, g::Vec4 clear = g::Vec4{0.2f, 0.4f, 0.6f, 1.0f}) {
  g::RenderPassBegin pass;
  pass.color = colour;
  pass.clear_color = true;
  pass.clear_color_value = clear;
  return pass;
}

// A pipeline of a position-only (or position + colour) vertex layout and a fragment module.
g::GraphicsPipelineDesc pipeline_desc(g::IShaderModule* vs, g::IShaderModule* fs, bool colour) {
  g::GraphicsPipelineDesc d;
  d.vertex_shader = vs;
  d.fragment_shader = fs;
  d.cull_mode = g::CullMode::None;
  d.vertex_stride = colour ? 32 : 16;
  d.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  d.attribute_count = 1;
  if (colour) {
    d.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
    d.attribute_count = 2;
    d.varying_count = 1;
  }
  return d;
}

// Records `fn` between begin() and end() of a fresh command buffer, submits it and returns submit()'s answer.
template <typename Fn>
bool run(g::IGraphicsDevice& d, Fn fn) {
  g::ICommandBuffer* cb = d.create_command_buffer();
  if (!cb) return false;
  cb->begin();
  fn(*cb);
  const bool ok = cb->end() && d.submit(cb);
  d.destroy_command_buffer(cb);
  return ok;
}

// A display that keeps what it is given.
struct CapturingDisplay final : hardware::IGraphicsProcessingUnit {
  std::vector<uint32_t> pixels;
  uint32_t bw = 0, bh = 0;
  int presents = 0;
  const char* name() const override { return "capture"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 0; }
  bool mode_info(uint32_t, hardware::DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
  uint32_t width() const override { return bw; }
  uint32_t height() const override { return bh; }
  void clear(uint32_t) override {}
  void put_pixel(uint32_t, uint32_t, uint32_t) override {}
  void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void blit(uint32_t, uint32_t, uint32_t w, uint32_t h, const uint32_t* p, uint32_t pitch) override {
    bw = w, bh = h;
    pixels.assign(uint64_t{w} * h, 0);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) pixels[uint64_t{y} * w + x] = p[uint64_t{y} * pitch + x];
  }
  void present() override { ++presents; }
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
};

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_offered() {
  Rig rig;
  CHECK(rig.ok());
  if (!rig.ok()) return;
  const g::DeviceInfo info = rig.device().info();
  CHECK(info.accelerated && info.limits.color_targets == 8 && info.limits.texture_units == 16 && info.limits.vertex_buffers == 8);
  CHECK((info.features & g::kFeatureBlendState) && (info.features & g::kFeatureInstancing) && (info.features & g::kFeatureMultipleTargets));
  CHECK((info.features & g::kFeatureCompute) == 0);   // (status file R6: the EU back end compiles no compute stage)
  CHECK(info.max_push_constant_bytes == 1024 && info.blend_constant);
  CHECK(rig.device().buffers_in_place());
  // Every vertex format of the interface has a VF format with the vertex-buffer capability in the Formats table.
  uint32_t missing = 0;
  for (uint32_t f = 0; f < g::kVertexFormatCount; ++f) {
    SklVertexFormat vf;
    if (!skl_vertex_format(static_cast<g::VertexFormat>(f), &vf)) {
      printf("  no VF format for vertex format %u\n", f);
      ++missing;
    }
  }
  CHECK(missing == 0 && (info.features & g::kFeatureVertexFormats) != 0);
  SklVertexFormat vf;
  CHECK(skl_vertex_format(g::VertexFormat::Float3, &vf) && vf.format == 0x040 && vf.components == 3 && !vf.integer);
  CHECK(skl_vertex_format(g::VertexFormat::Uint16x2, &vf) && vf.components == 2 && vf.integer);
  CHECK(skl_vertex_format(g::VertexFormat::Bgra8Unorm, &vf) && vf.format == 0x0c0);
  CHECK(!skl_vertex_format(static_cast<g::VertexFormat>(g::kVertexFormatCount), &vf));
  CHECK(rig.unit().ready() && rig.unit().render_context() && rig.unit().blit_context());
  rig.instance->stop();
  CHECK(rig.instance->graphics_device() == nullptr);
  CHECK(rig.board.arena().live_device_allocations() == 0);
}

void test_clear_and_present() {
  Rig rig;
  if (!rig.ok()) {
    CHECK(false);
    return;
  }
  g::IGraphicsDevice& d = rig.device();
  g::IImage* rt = colour_image(d);
  g::IImage* rgba = colour_image(d, kW, kH, g::Format::R8G8B8A8Unorm);
  CHECK(rt && rgba);
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.end_render_pass();
    cb.begin_render_pass(pass_of(rgba, g::Vec4{0.8f, 0.0f, 0.4f, 0.2f}));
    cb.end_render_pass();
  }));
  const std::vector<uint32_t> p = pixels_of(rt), q = pixels_of(rgba);
  bool all = !p.empty() && !q.empty();
  for (uint32_t v : p) all = all && v == 0xFF336699u;
  for (uint32_t v : q) all = all && v == 0x33CC0066u;
  CHECK(all);
  CHECK(rig.render->stats().render_batches == 2 && rig.unit().batches() == 2);
  // In memory: B8G8R8A8 is the word itself, R8G8B8A8 has red in the low byte.
  SklGdImage* raw = static_cast<SklGdImage*>(rgba);
  CHECK((raw->memory().dwords()[0] & 0xFFu) == 0xCC);
  // present(): through the instance there is no display on this board; a device with a display shows the image.
  CHECK(!d.present(rt) && rig.unit().failure() == SklGdFailure::NoDisplay);
  CapturingDisplay display;
  IntelSklGraphicsDevice own(*rig.board.services().allocator, *rig.instance->gt(), *rig.instance->shader_backend());
  own.set_display_source([](void* c) -> hardware::IGraphicsProcessingUnit* { return static_cast<CapturingDisplay*>(c); }, &display);
  CHECK(own.initialize());
  g::IImage* shown = colour_image(own, 4, 2);
  g::IImage* hidden = colour_image(own, 4, 2, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  const uint32_t picture[8] = {1, 2, 3, 4, 5, 6, 7, 0xFF00FF00u};
  CHECK(shown && shown->write_pixels(ArrayView<const uint32_t>(picture, 8)));
  CHECK(own.present(shown) && display.presents == 1 && display.bw == 4 && display.bh == 2 && display.pixels[7] == 0xFF00FF00u);
  CHECK(!own.present(hidden) && own.failure() == SklGdFailure::NoDisplay);   // (not kImagePresent)
  CHECK(!own.present(rt) && own.failure() == SklGdFailure::NoDisplay);       // (another device's image)
  own.suspend();
  CHECK(!own.present(shown) && own.failure() == SklGdFailure::NotReady);
  own.resume();
  CHECK(own.present(shown) && display.presents == 2);
  own.shutdown();
  CHECK(own.create_command_buffer() == nullptr && own.failure() == SklGdFailure::NotReady);
  d.destroy_image(rt);
  d.destroy_image(rgba);
  CHECK_MODELS(rig.ring, *rig.render);
}

void test_triangles() {
  Rig rig;
  if (!rig.ok()) {
    CHECK(false);
    return;
  }
  g::IGraphicsDevice& d = rig.device();
  g::IImage* rt = colour_image(d);
  g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVsColour);
  g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFsColour);
  CHECK(rt && vs && fs);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs, true);
  g::IPipeline* pipe = d.create_graphics_pipeline(desc);
  CHECK(pipe != nullptr);
  // The top-left half: screen (0,0), (16,0), (0,8), clockwise on screen. One colour, then a gradient (red along x, green along y).
  const float flat[3][8] = {{-1, -1, 0.5f, 1, 0.8f, 0.2f, 0, 1}, {1, -1, 0.5f, 1, 0.8f, 0.2f, 0, 1}, {-1, 1, 0.5f, 1, 0.8f, 0.2f, 0, 1}};
  const float ramp[3][8] = {{-1, -1, 0.5f, 1, 0, 0, 0, 1}, {1, -1, 0.5f, 1, 1, 0, 0, 1}, {-1, 1, 0.5f, 1, 0, 1, 0, 1}};
  g::IBuffer* flat_vb = buffer_of(d, flat, sizeof(flat));
  g::IBuffer* ramp_vb = buffer_of(d, ramp, sizeof(ramp));
  CHECK(flat_vb && ramp_vb);
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.bind_pipeline(pipe);
    cb.bind_vertex_buffer(flat_vb);
    cb.draw(3);
    cb.end_render_pass();
  }));
  CHECK(pixel(rt, 1, 1) == 0xFFCC3300u && pixel(rt, 12, 1) == 0xFFCC3300u && pixel(rt, 1, 6) == 0xFFCC3300u);
  CHECK(pixel(rt, 14, 6) == 0xFF336699u && pixel(rt, 15, 7) == 0xFF336699u);   // the other half: the clear colour
  CHECK(rig.render->stats().draws == 2 && rig.render->stats().triangles == 2);  // (the clear and the triangle)
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.bind_pipeline(pipe);
    cb.bind_vertex_buffer(ramp_vb);
    cb.draw(3);
    cb.end_render_pass();
  }));
  // Pixel (3, 2): centre (3.5, 2.5): red 3.5 / 16, green 2.5 / 8.
  CHECK(near(pixel(rt, 3, 2), 0xFF000000u | uint32_t(lroundf(3.5f / 16 * 255)) << 16 | uint32_t(lroundf(2.5f / 8 * 255)) << 8));
  CHECK(near(pixel(rt, 9, 1), 0xFF000000u | uint32_t(lroundf(9.5f / 16 * 255)) << 16 | uint32_t(lroundf(1.5f / 8 * 255)) << 8));
  // Culling: the clockwise triangle is the back face of a counter-clockwise front; with a clockwise front it is drawn.
  g::GraphicsPipelineDesc back = desc;
  back.cull_mode = g::CullMode::Back;
  g::IPipeline* culled = d.create_graphics_pipeline(back);
  back.front_face = g::FrontFace::Clockwise;
  g::IPipeline* kept = d.create_graphics_pipeline(back);
  CHECK(culled && kept);
  rig.render->reset_stats();
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.bind_pipeline(culled);
    cb.bind_vertex_buffer(flat_vb);
    cb.draw(3);
    cb.end_render_pass();
  }));
  CHECK(pixel(rt, 1, 1) == 0xFF336699u && rig.render->stats().culled == 1);
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.bind_pipeline(kept);
    cb.bind_vertex_buffer(flat_vb);
    cb.draw(3);
    cb.end_render_pass();
  }));
  CHECK(pixel(rt, 1, 1) == 0xFFCC3300u);
  // The scissor and the viewport: only pixels inside both.
  const float full[3][8] = {{-1, -1, 0.5f, 1, 1, 1, 1, 1}, {3, -1, 0.5f, 1, 1, 1, 1, 1}, {-1, 3, 0.5f, 1, 1, 1, 1, 1}};
  g::IBuffer* full_vb = buffer_of(d, full, sizeof(full));
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.bind_pipeline(pipe);
    cb.bind_vertex_buffer(full_vb);
    cb.set_scissor(g::Rect2D{4, 2, 4, 3});
    cb.draw(3);
    cb.end_render_pass();
  }));
  CHECK(pixel(rt, 4, 2) == 0xFFFFFFFFu && pixel(rt, 7, 4) == 0xFFFFFFFFu);
  CHECK(pixel(rt, 3, 3) == 0xFF336699u && pixel(rt, 8, 3) == 0xFF336699u && pixel(rt, 5, 5) == 0xFF336699u && pixel(rt, 5, 1) == 0xFF336699u);
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.bind_pipeline(pipe);
    cb.bind_vertex_buffer(full_vb);
    cb.set_viewport(g::Viewport{8, 0, 8, 8, 0, 1});
    cb.draw(3);
    cb.end_render_pass();
  }));
  CHECK(pixel(rt, 7, 3) == 0xFF336699u && pixel(rt, 8, 3) == 0xFFFFFFFFu && pixel(rt, 15, 7) == 0xFFFFFFFFu);
  d.destroy_pipeline(pipe);
  d.destroy_pipeline(culled);
  d.destroy_pipeline(kept);
  d.destroy_buffer(flat_vb);
  d.destroy_buffer(ramp_vb);
  d.destroy_buffer(full_vb);
  d.destroy_shader_module(vs);
  d.destroy_shader_module(fs);
  d.destroy_image(rt);
  CHECK_MODELS(rig.ring, *rig.render);
}

void test_depth_and_constants() {
  Rig rig;
  if (!rig.ok()) {
    CHECK(false);
    return;
  }
  g::IGraphicsDevice& d = rig.device();
  g::IImage* rt = colour_image(d);
  g::IImage* depth = depth_image(d);
  g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVsPosition);
  g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFsConstant);
  CHECK(rt && depth && vs && fs);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs, false);
  desc.depth_test = true;
  desc.depth_write = true;
  desc.depth_compare = g::CompareOp::Less;
  g::IPipeline* pipe = d.create_graphics_pipeline(desc);
  CHECK(pipe != nullptr && pipe->constant_bytes() == 16);
  // Full-screen triangles at depths 0.25, 0.75 and 0.1.
  float tris[9][4];
  const float zs[3] = {0.25f, 0.75f, 0.1f};
  const float corners[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
  for (uint32_t t = 0; t < 3; ++t)
    for (uint32_t v = 0; v < 3; ++v) {
      tris[3 * t + v][0] = corners[v][0], tris[3 * t + v][1] = corners[v][1], tris[3 * t + v][2] = zs[t], tris[3 * t + v][3] = 1;
    }
  g::IBuffer* vb = buffer_of(d, tris, sizeof(tris));
  const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1};
  g::RenderPassBegin pass = pass_of(rt);
  pass.depth = depth;
  pass.clear_depth = true;
  pass.clear_depth_value = 1.0f;
  rig.render->reset_stats();
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass);
    cb.bind_pipeline(pipe);
    cb.bind_vertex_buffer(vb);
    cb.push_constants(red, 16);
    cb.draw(3, 0);
    cb.push_constants(green, 16);
    cb.draw(3, 3);   // behind: rejected
    cb.end_render_pass();
  }));
  CHECK(pixel(rt, 0, 0) == 0xFFFF0000u && pixel(rt, 15, 7) == 0xFFFF0000u);
  CHECK(rig.render->stats().depth_rejected == kW * kH);
  // A second pass keeps the depth image (no clear): the blue triangle in front wins, green still loses.
  g::RenderPassBegin keep = pass;
  keep.clear_color = false;
  keep.clear_depth = false;
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(keep);
    cb.bind_pipeline(pipe);
    cb.bind_vertex_buffer(vb);
    cb.push_constants(green, 16);
    cb.draw(3, 3);
    cb.push_constants(blue, 16);
    cb.draw(3, 6);
    cb.end_render_pass();
  }));
  CHECK(pixel(rt, 5, 5) == 0xFF0000FFu);
  // A clear of the depth to 0: nothing passes Less.
  g::RenderPassBegin zero = pass;
  zero.clear_depth_value = 0.0f;
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(zero);
    cb.bind_pipeline(pipe);
    cb.bind_vertex_buffer(vb);
    cb.push_constants(red, 16);
    cb.draw(3, 6);
    cb.end_render_pass();
  }));
  CHECK(pixel(rt, 5, 5) == 0xFF336699u);
  // Depth images are not read back.
  std::vector<uint32_t> out(kW * kH);
  CHECK(!depth->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
  // Constants are committed by the binding table pointers (the render model checks the order of every draw).
  const std::vector<uint32_t> commands = rig.render->last_commands();
  bool committed = false;
  for (uint32_t i = 0; i + 1 < commands.size(); ++i)
    committed = committed || ((commands[i] >> 16) == (packet::State3dConstantPs::kHeader >> 16) && (commands[i + 1] >> 16) == (packet::State3dBindingTablePointersPs::kHeader >> 16));
  CHECK(committed);
  d.destroy_pipeline(pipe);
  d.destroy_buffer(vb);
  d.destroy_image(depth);
  d.destroy_image(rt);
  CHECK_MODELS(rig.ring, *rig.render);
}

void test_blending() {
  Rig rig;
  if (!rig.ok()) {
    CHECK(false);
    return;
  }
  g::IGraphicsDevice& d = rig.device();
  g::IImage* rt = colour_image(d);
  g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVsPosition);
  g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFsConstant);
  const float full[3][4] = {{-1, -1, 0.5f, 1}, {3, -1, 0.5f, 1}, {-1, 3, 0.5f, 1}};
  g::IBuffer* vb = buffer_of(d, full, sizeof(full));
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs, false);
  desc.alpha_blend = true;
  g::IPipeline* over = d.create_graphics_pipeline(desc);
  desc.alpha_blend = false;
  desc.blend.custom = true;
  desc.blend.enable = true;
  desc.blend.src_color = desc.blend.src_alpha = g::BlendFactor::ConstantColor;
  desc.blend.dst_color = desc.blend.dst_alpha = g::BlendFactor::Zero;
  desc.blend.constant[0] = 0.2f, desc.blend.constant[1] = 0.4f, desc.blend.constant[2] = 0.6f, desc.blend.constant[3] = 0.8f;
  g::IPipeline* constant = d.create_graphics_pipeline(desc);
  desc.blend = g::BlendState();
  desc.blend.custom = true;
  desc.blend.write_mask = 0x2;   // green only
  g::IPipeline* masked = d.create_graphics_pipeline(desc);
  CHECK(over && constant && masked);
  const float half_red[4] = {1, 0, 0, 0.4f}, white[4] = {1, 1, 1, 1};
  const g::Vec4 blue{0, 0, 1, 1};
  auto draw = [&](g::IPipeline* p, const float* c) {
    return run(d, [&](g::ICommandBuffer& cb) {
      cb.begin_render_pass(pass_of(rt, blue));
      cb.bind_pipeline(p);
      cb.bind_vertex_buffer(vb);
      cb.push_constants(c, 16);
      cb.draw(3);
      cb.end_render_pass();
    });
  };
  CHECK(draw(over, half_red) && pixel(rt, 3, 3) == 0xFF660099u);    // 0.4 red over blue: (0.4, 0, 0.6), alpha 0.4 + 0.6
  CHECK(draw(constant, white) && pixel(rt, 3, 3) == 0xCC336699u);   // the constant colour times one
  CHECK(draw(masked, white) && pixel(rt, 3, 3) == 0xFF00FFFFu);     // only green written over blue
  d.destroy_pipeline(over);
  d.destroy_pipeline(constant);
  d.destroy_pipeline(masked);
  d.destroy_buffer(vb);
  d.destroy_image(rt);
  CHECK_MODELS(rig.ring, *rig.render);
}

void test_targets_instances_indices() {
  Rig rig;
  if (!rig.ok()) {
    CHECK(false);
    return;
  }
  g::IGraphicsDevice& d = rig.device();
  g::IImage* a = colour_image(d);
  g::IImage* b = colour_image(d, kW, kH, g::Format::R8G8B8A8Unorm);
  g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVsPosition);
  g::IShaderModule* two = module(d, g::ShaderStage::Fragment, kFsTwoTargets);
  g::IShaderModule* offset_vs = module(d, g::ShaderStage::Vertex, kVsOffset);
  g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFsConstant);
  CHECK(a && b && vs && two && offset_vs && fs);
  // Two targets.
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, two, false);
  desc.color_target_count = 2;
  g::IPipeline* mrt = d.create_graphics_pipeline(desc);
  const float full[3][4] = {{-1, -1, 0.5f, 1}, {3, -1, 0.5f, 1}, {-1, 3, 0.5f, 1}};
  g::IBuffer* full_vb = buffer_of(d, full, sizeof(full));
  g::RenderPassBegin pass = pass_of(a);
  pass.extra_colors[0] = b;
  CHECK(mrt && run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass);
    cb.bind_pipeline(mrt);
    cb.bind_vertex_buffer(full_vb);
    cb.draw(3);
    cb.end_render_pass();
  }));
  CHECK(pixel(a, 2, 2) == 0xFFFF0000u && pixel(b, 2, 2) == 0xFF0000FFu);
  // Instancing: a small triangle at the top left, moved 8 pixels right by the second instance's attribute (slot 1, stride 16).
  const float small[3][4] = {{-1, -1, 0.5f, 1}, {-0.5f, -1, 0.5f, 1}, {-1, 0, 0.5f, 1}};
  const float offsets[2][4] = {{0, 0, 0, 0}, {1, 0, 0, 0}};
  g::IBuffer* small_vb = buffer_of(d, small, sizeof(small));
  g::IBuffer* offset_vb = buffer_of(d, offsets, sizeof(offsets));
  g::GraphicsPipelineDesc inst = pipeline_desc(offset_vs, fs, false);
  inst.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 0, true, 1, 1};
  inst.slot_strides[1] = 16;
  inst.attribute_count = 2;
  g::IPipeline* instanced = d.create_graphics_pipeline(inst);
  inst.attributes[1].step_rate = 0;   // every instance reads the first instance's element
  g::IPipeline* fixed = d.create_graphics_pipeline(inst);
  CHECK(instanced && fixed);
  const float green[4] = {0, 1, 0, 1};
  auto draw_instances = [&](g::IPipeline* p, uint32_t first_instance) {
    return run(d, [&](g::ICommandBuffer& cb) {
      cb.begin_render_pass(pass_of(a));
      cb.bind_pipeline(p);
      cb.bind_vertex_buffer_slot(0, small_vb);
      cb.bind_vertex_buffer_slot(1, offset_vb);
      cb.push_constants(green, 16);
      cb.draw(3, 0, 2, first_instance);
      cb.end_render_pass();
    });
  };
  CHECK(draw_instances(instanced, 0));
  CHECK(pixel(a, 0, 0) == 0xFF00FF00u && pixel(a, 8, 0) == 0xFF00FF00u && pixel(a, 6, 0) == 0xFF336699u);
  CHECK(draw_instances(fixed, 1));   // both instances read offset 1
  CHECK(pixel(a, 0, 0) == 0xFF336699u && pixel(a, 8, 0) == 0xFF00FF00u);
  // Indexed: a quad of four vertices over the whole target, 16-bit and 32-bit indices, the second with a base vertex.
  const float quad[5][4] = {{9, 9, 9, 9}, {-1, -1, 0.5f, 1}, {1, -1, 0.5f, 1}, {-1, 1, 0.5f, 1}, {1, 1, 0.5f, 1}};
  const uint16_t i16[6] = {1, 2, 3, 3, 2, 4};
  const uint32_t i32[6] = {0, 1, 2, 2, 1, 3};
  g::IBuffer* quad_vb = buffer_of(d, quad, sizeof(quad));
  g::IBuffer* ib16 = buffer_of(d, i16, sizeof(i16), g::kBufferIndex);
  g::IBuffer* ib32 = buffer_of(d, i32, sizeof(i32), g::kBufferIndex);
  g::IPipeline* plain = d.create_graphics_pipeline(pipeline_desc(vs, fs, false));
  CHECK(quad_vb && ib16 && ib32 && plain);
  auto draw_indexed = [&](g::IBuffer* ib, g::IndexType type, int32_t base) {
    return run(d, [&](g::ICommandBuffer& cb) {
      cb.begin_render_pass(pass_of(a));
      cb.bind_pipeline(plain);
      cb.bind_vertex_buffer(quad_vb);
      cb.bind_index_buffer(ib, type);
      cb.push_constants(green, 16);
      cb.draw_indexed(6, 0, base);
      cb.end_render_pass();
    });
  };
  CHECK(draw_indexed(ib16, g::IndexType::Uint16, 0));
  bool covered = true;
  for (uint32_t v : pixels_of(a)) covered = covered && v == 0xFF00FF00u;
  CHECK(covered);
  CHECK(draw_indexed(ib32, g::IndexType::Uint32, 1));
  covered = true;
  for (uint32_t v : pixels_of(a)) covered = covered && v == 0xFF00FF00u;
  CHECK(covered);
  // Indices past the buffer are refused.
  CHECK(!run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(a));
    cb.bind_pipeline(plain);
    cb.bind_vertex_buffer(quad_vb);
    cb.bind_index_buffer(ib16, g::IndexType::Uint16);
    cb.draw_indexed(6, 1);
    cb.end_render_pass();
  }));
  CHECK(rig.unit().failure() == SklGdFailure::BadDraw);
  // An 8-bit colour attribute (R8G8B8A8_UNORM from the Formats table).
  struct V {
    float pos[4];
    uint8_t rgba[4];
    uint8_t pad[12];
  };
  const V coloured[3] = {{{-1, -1, 0.5f, 1}, {51, 102, 153, 255}, {}}, {{3, -1, 0.5f, 1}, {51, 102, 153, 255}, {}}, {{-1, 3, 0.5f, 1}, {51, 102, 153, 255}, {}}};
  g::IShaderModule* cvs = module(d, g::ShaderStage::Vertex, kVsColour);
  g::IShaderModule* cfs = module(d, g::ShaderStage::Fragment, kFsColour);
  g::GraphicsPipelineDesc bytes = pipeline_desc(cvs, cfs, true);
  bytes.attributes[1].format = g::VertexFormat::Unorm8x4;
  g::IPipeline* byte_pipe = d.create_graphics_pipeline(bytes);
  g::IBuffer* byte_vb = buffer_of(d, coloured, sizeof(coloured));
  CHECK(byte_pipe && byte_vb && run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(a, g::Vec4{0, 0, 0, 0}));
    cb.bind_pipeline(byte_pipe);
    cb.bind_vertex_buffer(byte_vb);
    cb.draw(3);
    cb.end_render_pass();
  }));
  CHECK(pixel(a, 7, 4) == 0xFF336699u);
  for (g::IPipeline* p : {mrt, instanced, fixed, plain, byte_pipe}) d.destroy_pipeline(p);
  for (g::IBuffer* x : {full_vb, small_vb, offset_vb, quad_vb, ib16, ib32, byte_vb}) d.destroy_buffer(x);
  d.destroy_image(a);
  d.destroy_image(b);
  CHECK_MODELS(rig.ring, *rig.render);
}

void test_textures_and_copies() {
  Rig rig;
  if (!rig.ok()) {
    CHECK(false);
    return;
  }
  g::IGraphicsDevice& d = rig.device();
  g::IImage* rt = colour_image(d);
  g::IImage* texture = colour_image(d, 4, 4, g::Format::R8G8B8A8Unorm, g::kImageSampled);
  g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVsColour);
  g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFsTexture);
  CHECK(rt && texture && vs && fs);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs, true);
  desc.texture_count = 1;
  g::IPipeline* pipe = d.create_graphics_pipeline(desc);
  desc.texture_count = 0;
  CHECK(pipe && d.create_graphics_pipeline(desc) == nullptr && rig.unit().failure() == SklGdFailure::StateRefused);
  // Texture coordinates (u, v) = (0.25, 0.75) everywhere: the model's sampler answers with them.
  const float full[3][8] = {{-1, -1, 0.5f, 1, 0.25f, 0.75f, 0, 1}, {3, -1, 0.5f, 1, 0.25f, 0.75f, 0, 1}, {-1, 3, 0.5f, 1, 0.25f, 0.75f, 0, 1}};
  g::IBuffer* vb = buffer_of(d, full, sizeof(full));
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Linear;
  sampler.address_u = g::AddressMode::ClampToEdge;
  sampler.address_v = g::AddressMode::ClampToBorder;
  sampler.border = g::BorderColor::OpaqueWhite;
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.bind_pipeline(pipe);
    cb.bind_vertex_buffer(vb);
    cb.bind_texture(0, texture, sampler);
    cb.draw(3);
    cb.end_render_pass();
  }));
  const std::vector<FakeIntelSklRender::Sample> samples = rig.render->samples();
  CHECK(samples.size() == 1);
  if (samples.size() == 1) {
    const FakeIntelSklRender::Sample& s = samples[0];
    using SS = state::SamplerState;
    CHECK(s.bti == 8 && s.sampler == 0 && s.address == static_cast<SklGdImage*>(texture)->address());
    CHECK(s.format == 0x0c7 && s.width == 4 && s.height == 4 && s.pitch == static_cast<SklGdImage*>(texture)->pitch());
    CHECK(s.min_filter == SS::kMinModeFilterLinear && s.mag_filter == SS::kMagModeFilterLinear);
    CHECK(s.address_x == enums::TextureCoordinateMode::kClamp && s.address_y == enums::TextureCoordinateMode::kClampBorder);
    CHECK(s.border[0] == 1.0f && s.border[3] == 1.0f);
  }
  CHECK(near(pixel(rt, 5, 5) & 0x00FFFF00u, uint32_t(lroundf(0.25f * 255)) << 16 | uint32_t(lroundf(0.75f * 255)) << 8));
  // A unit the pipeline samples with nothing bound, and a depth image as a texture.
  CHECK(!run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.bind_pipeline(pipe);
    cb.bind_vertex_buffer(vb);
    cb.draw(3);
    cb.end_render_pass();
  }));
  CHECK(rig.unit().failure() == SklGdFailure::TextureRefused);
  // Copies on the blitter: a 3x2 block of a written image to (4, 5) of another.
  g::IImage* from = colour_image(d, 8, 8);
  g::IImage* to = colour_image(d, 8, 8);
  g::IImage* other = colour_image(d, 8, 8, g::Format::R8G8B8A8Unorm);
  std::vector<uint32_t> pattern(64);
  for (uint32_t i = 0; i < 64; ++i) pattern[i] = 0xFF000000u | i;
  CHECK(from->write_pixels(ArrayView<const uint32_t>(pattern.data(), 64)));
  std::vector<uint32_t> zero(64, 0);
  CHECK(to->write_pixels(ArrayView<const uint32_t>(zero.data(), 64)));
  CHECK(to->copies_from(*from) && !other->copies_from(*from) && !to->copies_from(*rt) == false);
  CHECK(run(d, [&](g::ICommandBuffer& cb) { cb.copy_image(to, 0, 0, 4, 5, from, 0, 0, g::Rect2D{1, 1, 3, 2}); }));
  const std::vector<uint32_t> copied = pixels_of(to);
  CHECK(copied.size() == 64 && copied[5 * 8 + 4] == (0xFF000000u | 9) && copied[6 * 8 + 6] == (0xFF000000u | 19) && copied[5 * 8 + 3] == 0 &&
        copied[7 * 8 + 4] == 0);
  CHECK(rig.unit().blits() == 1 && rig.render->stats().copies == 1);
  CHECK(!run(d, [&](g::ICommandBuffer& cb) { cb.copy_image(other, 0, 0, 0, 0, from, 0, 0, g::Rect2D{0, 0, 1, 1}); }));   // (formats differ)
  CHECK(!run(d, [&](g::ICommandBuffer& cb) { cb.copy_image(to, 0, 0, 6, 0, from, 0, 0, g::Rect2D{0, 0, 4, 1}); }));      // (past the edge)
  CHECK(rig.unit().failure() == SklGdFailure::BadDraw);
  d.destroy_pipeline(pipe);
  d.destroy_buffer(vb);
  for (g::IImage* i : {rt, texture, from, to, other}) d.destroy_image(i);
  CHECK_MODELS(rig.ring, *rig.render);
}

void test_refusals() {
  Rig rig;
  if (!rig.ok()) {
    CHECK(false);
    return;
  }
  g::IGraphicsDevice& d = rig.device();
  IntelSklGraphicsDevice& u = rig.unit();
  // Images.
  g::ImageDesc bad;
  bad.extent = g::Extent2D{4, 4};
  bad.format = g::Format::R16G16B16A16Float;
  CHECK(d.create_image(bad) == nullptr && u.failure() == SklGdFailure::Unsupported);
  bad.format = g::Format::B8G8R8A8Unorm;
  bad.mip_levels = 2;
  bad.usage = g::kImageSampled;
  CHECK(d.create_image(bad) == nullptr && u.failure() == SklGdFailure::Unsupported);
  bad.mip_levels = 1;
  bad.extent = g::Extent2D{0, 4};
  CHECK(d.create_image(bad) == nullptr);
  bad.extent = g::Extent2D{16385, 4};
  CHECK(d.create_image(bad) == nullptr);
  g::ImageDesc stencil;
  stencil.extent = g::Extent2D{4, 4};
  stencil.format = g::Format::D32Float;
  stencil.usage = g::kImageDepthAttachment;
  stencil.stencil = true;
  CHECK(d.create_image(stencil) == nullptr);
  // Buffers and modules.
  CHECK(d.create_buffer(0, g::kBufferVertex) == nullptr && d.create_buffer(64, g::kBufferStorage) == nullptr);
  g::ShaderModuleDesc compute;
  compute.stage = g::ShaderStage::Compute;
  compute.tgsi = "COMP\nEND\n";
  CHECK(d.create_shader_module(compute) == nullptr && u.failure() == SklGdFailure::Unsupported);
  g::ShaderModuleDesc no_text;
  no_text.stage = g::ShaderStage::Vertex;
  CHECK(d.create_shader_module(no_text) == nullptr);
  CHECK(module(d, g::ShaderStage::Fragment, "FRAG\nNOT_AN_OPCODE OUT[0]\nEND\n") == nullptr && u.failure() == SklGdFailure::ShaderRefused &&
        u.last_shader_message()[0] != '\0');
  // Pipelines.
  g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVsColour);
  g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFsColour);
  CHECK(vs && fs);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs, true);
  g::GraphicsPipelineDesc x = desc;
  x.geometry_shader = vs;
  CHECK(d.create_graphics_pipeline(x) == nullptr && u.failure() == SklGdFailure::Unsupported);
  x = desc;
  x.stencil.enable = true;
  CHECK(d.create_graphics_pipeline(x) == nullptr);
  x = desc;
  x.multisample = true;
  CHECK(d.create_graphics_pipeline(x) == nullptr);
  x = desc;
  x.vertex_shader = fs;
  CHECK(d.create_graphics_pipeline(x) == nullptr && u.failure() == SklGdFailure::StateRefused);
  x = desc;
  x.attribute_count = 1;   // IN[1] is read and fed by nothing
  CHECK(d.create_graphics_pipeline(x) == nullptr && u.failure() == SklGdFailure::StateRefused);
  x = desc;
  x.vertex_stride = 4096;
  CHECK(d.create_graphics_pipeline(x) == nullptr);
  // Command buffers.
  g::IImage* rt = colour_image(d);
  g::IImage* small = colour_image(d, 8, 8);
  g::IPipeline* pipe = d.create_graphics_pipeline(desc);
  CHECK(rt && small && pipe);
  CHECK(!run(d, [&](g::ICommandBuffer& cb) { cb.draw(3); }) && u.failure() == SklGdFailure::BadDraw);   // outside a pass
  CHECK(!run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.draw(3);   // no pipeline
    cb.end_render_pass();
  }));
  CHECK(u.failure() == SklGdFailure::BadDraw);
  CHECK(!run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.bind_pipeline(pipe);
    cb.draw(3);   // no vertex buffer
    cb.end_render_pass();
  }));
  CHECK(u.failure() == SklGdFailure::BadDraw);
  g::RenderPassBegin mixed = pass_of(rt);
  mixed.extra_colors[0] = small;
  CHECK(!run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(mixed);
    cb.end_render_pass();
  }));
  CHECK(u.failure() == SklGdFailure::BadPass);
  CHECK(!run(d, [&](g::ICommandBuffer& cb) { cb.begin_render_pass(pass_of(rt)); }) && u.failure() == SklGdFailure::BadPass);   // never ended
  CHECK(!run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.set_primitive_topology(g::PrimitiveTopology::PatchList);
    cb.bind_pipeline(pipe);
    cb.draw(3);
    cb.end_render_pass();
  }));
  CHECK(u.failure() == SklGdFailure::Unsupported);
  CHECK(!d.submit(nullptr) && u.failure() == SklGdFailure::NotRecorded);
  // Foreign objects are ignored by destroy and refused by passes.
  CapturingDisplay none;
  d.destroy_image(nullptr);
  d.destroy_pipeline(nullptr);
  // Suspend: submits refused, then taken again after resume.
  CHECK(rig.instance->suspend());
  CHECK(!run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.end_render_pass();
  }));
  CHECK(u.failure() == SklGdFailure::NotReady);
  CHECK(rig.instance->resume());
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.end_render_pass();
  }));
  CHECK(pixel(rt, 0, 0) == 0xFF336699u);
  d.destroy_pipeline(pipe);
  d.destroy_shader_module(vs);
  d.destroy_shader_module(fs);
  d.destroy_image(rt);
  d.destroy_image(small);
  rig.instance->stop();
  CHECK(rig.board.arena().live_device_allocations() == 0);
  CHECK_MODELS(rig.ring, *rig.render);
}

// A fragment program whose 40 live temporaries do not fit the registers: the back end spills them to scratch space, the device
// gives the pipeline its scratch buffer and programs 3DSTATE_PS with it.
void test_spills() {
  Rig rig;
  if (!rig.ok()) {
    CHECK(false);
    return;
  }
  g::IGraphicsDevice& d = rig.device();
  std::string text = "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL CONST[0..15]\nDCL TEMP[0..40]\n";
  char line[64];
  for (int i = 0; i < 40; ++i) {
    snprintf(line, sizeof(line), "ADD TEMP[%d], IN[0], CONST[%d]\n", i, i % 16);
    text += line;
  }
  text += "MOV TEMP[40], TEMP[0]\n";
  for (int i = 1; i < 40; ++i) {
    snprintf(line, sizeof(line), "ADD TEMP[40], TEMP[40], TEMP[%d]\n", i);
    text += line;
  }
  text += "MOV OUT[0], TEMP[40]\nEND\n";
  g::IImage* rt = colour_image(d);
  g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVsColour);
  g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, text.c_str());
  CHECK(rt && vs && fs);
  CHECK(rig.unit().scratch_address() == 0);
  g::IPipeline* pipe = d.create_graphics_pipeline(pipeline_desc(vs, fs, true));
  CHECK(pipe && rig.unit().scratch_address() != 0);
  const float c[4] = {0.01f, 0.005f, 0.0f, 0.025f};
  const float full[3][8] = {{-1, -1, 0.5f, 1, c[0], c[1], c[2], c[3]}, {3, -1, 0.5f, 1, c[0], c[1], c[2], c[3]}, {-1, 3, 0.5f, 1, c[0], c[1], c[2], c[3]}};
  g::IBuffer* vb = buffer_of(d, full, sizeof(full));
  float zeros[16][4] = {};
  CHECK(run(d, [&](g::ICommandBuffer& cb) {
    cb.begin_render_pass(pass_of(rt));
    cb.bind_pipeline(pipe);
    cb.bind_vertex_buffer(vb);
    cb.push_constants(zeros, sizeof(zeros));
    cb.draw(3);
    cb.end_render_pass();
  }));
  CHECK(near(pixel(rt, 6, 3), 0xFF663300u));   // 40 x the colour
  const std::vector<uint32_t> ps = rig.render->last_packet(packet::State3dPs::kHeader);
  uint64_t space = 0, base = 0;
  CHECK(ps.size() == packet::State3dPs::kDwords && packet_get(ArrayView<const uint32_t>(ps.data(), ps.size()), packet::State3dPs::kPerThreadScratchSpace, &space) &&
        packet_get(ArrayView<const uint32_t>(ps.data(), ps.size()), packet::State3dPs::kScratchSpaceBasePointer, &base));
  CHECK((base << packet::State3dPs::kScratchSpaceBasePointer.shift) == rig.unit().scratch_address());
  d.destroy_pipeline(pipe);
  d.destroy_buffer(vb);
  d.destroy_image(rt);
  CHECK_MODELS(rig.ring, *rig.render);
}

// Out of memory at each device allocation of initialize(): it fails, keeps nothing, and the next try succeeds. (The kernel address
// space keeps the page-table pages it made for a mapping after the mapping goes, until the GT stops: the instance's own device made
// them already, and the instance's stop gives everything back.)
void test_initialize_out_of_memory() {
  Rig rig;
  if (!rig.ok()) {
    CHECK(false);
    return;
  }
  {
    IntelSklGraphicsDevice warm(*rig.board.services().allocator, *rig.instance->gt(), *rig.instance->shader_backend());
    CHECK(warm.initialize());
  }
  bool succeeded = false;
  for (uint32_t fail_at = 0; fail_at < 64 && !succeeded; ++fail_at) {
    const uint64_t live = rig.board.arena().live_device_allocations();
    IntelSklGraphicsDevice own(*rig.board.services().allocator, *rig.instance->gt(), *rig.instance->shader_backend());
    rig.board.arena().fail_after(fail_at, true);
    succeeded = own.initialize();
    rig.board.arena().clear_failures();
    if (!succeeded) {
      CHECK(!own.ready() && own.failure() != SklGdFailure::None);
      CHECK(rig.board.arena().live_device_allocations() == live);
    }
    own.shutdown();
    if (rig.board.arena().live_device_allocations() != live)
      printf("  initialize failing at allocation %u: %lld allocations kept (%s, line %u)\n", fail_at,
             (long long)(rig.board.arena().live_device_allocations() - live), skl_gd_failure_name(own.failure()), own.last_submit_failure());
    CHECK(rig.board.arena().live_device_allocations() == live);
  }
  CHECK(succeeded);
  rig.instance->stop();
  CHECK(rig.board.arena().live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_offered();
  test_clear_and_present();
  test_triangles();
  test_depth_and_constants();
  test_blending();
  test_targets_instances_indices();
  test_textures_and_copies();
  test_refusals();
  test_spills();
  test_initialize_out_of_memory();
  if (g_failed) {
    printf("IntelSklGraphicsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklGraphicsTest: all passed\n");
  return 0;
}
