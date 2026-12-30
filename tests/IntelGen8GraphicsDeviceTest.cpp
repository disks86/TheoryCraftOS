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

// IntelGen8GraphicsDevice (graphics::IGraphicsDevice, contract 4.3) end to end on the GPU model: the GT of FakeIntelGen8Gpu runs the
// device's frames on the render engine, and every command of those batches goes through the `render` hook to the 3D pipeline model
// of FakeIntelGen8Render.hpp, which runs the kernels the EU back end made and writes the pixels into the images' GGTT memory. The
// tests read the images back through the device (read_pixels) and compare with what the commands ask for: clears, colours,
// interpolation, depth, blending, several targets, instancing, indices, textures, push constants; then the refusals, a hang, suspend,
// shutdown, presenting, and running out of memory at every allocation.

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gpu.hpp"
#include "FakeIntelGen8Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pci.hpp"

using namespace hardware;
using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::FakeIntelGen8Gpu;
namespace g = graphics;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t W = 32, H = 16;

struct Board {
  explicit Board(uint16_t id) : arena(512ull << 20), gpu(id), config(gpu.pci, PciAddress{0, 2, 0}), model([this](uint64_t a) { return gpu.gtt.host(a); }) {
    platform.registers = &gpu.regs;
    platform.gtt = &gpu.gtt;
    platform.config = &config;
    platform.time = &gpu.rig.time;
    platform.allocator = &arena;
    platform.aperture_bytes = 256ull << 20;
    // Only the device's frames go to the model (the GT's own batches, such as the golden context's, are not 3D work).
    gpu.render = [this](uint64_t at, uint32_t n) {
      if (frame == 0 || at < frame || at >= frame + kFrameBytes) return true;
      ++commands;
      if (hang) return false;
      if (!model.command(at, n)) {
        if (model_error.empty()) model_error = model.error;
        return false;
      }
      return true;
    };
    gt = IntelGen8Gt::create(*gen8_find_device(id), 0, platform, Gen8GtOptions{});
    const MemStatus s = gt ? gt->initialize() : MemStatus::Invalid;
    ok = s == MemStatus::Ok;
    if (!ok) printf("  GT: %s\n", mem_status_name(s));
  }
  ~Board() {
    if (gt && gt->running()) (void)gt->stop();
  }
  drivertest::DmaArena arena;
  FakeIntelGen8Gpu gpu;
  IntelGen8PciConfig config;
  fake_gen8_render::Render model;
  Gen8GtPlatform platform;
  UniquePointer<IntelGen8Gt> gt;
  bool ok = false;
  bool hang = false;
  uint64_t frame = 0;   // the device's frame memory
  uint64_t commands = 0;
  std::string model_error;
};

uint32_t pack(float r, float gr, float b, float a) {
  const auto q = [](float v) { return uint32_t(floorf(fminf(fmaxf(v, 0.0f), 1.0f) * 255.0f + 0.5f)); };
  return (q(a) << 24) | (q(r) << 16) | (q(gr) << 8) | q(b);
}
bool close(uint32_t got, uint32_t want, uint32_t tolerance = 1) {
  for (uint32_t s = 0; s < 32; s += 8) {
    const int32_t a = int32_t((got >> s) & 0xFF), b = int32_t((want >> s) & 0xFF);
    if (a - b > int32_t(tolerance) || b - a > int32_t(tolerance)) return false;
  }
  return true;
}

std::vector<uint32_t> pixels_of(g::IImage* image) {
  std::vector<uint32_t> p(image->extent().width * image->extent().height, 0xDEADBEEFu);
  if (!image->read_pixels(ArrayView<uint32_t>(p.data(), p.size()))) p.clear();
  return p;
}

void fill(g::IBuffer* b, const void* data, size_t bytes) {
  ByteView v = b->map();
  if (v.size() >= bytes) memcpy(v.data(), data, bytes);
  b->unmap();
}

const char* kColorVs = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* kColorFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";

// A device on a started GT with the helpers the tests share.
struct Rig {
  explicit Rig(uint16_t id = 0x1616) : b(id), dev(b.arena, *b.gt) {
    ready = b.ok && dev.initialize();
    b.frame = dev.frame_address();
  }
  Board b;
  IntelGen8GraphicsDevice dev;
  bool ready = false;

  g::IImage* target(g::Format format = g::Format::B8G8R8A8Unorm, uint32_t w = W, uint32_t h = H,
                    uint32_t usage = g::kImageColorAttachment | g::kImagePresent) {
    g::ImageDesc d;
    d.extent = {w, h};
    d.format = format;
    d.usage = usage;
    return dev.create_image(d);
  }
  g::IImage* depth(uint32_t w = W, uint32_t h = H) {
    g::ImageDesc d;
    d.extent = {w, h};
    d.format = g::Format::D32Float;
    d.usage = g::kImageDepthAttachment;
    return dev.create_image(d);
  }
  g::IShaderModule* module(g::ShaderStage stage, const char* text) {
    g::ShaderModuleDesc d;
    d.stage = stage;
    d.tgsi = text;
    g::IShaderModule* m = dev.create_shader_module(d);
    if (!m) printf("  shader: %s (%s)\n", dev.last_shader_message(), gen8_gd_failure_name(dev.failure()));
    return m;
  }
  // The colour pipeline: IN[0] position (float4 at 0), IN[1] colour (float4 at 16), stride 32.
  g::GraphicsPipelineDesc color_desc() {
    g::GraphicsPipelineDesc pd;
    pd.vertex_shader = module(g::ShaderStage::Vertex, kColorVs);
    pd.fragment_shader = module(g::ShaderStage::Fragment, kColorFs);
    pd.vertex_stride = 32;
    pd.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
    pd.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
    pd.attribute_count = 2;
    pd.varying_count = 1;
    pd.cull_mode = g::CullMode::None;
    return pd;
  }
  g::IBuffer* buffer(const void* data, size_t bytes, uint32_t usage = g::kBufferVertex) {
    g::IBuffer* buf = dev.create_buffer(bytes, usage);
    if (buf) fill(buf, data, bytes);
    return buf;
  }
  bool submit(g::ICommandBuffer* cb) {
    const bool ok = dev.submit(cb);
    if (!ok) {
      printf("  submit: %s at line %u (%s)", gen8_gd_failure_name(dev.failure()), dev.last_submit_failure(), dev.last_shader_message());
      if (!b.model_error.empty()) printf(" model: %s", b.model_error.c_str());
      printf("\n");
    }
    return ok;
  }
};

// A rectangle of two triangles from (x0, y0) to (x1, y1) in clip space at depth z, one colour: 6 vertices of position and colour.
void rect(float* out, float x0, float y0, float x1, float y1, float z, const float color[4]) {
  const float corners[6][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x1, y0}, {x1, y1}, {x0, y1}};
  for (uint32_t v = 0; v < 6; ++v) {
    float* p = out + v * 8;
    p[0] = corners[v][0];
    p[1] = corners[v][1];
    p[2] = z;
    p[3] = 1;
    for (uint32_t c = 0; c < 4; ++c) p[4 + c] = color[c];
  }
}

// ---------------------------------------------------------------- tests

void test_lifecycle() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  const uint64_t device_memory = b.arena.live_device_allocations();
  {
    IntelGen8GraphicsDevice dev(b.arena, *b.gt);
    CHECK(!dev.ready());
    CHECK(dev.create_buffer(64, g::kBufferVertex) == nullptr && dev.failure() == Gen8GdFailure::NotReady);
    CHECK(dev.create_command_buffer() == nullptr && dev.failure() == Gen8GdFailure::NotReady);
    CHECK(!dev.submit(nullptr) && dev.failure() == Gen8GdFailure::NotReady);
    CHECK(dev.initialize() && dev.ready());
    CHECK(dev.initialize());   // twice: nothing new
    CHECK(dev.frame_address() != 0 && dev.heap_address() != 0 && dev.frame_address() % 4096 == 0 && dev.heap_address() % 4096 == 0);
    CHECK(!dev.has_context() && dev.contexts_made() == 0);   // made at the first frame
    const g::DeviceInfo info = dev.info();
    CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu && info.blend_constant);
    CHECK(strcmp(info.name, "Intel Broadwell graphics (Gen8)") == 0);
    CHECK(info.max_push_constant_bytes == kGdPushConstantBytes);
    CHECK((info.features & g::kFeatureBlendState) && (info.features & g::kFeatureInstancing) && (info.features & g::kFeatureMultipleTargets));
    CHECK((info.features & g::kFeatureLines) == 0 && info.features2 == 0 && info.features3 == 0);
    CHECK(info.limits.color_targets == 8 && info.limits.vertex_buffers == kGdVertexBuffers && info.limits.texture_units == 16);
    CHECK(dev.max_image_dimension() == kGdMaxDimension && dev.buffers_in_place());
    g::IBuffer* kept = dev.create_buffer(100, g::kBufferVertex);
    CHECK(kept && kept->size() == 100 && kept->map().size() == 100 && dev.live_objects() == 1);
    dev.shutdown();
    CHECK(!dev.ready() && dev.live_objects() == 0);
    CHECK(dev.create_buffer(64, g::kBufferVertex) == nullptr && dev.failure() == Gen8GdFailure::NotReady);
    CHECK(dev.initialize());   // again after a shutdown
  }
  CHECK(b.arena.live_device_allocations() == device_memory);   // everything given back
  // A GT that is not running: refused.
  (void)b.gt->stop();
  IntelGen8GraphicsDevice late(b.arena, *b.gt);
  CHECK(!late.initialize() && late.failure() == Gen8GdFailure::NotReady);
}

void test_clear(uint16_t id) {
  Rig r(id);
  CHECK(r.ready);
  if (!r.ready) return;
  if (id == 0x22b0) CHECK(strcmp(r.dev.info().name, "Intel Cherryview graphics (Gen8)") == 0);
  g::IImage* t = r.target();
  g::IImage* t2 = r.target(g::Format::R8G8B8A8Unorm);
  CHECK(t && t2);
  if (!t || !t2) return;
  // Images start black; pixels in and out keep their colours (the R8G8B8A8 form holds red first in memory).
  std::vector<uint32_t> p = pixels_of(t);
  CHECK(p.size() == W * H && p[0] == 0);
  std::vector<uint32_t> in(W * H, 0x80112233u);
  CHECK(t2->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
  CHECK(pixels_of(t2)[5] == 0x80112233u);
  const Gen8GdImage* image2 = static_cast<const Gen8GdImage*>(t2);
  CHECK(image2->memory()[0] == 0x11 && image2->memory()[2] == 0x33 && image2->pitch() == 128);
  const uint32_t rect_px[4] = {1, 2, 3, 4};
  CHECK(t2->write_rect(g::Rect2D{30, 14, 2, 2}, ArrayView<const uint32_t>(rect_px, 4), 2));
  CHECK(pixels_of(t2)[15 * W + 31] == 4);
  CHECK(!t2->write_rect(g::Rect2D{31, 14, 2, 2}, ArrayView<const uint32_t>(rect_px, 4), 2));   // past the right edge
  CHECK(!t2->write_pixels(ArrayView<const uint32_t>(in.data(), in.size() - 1)));

  g::ICommandBuffer* cb = r.dev.create_command_buffer();
  CHECK(cb != nullptr);
  if (!cb) return;
  g::RenderPassBegin pass;
  pass.color = t;
  pass.clear_color = true;
  pass.clear_color_value = {0.25f, 0.5f, 0.75f, 1.0f};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  pass.color = t2;
  pass.clear_color_value = {1.0f, 0.0f, 0.5f, 0.5f};
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(r.submit(cb));
  CHECK(r.dev.passes() == 2 && r.dev.contexts_made() == 1 && r.dev.has_context() && r.b.model.stats.draws == 2);
  p = pixels_of(t);
  uint32_t bad = 0;
  for (uint32_t v : p) bad += !close(v, pack(0.25f, 0.5f, 0.75f, 1.0f));
  CHECK(bad == 0);
  p = pixels_of(t2);
  bad = 0;
  for (uint32_t v : p) bad += !close(v, pack(1.0f, 0.0f, 0.5f, 0.5f));
  CHECK(bad == 0);
  // A pass with neither a clear nor a draw runs nothing; the same buffer submitted again runs again.
  const uint32_t passes = r.dev.passes();
  g::ICommandBuffer* empty = r.dev.create_command_buffer();
  g::RenderPassBegin load;
  load.color = t;
  load.clear_color = false;
  empty->begin();
  empty->begin_render_pass(load);
  empty->end_render_pass();
  CHECK(r.submit(empty) && r.dev.passes() == passes);
  CHECK(r.submit(cb) && r.dev.passes() == passes + 2);
  r.dev.destroy_command_buffer(empty);
  // An sRGB target (kFeatureSrgbFormats): the linear clear value is stored encoded (0.5 -> 0.735, 188).
  g::IImage* srgb = r.target(g::Format::B8G8R8A8Srgb);
  CHECK(srgb != nullptr);
  if (srgb) {
    g::ICommandBuffer* c = r.dev.create_command_buffer();
    g::RenderPassBegin sp;
    sp.color = srgb;
    sp.clear_color_value = {0.5f, 0.0f, 1.0f, 0.5f};
    c->begin();
    c->begin_render_pass(sp);
    c->end_render_pass();
    CHECK(r.submit(c));
    const uint32_t got = pixels_of(srgb)[7];
    CHECK(close(got, 0x80BC00FFu, 2));   // alpha stays linear
    if (!close(got, 0x80BC00FFu, 2)) printf("  sRGB clear: %08x\n", got);
    r.dev.destroy_command_buffer(c);
  }
  r.dev.destroy_command_buffer(cb);
}

void test_triangle_and_depth() {
  Rig r;
  CHECK(r.ready);
  if (!r.ready) return;
  g::IImage* t = r.target();
  g::IImage* z = r.depth();
  g::GraphicsPipelineDesc pd = r.color_desc();
  pd.depth_test = true;
  pd.depth_write = true;
  pd.depth_compare = g::CompareOp::Less;
  g::IPipeline* pipe = r.dev.create_graphics_pipeline(pd);
  CHECK(t && z && pipe);
  if (!t || !z || !pipe) return;
  // Red over the left half at depth 0.5, then green over the whole target at 0.7: green only where red is not.
  const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1};
  float v[3][48];
  rect(v[0], -1, -1, 0, 1, 0.5f, red);
  rect(v[1], -1, -1, 1, 1, 0.7f, green);
  rect(v[2], -1, -1, 1, 1, 0.6f, blue);   // drawn in a second pass that keeps the depth: blue where green was
  g::IBuffer* vb = r.buffer(v, sizeof v);
  CHECK(vb != nullptr);
  g::ICommandBuffer* cb = r.dev.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = t;
  pass.depth = z;
  pass.clear_color = true;
  pass.clear_depth = true;
  pass.clear_color_value = {0, 0, 0, 1};
  pass.clear_depth_value = 1.0f;
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb, 0);
  cb->draw(6, 0);
  cb->draw(6, 6);
  cb->end_render_pass();
  CHECK(r.submit(cb));
  CHECK(r.dev.last_draws() == 3 && r.b.model.stats.depth_rejected > 0);
  std::vector<uint32_t> p = pixels_of(t);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) bad += p[y * W + x] != (x < W / 2 ? 0xFFFF0000u : 0xFF00FF00u);
  CHECK(bad == 0);
  // The depth stays between passes (no clear): blue at 0.6 passes where green (0.7) is, not where red (0.5) is.
  g::ICommandBuffer* second = r.dev.create_command_buffer();
  g::RenderPassBegin keep;
  keep.color = t;
  keep.depth = z;
  keep.clear_color = false;
  keep.clear_depth = false;
  second->begin();
  second->begin_render_pass(keep);
  second->bind_pipeline(pipe);
  second->bind_vertex_buffer(vb, 0);
  second->draw(6, 12);
  second->end_render_pass();
  CHECK(r.submit(second));
  p = pixels_of(t);
  bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) bad += p[y * W + x] != (x < W / 2 ? 0xFFFF0000u : 0xFF0000FFu);
  CHECK(bad == 0);
  // A scissor and a viewport: only the scissor's pixels change; an empty scissor draws nothing.
  g::ICommandBuffer* third = r.dev.create_command_buffer();
  g::RenderPassBegin plain;
  plain.color = t;
  plain.clear_color = false;
  g::GraphicsPipelineDesc nd = r.color_desc();
  g::IPipeline* nodepth = r.dev.create_graphics_pipeline(nd);
  CHECK(nodepth != nullptr);
  third->begin();
  third->begin_render_pass(plain);
  third->bind_pipeline(nodepth);
  third->bind_vertex_buffer(vb, 0);
  third->set_scissor(g::Rect2D{4, 2, 3, 5});
  third->draw(6, 6);   // green, the whole viewport
  third->set_scissor(g::Rect2D{40, 0, 4, 4});
  third->draw(6, 0);   // outside: skipped
  third->end_render_pass();
  CHECK(r.submit(third) && r.dev.last_draws() == 1);
  p = pixels_of(t);
  bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      const bool in = x >= 4 && x < 7 && y >= 2 && y < 7;
      bad += p[y * W + x] != (in ? 0xFF00FF00u : (x < W / 2 ? 0xFFFF0000u : 0xFF0000FFu));
    }
  CHECK(bad == 0);
}

void test_interpolation_and_cull() {
  Rig r;
  CHECK(r.ready);
  if (!r.ready) return;
  g::IImage* t = r.target();
  // One triangle with red, green and blue corners over the top-left half (counter-clockwise on the screen: y down).
  const float v[3][8] = {{-1, -1, 0, 1, 1, 0, 0, 1}, {-1, 1, 0, 1, 0, 1, 0, 1}, {1, -1, 0, 1, 0, 0, 1, 1}};
  g::IBuffer* vb = r.buffer(v, sizeof v);
  g::GraphicsPipelineDesc pd = r.color_desc();
  g::IPipeline* none = r.dev.create_graphics_pipeline(pd);
  pd.cull_mode = g::CullMode::Back;
  pd.front_face = g::FrontFace::CounterClockwise;
  g::IPipeline* back_ccw = r.dev.create_graphics_pipeline(pd);
  pd.front_face = g::FrontFace::Clockwise;
  g::IPipeline* back_cw = r.dev.create_graphics_pipeline(pd);
  CHECK(t && vb && none && back_ccw && back_cw);
  if (!t || !vb || !none || !back_ccw || !back_cw) return;
  const auto draw_with = [&](g::IPipeline* p) {
    g::ICommandBuffer* cb = r.dev.create_command_buffer();
    g::RenderPassBegin pass;
    pass.color = t;
    pass.clear_color = true;
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb, 0);
    cb->draw(3, 0);
    cb->end_render_pass();
    const bool ok = r.submit(cb);
    r.dev.destroy_command_buffer(cb);
    return ok;
  };
  CHECK(draw_with(none));
  std::vector<uint32_t> p = pixels_of(t);
  // The corner pixel (0, 0) is nearly red; a pixel near the bottom-left corner nearly green; the bottom-right corner is outside.
  CHECK(p.size() == W * H);
  if (p.size() != W * H) return;
  CHECK(((p[0] >> 16) & 0xFF) > 0xE0 && (p[0] & 0xFF) < 0x20);
  CHECK(((p[(H - 2) * W] >> 8) & 0xFF) > 0xB0);
  CHECK(p[(H - 1) * W + W - 1] == 0);
  // The middle of the top row: half red, half blue (within a pixel's step).
  const uint32_t mid = p[W / 2];
  CHECK(close(mid & 0x00FF00FFu, pack(0.5f, 0, 0.5f, 0) & 0x00FF00FFu, 12));
  // Back-face culling: the triangle is counter-clockwise on the screen, so with front = counter-clockwise it stays, with clockwise it goes.
  CHECK(draw_with(back_ccw) && pixels_of(t)[W + 1] != 0);
  const uint64_t culled = r.b.model.stats.culled;
  CHECK(draw_with(back_cw) && pixels_of(t)[W + 1] == 0 && r.b.model.stats.culled > culled);
}

// Shader modules destroyed before the pipelines made from them: the pipelines keep drawing with their kernels (a module made later does
// not take their heap space), the dead handles are refused for new pipelines, and the modules go with the last pipeline.
void test_module_lifetime() {
  Rig r;
  CHECK(r.ready);
  if (!r.ready) return;
  g::IImage* t = r.target();
  const float red[4] = {1, 0, 0, 1};
  float v[48];
  rect(v, -1, -1, 1, 1, 0.5f, red);
  g::IBuffer* vb = r.buffer(v, sizeof v);
  g::GraphicsPipelineDesc pd = r.color_desc();
  // The descriptor's modules made again here, so that the test holds them to destroy (color_desc's own are left to the device).
  g::IShaderModule* old_vs = r.module(g::ShaderStage::Vertex, kColorVs);
  g::IShaderModule* old_fs = r.module(g::ShaderStage::Fragment, kColorFs);
  r.dev.destroy_shader_module(r.module(g::ShaderStage::Vertex, kColorVs));   // (a module no pipeline uses goes at once)
  pd.vertex_shader = old_vs;
  pd.fragment_shader = old_fs;
  g::IPipeline* first = r.dev.create_graphics_pipeline(pd);
  g::IPipeline* second = r.dev.create_graphics_pipeline(pd);
  CHECK(t && vb && first && second);
  if (!t || !vb || !first || !second) return;
  const uint64_t live = r.dev.live_objects();
  r.dev.destroy_shader_module(old_vs);
  r.dev.destroy_shader_module(old_fs);
  r.dev.destroy_shader_module(old_vs);   // twice: nothing more happens
  CHECK(r.dev.live_objects() == live);              // still held by the pipelines
  CHECK(r.dev.create_graphics_pipeline(pd) == nullptr && r.dev.failure() == Gen8GdFailure::ShaderRefused);
  // Modules made now must land elsewhere in the heap (a different program that writes white).
  const char* white_fs = "FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 1.0, 1.0, 1.0, 1.0 }\nMOV OUT[0], IMM[0]\nEND\n";
  g::IShaderModule* other_vs = r.module(g::ShaderStage::Vertex, kColorVs);
  g::IShaderModule* other_fs = r.module(g::ShaderStage::Fragment, white_fs);
  CHECK(other_vs && other_fs);
  const auto draw_with = [&](g::IPipeline* p) {
    g::ICommandBuffer* cb = r.dev.create_command_buffer();
    g::RenderPassBegin pass;
    pass.color = t;
    pass.clear_color = true;
    pass.clear_color_value = {0, 0, 0, 1};
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb, 0);
    cb->draw(6, 0);
    cb->end_render_pass();
    const bool ok = r.submit(cb);
    r.dev.destroy_command_buffer(cb);
    return ok;
  };
  CHECK(draw_with(first) && pixels_of(t)[W * 3 + 5] == 0xFFFF0000u);
  r.dev.destroy_pipeline(first);
  CHECK(r.dev.live_objects() == live + 2 - 1);   // the two new modules, one pipeline less; the old modules still held by `second`
  CHECK(draw_with(second) && pixels_of(t)[W * 3 + 5] == 0xFFFF0000u);
  r.dev.destroy_pipeline(second);
  CHECK(r.dev.live_objects() == live + 2 - 2 - 2);   // the old modules went with the last pipeline
  // Their heap space is free again: a pipeline of the new modules draws white.
  g::GraphicsPipelineDesc wd = pd;
  wd.vertex_shader = other_vs;
  wd.fragment_shader = other_fs;
  g::IPipeline* white = r.dev.create_graphics_pipeline(wd);
  CHECK(white != nullptr && draw_with(white) && pixels_of(t)[W * 3 + 5] == 0xFFFFFFFFu);
  r.dev.destroy_pipeline(white);
  r.dev.destroy_shader_module(other_vs);
  r.dev.destroy_shader_module(other_fs);
  r.dev.destroy_buffer(vb);
  r.dev.destroy_image(t);
  CHECK(r.dev.live_objects() == 2);   // color_desc's two modules
}

void test_blend_and_targets() {
  Rig r;
  CHECK(r.ready);
  if (!r.ready) return;
  g::IImage* t0 = r.target();
  g::IImage* t1 = r.target(g::Format::R8G8B8A8Unorm, W, H, g::kImageColorAttachment);
  CHECK(t0 && t1);
  if (!t0 || !t1) return;
  // alpha_blend: half-transparent white over the clear colour.
  g::GraphicsPipelineDesc pd = r.color_desc();
  pd.alpha_blend = true;
  g::IPipeline* over = r.dev.create_graphics_pipeline(pd);
  // Custom: additive with a constant, the blue channel masked off.
  pd.alpha_blend = false;
  pd.blend.custom = true;
  pd.blend.enable = true;
  pd.blend.src_color = g::BlendFactor::ConstantColor;
  pd.blend.dst_color = g::BlendFactor::One;
  pd.blend.src_alpha = g::BlendFactor::One;
  pd.blend.dst_alpha = g::BlendFactor::Zero;
  pd.blend.write_mask = 0xB;   // R, G, A
  pd.blend.constant[0] = 0.5f;
  pd.blend.constant[1] = 0.25f;
  pd.blend.constant[2] = 1.0f;
  pd.blend.constant[3] = 1.0f;
  g::IPipeline* add = r.dev.create_graphics_pipeline(pd);
  CHECK(over && add);
  const float white_half[4] = {1, 1, 1, 0.5f}, grey[4] = {0.5f, 0.5f, 0.5f, 1};
  float v[2][48];
  rect(v[0], -1, -1, 1, 1, 0, white_half);
  rect(v[1], -1, -1, 1, 1, 0, grey);
  g::IBuffer* vb = r.buffer(v, sizeof v);
  g::ICommandBuffer* cb = r.dev.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = t0;
  pass.clear_color = true;
  pass.clear_color_value = {0, 0, 1, 1};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(over);
  cb->bind_vertex_buffer(vb, 0);
  cb->draw(6, 0);
  cb->end_render_pass();
  pass.color = t1;
  pass.clear_color_value = {0, 0, 0.25f, 0};
  cb->begin_render_pass(pass);
  cb->bind_pipeline(add);   // (the bindings carry over from the earlier pass; the pipeline does not)
  cb->draw(6, 6);
  cb->end_render_pass();
  CHECK(r.submit(cb));
  // over: colour 1 * 0.5 + (0, 0, 1) * 0.5; alpha 0.5 + 1 * 0.5.
  CHECK(close(pixels_of(t0)[3 * W + 5], pack(0.5f, 0.5f, 1.0f, 1.0f), 2));
  // add: 0.5 * (0.5, 0.25) + (0, 0) for red and green, blue kept at 0.25 by the mask, alpha 1 * 1.
  CHECK(close(pixels_of(t1)[2 * W + 7], pack(0.25f, 0.125f, 0.25f, 1.0f), 2));

  // Two targets: the fragment kernel writes COLOR[0] and COLOR[1]; independent blending leaves the second without blending.
  const char* kFs2 = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nIMM[0] FLT32 { 1.0, 0.0, 0.0, 1.0 }\n"
                     "MOV OUT[0], IN[0]\nMOV OUT[1], IMM[0]\nEND\n";
  g::GraphicsPipelineDesc md = r.color_desc();
  md.fragment_shader = r.module(g::ShaderStage::Fragment, kFs2);
  md.color_target_count = 2;
  md.alpha_blend = true;
  md.independent_blend = true;
  g::IPipeline* mrt = r.dev.create_graphics_pipeline(md);
  CHECK(mrt != nullptr);
  if (!mrt) return;
  g::ICommandBuffer* two = r.dev.create_command_buffer();
  g::RenderPassBegin both;
  both.color = t0;
  both.extra_colors[0] = t1;
  both.color_target_count = 2;
  both.clear_color = true;
  both.clear_color_value = {0, 0, 0, 1};
  two->begin();
  two->begin_render_pass(both);
  two->bind_pipeline(mrt);
  two->bind_vertex_buffer(vb, 0);
  two->draw(6, 0);
  two->end_render_pass();
  CHECK(r.submit(two));
  CHECK(close(pixels_of(t0)[W + 1], pack(0.5f, 0.5f, 0.5f, 1.0f), 2));   // blended
  CHECK(pixels_of(t1)[W + 1] == 0xFFFF0000u);                            // written as is
  // A pipeline writing two targets in a pass with one: refused at the draw.
  g::ICommandBuffer* one = r.dev.create_command_buffer();
  g::RenderPassBegin single;
  single.color = t0;
  one->begin();
  one->begin_render_pass(single);
  one->bind_pipeline(mrt);
  one->bind_vertex_buffer(vb, 0);
  one->draw(6, 0);
  one->end_render_pass();
  CHECK(!r.dev.submit(one) && r.dev.failure() == Gen8GdFailure::BadPass);
  // A gap among the targets, targets of two sizes: refused.
  g::IImage* small = r.target(g::Format::B8G8R8A8Unorm, 8, 8);
  g::RenderPassBegin gap = both;
  gap.color_target_count = 3;
  g::ICommandBuffer* c3 = r.dev.create_command_buffer();
  c3->begin();
  c3->begin_render_pass(gap);
  c3->end_render_pass();
  CHECK(!r.dev.submit(c3) && r.dev.failure() == Gen8GdFailure::Unsupported);
  g::RenderPassBegin sizes = both;
  sizes.extra_colors[0] = small;
  g::ICommandBuffer* c4 = r.dev.create_command_buffer();
  c4->begin();
  c4->begin_render_pass(sizes);
  c4->end_render_pass();
  CHECK(!r.dev.submit(c4) && r.dev.failure() == Gen8GdFailure::BadPass);
}

void test_instances_indices_constants() {
  Rig r;
  CHECK(r.ready);
  if (!r.ready) return;
  g::IImage* t = r.target();
  // IN[0] the corner (slot 0), IN[1] a per-instance offset (slot 1, step 1), IN[2] a per-instance colour (slot 2, step 0: the first
  // instance's for all), CONST[0] added to the position.
  const char* kVs = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
                    "ADD TEMP[0], IN[0], IN[1]\nADD OUT[0], TEMP[0], CONST[0]\nMUL OUT[1], IN[2], CONST[1]\nEND\n";
  g::GraphicsPipelineDesc pd;
  pd.vertex_shader = r.module(g::ShaderStage::Vertex, kVs);
  pd.fragment_shader = r.module(g::ShaderStage::Fragment, kColorFs);
  pd.vertex_stride = 16;
  pd.slot_strides[1] = 16;
  pd.slot_strides[2] = 16;
  pd.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  pd.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 0, true, 1, 1};
  pd.attributes[2] = g::VertexAttribute{2, g::VertexFormat::Float4, 0, true, 2, 0};
  pd.attribute_count = 3;
  pd.varying_count = 1;
  pd.cull_mode = g::CullMode::None;
  g::IPipeline* pipe = r.dev.create_graphics_pipeline(pd);
  CHECK(t && pipe);
  if (!t || !pipe) return;
  CHECK(pipe->constant_bytes() == 32);
  // A square of 0.25 x 0.5 clip units (4 x 4 pixels) at the top left, its corners through indices; instance i moves it right by 0.5 i.
  const float corners[4][4] = {{-1, -1, 0, 1}, {-0.75f, -1, 0, 1}, {-1, -0.5f, 0, 1}, {-0.75f, -0.5f, 0, 1}};
  const float offsets[4][4] = {{0, 0, 0, 0}, {0.5f, 0, 0, 0}, {1.0f, 0, 0, 0}, {1.5f, 0, 0, 0}};
  const float colors[2][4] = {{1, 1, 0, 1}, {0, 0, 1, 1}};
  const uint32_t indices[8] = {99, 99, 0, 1, 2, 1, 3, 2};
  g::IBuffer* vb = r.buffer(corners, sizeof corners);
  g::IBuffer* ob = r.buffer(offsets, sizeof offsets);
  g::IBuffer* cbuf = r.buffer(colors, sizeof colors);
  g::IBuffer* ib = r.buffer(indices, sizeof indices, g::kBufferIndex);
  CHECK(vb && ob && cbuf && ib);
  const float constants[8] = {0, 0.5f, 0, 0, 1, 1, 1, 1};   // down by a quarter of the height; the colour as is
  g::ICommandBuffer* cb = r.dev.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = t;
  pass.clear_color = true;
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer_slot(0, vb, 0);
  cb->bind_vertex_buffer_slot(1, ob, 0);
  cb->bind_vertex_buffer_slot(2, cbuf, 0);
  cb->bind_index_buffer(ib, g::IndexType::Uint32, 8);
  cb->push_constants(constants, sizeof constants);
  cb->draw_indexed(6, 0, 0, 3, 1);   // instances 1 .. 3
  cb->end_render_pass();
  CHECK(r.submit(cb));
  std::vector<uint32_t> p = pixels_of(t);
  CHECK(p.size() == W * H);
  if (p.size() != W * H) return;
  // Rows 4 .. 7 (moved down by 4); instance 1 at x 8 .. 11, 2 at 16 .. 19, 3 at 24 .. 27; instance 0 (x 0 .. 3) not drawn. All blue:
  // with step rate 0 every instance reads the element of the first instance of the draw (1), not element 0.
  uint32_t bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      const bool in = y >= 4 && y < 8 && x >= 8 && (x % 8) < 4;
      bad += p[y * W + x] != (in ? 0xFF0000FFu : 0u);
    }
  CHECK(bad == 0);
  if (bad) {
    for (uint32_t y = 0; y < 10; ++y) {
      for (uint32_t x = 0; x < W; ++x) printf("%c", p[y * W + x] == 0 ? '.' : p[y * W + x] == 0xFF0000FFu ? 'b' : p[y * W + x] == 0xFFFFFF00u ? 'y' : '?');
      printf("\n");
    }
  }
  // Indices out of the buffer: refused before anything runs.
  g::ICommandBuffer* over = r.dev.create_command_buffer();
  over->begin();
  over->begin_render_pass(pass);
  over->bind_pipeline(pipe);
  over->bind_vertex_buffer_slot(0, vb, 0);
  over->bind_vertex_buffer_slot(1, ob, 0);
  over->bind_vertex_buffer_slot(2, cbuf, 0);
  over->bind_index_buffer(ib, g::IndexType::Uint32, 8);
  over->draw_indexed(7, 0, 0, 1, 0);
  over->end_render_pass();
  const uint32_t passes = r.dev.passes();
  CHECK(!r.dev.submit(over) && r.dev.failure() == Gen8GdFailure::BadDraw && r.dev.passes() == passes);
  // A slot the pipeline reads with nothing bound: refused.
  g::ICommandBuffer* unbound = r.dev.create_command_buffer();
  unbound->begin();
  unbound->begin_render_pass(pass);
  unbound->bind_pipeline(pipe);
  unbound->bind_vertex_buffer_slot(0, vb, 0);
  unbound->draw(3, 0);
  unbound->end_render_pass();
  CHECK(!r.dev.submit(unbound) && r.dev.failure() == Gen8GdFailure::BadDraw);
}

void test_texture() {
  Rig r;
  CHECK(r.ready);
  if (!r.ready) return;
  g::IImage* t = r.target();
  g::ImageDesc td;
  td.extent = {4, 4};
  td.format = g::Format::R8G8B8A8Unorm;
  td.usage = g::kImageSampled;
  g::IImage* tex = r.dev.create_image(td);
  CHECK(t && tex);
  if (!t || !tex) return;
  uint32_t texels[16];
  for (uint32_t i = 0; i < 16; ++i) texels[i] = 0xFF000000u | (i * 0x101010u);
  CHECK(tex->write_pixels(ArrayView<const uint32_t>(texels, 16)));
  const char* kFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
                    "TEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";
  g::GraphicsPipelineDesc pd = r.color_desc();
  pd.fragment_shader = r.module(g::ShaderStage::Fragment, kFs);
  pd.texture_count = 1;
  g::IPipeline* pipe = r.dev.create_graphics_pipeline(pd);
  pd.texture_count = 0;
  CHECK(r.dev.create_graphics_pipeline(pd) == nullptr && r.dev.failure() == Gen8GdFailure::TextureRefused);
  CHECK(pipe != nullptr);
  if (!pipe) return;
  // The whole target with (u, v) from 0 to 1 in the colour's x and y: each texel covers 8 x 4 pixels with a nearest filter.
  float v[48];
  const float corners[6][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, -1}, {1, 1}, {-1, 1}};
  for (uint32_t i = 0; i < 6; ++i) {
    float* q = v + i * 8;
    q[0] = corners[i][0];
    q[1] = corners[i][1];
    q[2] = 0;
    q[3] = 1;
    q[4] = (corners[i][0] + 1) / 2;
    q[5] = (corners[i][1] + 1) / 2;
    q[6] = 0;
    q[7] = 1;
  }
  g::IBuffer* vb = r.buffer(v, sizeof v);
  g::SamplerDesc s;
  s.filter = g::Filter::Nearest;
  s.address_u = g::AddressMode::ClampToEdge;
  s.address_v = g::AddressMode::ClampToEdge;
  g::ICommandBuffer* cb = r.dev.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = t;
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb, 0);
  cb->bind_texture(0, tex, s);
  cb->draw(6, 0);
  cb->end_render_pass();
  CHECK(r.submit(cb) && r.b.model.stats.samples > 0);
  std::vector<uint32_t> p = pixels_of(t);
  uint32_t bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) bad += p[y * W + x] != texels[(y / 4) * 4 + x / 8];
  CHECK(bad == 0);
  // Unbound, or an image that is not sampled: refused.
  g::ICommandBuffer* none = r.dev.create_command_buffer();
  none->begin();
  none->begin_render_pass(pass);
  none->bind_pipeline(pipe);
  none->bind_vertex_buffer(vb, 0);
  none->bind_texture(0, t, s);   // a colour attachment without kImageSampled
  none->draw(6, 0);
  none->end_render_pass();
  CHECK(!r.dev.submit(none) && r.dev.failure() == Gen8GdFailure::TextureRefused);
  // Repeat (kFeatureAddressModes): (u, v) from 0 to 2 shows the texture twice in each direction, each texel 4 x 2 pixels.
  for (uint32_t i = 0; i < 6; ++i) {
    v[i * 8 + 4] *= 2;
    v[i * 8 + 5] *= 2;
  }
  fill(vb, v, sizeof v);
  s.address_u = g::AddressMode::Repeat;
  s.address_v = g::AddressMode::MirrorRepeat;
  g::ICommandBuffer* twice = r.dev.create_command_buffer();
  twice->begin();
  twice->begin_render_pass(pass);
  twice->bind_pipeline(pipe);
  twice->bind_vertex_buffer(vb, 0);
  twice->bind_texture(0, tex, s);
  twice->draw(6, 0);
  twice->end_render_pass();
  CHECK(r.submit(twice));
  p = pixels_of(t);
  bad = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      const uint32_t tx = (x / 4) % 4, ty = y < H / 2 ? y / 2 : 3 - (y - H / 2) / 2;   // the second copy in v mirrored
      bad += p[y * W + x] != texels[ty * 4 + tx];
    }
  CHECK(bad == 0);
}

void test_refusals() {
  Rig r;
  CHECK(r.ready);
  if (!r.ready) return;
  // Buffers and images.
  CHECK(r.dev.create_buffer(0, g::kBufferVertex) == nullptr && r.dev.failure() == Gen8GdFailure::TooLarge);
  CHECK(r.dev.create_buffer(64, g::kBufferStorage) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  g::ImageDesc d;
  d.extent = {W, H};
  d.usage = g::kImageColorAttachment;
  g::ImageDesc bad = d;
  bad.samples = 4;
  CHECK(r.dev.create_image(bad) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  bad = d;
  bad.mip_levels = 2;
  CHECK(r.dev.create_image(bad) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  bad = d;
  bad.format = g::Format::R16G16B16A16Float;
  CHECK(r.dev.create_image(bad) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  bad = d;
  bad.extent = {kGdMaxDimension + 1, 1};
  CHECK(r.dev.create_image(bad) == nullptr && r.dev.failure() == Gen8GdFailure::TooLarge);
  bad = d;
  bad.format = g::Format::D32Float;
  bad.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(r.dev.create_image(bad) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  g::IImage* z = r.depth();
  CHECK(z != nullptr);
  std::vector<uint32_t> out(W * H);
  CHECK(z && !z->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
  // Modules.
  g::ShaderModuleDesc md;
  md.stage = g::ShaderStage::Fragment;
  md.tgsi = "FRAG\nNOT_AN_OPCODE OUT[0]\nEND\n";
  CHECK(r.dev.create_shader_module(md) == nullptr && r.dev.failure() == Gen8GdFailure::ShaderRefused && r.dev.last_shader_message()[0] != 0);
  md.tgsi = nullptr;
  CHECK(r.dev.create_shader_module(md) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  md.tgsi = kColorFs;
  md.stage = g::ShaderStage::Compute;
  CHECK(r.dev.create_shader_module(md) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  md.stage = g::ShaderStage::Fragment;
  md.rasterizer_ordered = true;
  CHECK(r.dev.create_shader_module(md) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  // Pipelines.
  g::GraphicsPipelineDesc pd = r.color_desc();
  CHECK(pd.vertex_shader && pd.fragment_shader);
  g::GraphicsPipelineDesc p = pd;
  p.stencil.enable = true;
  CHECK(r.dev.create_graphics_pipeline(p) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  p = pd;
  p.attribute_count = 1;   // IN[1] without an attribute
  CHECK(r.dev.create_graphics_pipeline(p) == nullptr && r.dev.failure() == Gen8GdFailure::BadDraw);
  p = pd;
  p.vertex_shader = pd.fragment_shader;
  CHECK(r.dev.create_graphics_pipeline(p) == nullptr && r.dev.failure() == Gen8GdFailure::ShaderRefused);
  p = pd;
  p.blend.custom = true;
  p.blend.enable = true;
  p.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(r.dev.create_graphics_pipeline(p) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  p = pd;
  p.attributes[1].format = g::VertexFormat::Unorm16x2;
  CHECK(r.dev.create_graphics_pipeline(p) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  p = pd;
  p.attributes[1].offset = 30;   // past the stride
  CHECK(r.dev.create_graphics_pipeline(p) == nullptr && r.dev.failure() == Gen8GdFailure::BadDraw);
  p = pd;
  p.multisample = true;
  CHECK(r.dev.create_graphics_pipeline(p) == nullptr && r.dev.failure() == Gen8GdFailure::Unsupported);
  g::IPipeline* pipe = r.dev.create_graphics_pipeline(pd);
  CHECK(pipe != nullptr);
  // Command buffers.
  g::IImage* t = r.target();
  float v[48];
  const float white[4] = {1, 1, 1, 1};
  rect(v, -1, -1, 1, 1, 0, white);
  g::IBuffer* vb = r.buffer(v, sizeof v);
  const auto refused = [&](auto record, Gen8GdFailure want) {
    g::ICommandBuffer* cb = r.dev.create_command_buffer();
    cb->begin();
    record(cb);
    const bool ok = r.dev.submit(cb);
    const Gen8GdFailure got = r.dev.failure();
    r.dev.destroy_command_buffer(cb);
    if (ok || got != want) printf("  wanted %s, got %s\n", gen8_gd_failure_name(want), ok ? "success" : gen8_gd_failure_name(got));
    return !ok && got == want;
  };
  g::RenderPassBegin pass;
  pass.color = t;
  CHECK(refused([&](g::ICommandBuffer* cb) { cb->draw(3); }, Gen8GdFailure::BadDraw));   // outside a pass
  CHECK(refused([&](g::ICommandBuffer* cb) { cb->begin_render_pass(pass); }, Gen8GdFailure::BadPass));   // never ended
  CHECK(refused([&](g::ICommandBuffer* cb) {
          cb->begin_render_pass(pass);
          cb->draw(3);   // no pipeline (the pass starts without one)
          cb->end_render_pass();
        },
        Gen8GdFailure::BadDraw));
  CHECK(refused([&](g::ICommandBuffer* cb) {
          cb->begin_render_pass(pass);
          cb->bind_pipeline(pipe);
          cb->bind_vertex_buffer(vb, 0);
          cb->set_primitive_topology(g::PrimitiveTopology::LineList);
          cb->draw(2);
          cb->end_render_pass();
        },
        Gen8GdFailure::Unsupported));
  g::RenderPassBegin layered = pass;
  layered.level[0] = 1;
  CHECK(refused([&](g::ICommandBuffer* cb) {
          cb->begin_render_pass(layered);
          cb->end_render_pass();
        },
        Gen8GdFailure::Unsupported));
  g::RenderPassBegin depth_as_color = pass;
  depth_as_color.color = z;
  CHECK(refused([&](g::ICommandBuffer* cb) {
          cb->begin_render_pass(depth_as_color);
          cb->end_render_pass();
        },
        Gen8GdFailure::BadPass));
  CHECK(!r.dev.submit(nullptr) && r.dev.failure() == Gen8GdFailure::NotRecorded);
  // Ignored calls of features not offered leave the pass running.
  g::ICommandBuffer* ok = r.dev.create_command_buffer();
  ok->begin();
  ok->begin_render_pass(pass);
  ok->bind_pipeline(pipe);
  ok->bind_vertex_buffer(vb, 0);
  ok->set_depth_bounds(true, 0, 1);
  ok->draw(3);
  ok->end_render_pass();
  CHECK(r.submit(ok));
  // Objects of another device, or destroyed ones, are not taken.
  r.dev.destroy_buffer(vb);
  CHECK(!r.dev.submit(ok) && r.dev.failure() == Gen8GdFailure::BadDraw);
  r.dev.destroy_buffer(vb);   // twice: ignored
  // Present: no display, an image without kImagePresent.
  CHECK(!r.dev.present(t) && r.dev.failure() == Gen8GdFailure::NoDisplay);
  CHECK(!r.dev.present(z) && r.dev.failure() == Gen8GdFailure::NoDisplay);
}

// A display that keeps what present() gave it.
class FakeDisplay final : public IGraphicsProcessingUnit {
 public:
  const char* name() const override { return "fake display"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 1; }
  bool mode_info(uint32_t, DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
  uint32_t width() const override { return 24; }
  uint32_t height() const override { return 24; }
  void put_pixel(uint32_t x, uint32_t y, uint32_t color) override {
    if (x < 24 && y < 24) pixels[y * 24 + x] = color;
  }
  void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void clear(uint32_t) override {}
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
  void present() override { ++presents; }
  uint32_t pixels[24 * 24] = {};
  uint32_t presents = 0;
};

IGraphicsProcessingUnit* display_of(void* context) { return static_cast<FakeDisplay*>(context); }

void test_present() {
  Rig r;
  CHECK(r.ready);
  if (!r.ready) return;
  FakeDisplay display;
  r.dev.set_display_source(&display_of, &display);
  g::IImage* bgra = r.target();
  g::IImage* rgba = r.target(g::Format::R8G8B8A8Unorm);
  CHECK(bgra && rgba);
  if (!bgra || !rgba) return;
  std::vector<uint32_t> in(W * H);
  for (uint32_t i = 0; i < W * H; ++i) in[i] = 0xFF000000u | (i << 4);
  CHECK(bgra->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
  CHECK(rgba->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
  // The part of the image the display holds (24 x 16), as 0xAARRGGBB whatever the image's form.
  CHECK(r.dev.present(bgra) && display.presents == 1);
  CHECK(display.pixels[5 * 24 + 7] == in[5 * W + 7] && display.pixels[15 * 24 + 23] == in[15 * W + 23] && display.pixels[16 * 24] == 0);
  memset(display.pixels, 0, sizeof display.pixels);
  CHECK(r.dev.present(rgba) && display.presents == 2 && display.pixels[3 * 24 + 9] == in[3 * W + 9]);
  g::IImage* not_presentable = r.target(g::Format::B8G8R8A8Unorm, W, H, g::kImageColorAttachment);
  CHECK(!r.dev.present(not_presentable) && r.dev.failure() == Gen8GdFailure::NoDisplay && display.presents == 2);
  // A source that has no display (the display part gone): refused.
  r.dev.set_display_source([](void*) -> IGraphicsProcessingUnit* { return nullptr; }, nullptr);
  CHECK(!r.dev.present(bgra) && r.dev.failure() == Gen8GdFailure::NoDisplay);
}

void test_hang_and_suspend() {
  Rig r;
  CHECK(r.ready);
  if (!r.ready) return;
  g::IImage* t = r.target();
  g::ICommandBuffer* cb = r.dev.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = t;
  pass.clear_color = true;
  pass.clear_color_value = {1, 0, 0, 1};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(r.submit(cb) && r.dev.contexts_made() == 1);
  // The engine stops at the frame: the wait ends without it, the context goes (the GT resets the engine) and the next frame has a new one.
  r.b.hang = true;
  CHECK(!r.dev.submit(cb) && r.dev.failure() == Gen8GdFailure::JobFailed && !r.dev.has_context());
  r.b.hang = false;
  std::vector<uint32_t> zero(W * H, 0);
  CHECK(t->write_pixels(ArrayView<const uint32_t>(zero.data(), zero.size())));
  CHECK(r.submit(cb) && r.dev.contexts_made() == 2 && pixels_of(t)[0] == 0xFFFF0000u);
  // Suspended: submissions and presents refused until resume.
  r.dev.suspend();
  CHECK(!r.dev.submit(cb) && r.dev.failure() == Gen8GdFailure::NotReady);
  r.dev.resume();
  CHECK(r.submit(cb));
}

// Several threads on one device: each makes its own objects and submits clears of its own colour; every submission runs whole (the
// device takes one call at a time) and every image ends with its thread's last colour.
void test_threads() {
  Rig r;
  CHECK(r.ready);
  if (!r.ready) return;
  constexpr uint32_t kThreads = 3, kRounds = 6;
  uint32_t ok[kThreads] = {};
  uint32_t last[kThreads] = {};
  std::vector<std::thread> threads;
  for (uint32_t n = 0; n < kThreads; ++n)
    threads.emplace_back([&, n]() {
      g::IImage* t = r.target();
      if (!t) return;
      for (uint32_t round = 0; round < kRounds; ++round) {
        g::ICommandBuffer* cb = r.dev.create_command_buffer();
        if (!cb) return;
        g::RenderPassBegin pass;
        pass.color = t;
        pass.clear_color_value = {float(n) / kThreads, float(round) / kRounds, 1.0f, 1.0f};
        cb->begin();
        cb->begin_render_pass(pass);
        cb->end_render_pass();
        ok[n] += r.dev.submit(cb);
        r.dev.destroy_command_buffer(cb);
      }
      last[n] = pixels_of(t)[0];
      r.dev.destroy_image(t);
    });
  for (std::thread& t : threads) t.join();
  for (uint32_t n = 0; n < kThreads; ++n) {
    CHECK(ok[n] == kRounds);
    CHECK(close(last[n], pack(float(n) / kThreads, float(kRounds - 1) / kRounds, 1.0f, 1.0f)));
  }
  CHECK(r.dev.live_objects() == 0 && r.dev.passes() == kThreads * kRounds);
}

// Running out of memory at every allocation of a device that clears, draws and presents: each failure is reported, and nothing is left.
void test_out_of_memory() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  const uint64_t heap = b.arena.live_heap_allocations(), device_memory = b.arena.live_device_allocations();
  bool completed = false;
  uint32_t failures = 0;
  // Every one of the first allocations, then every few (the back end allocates thousands of times for one program).
  for (uint32_t n = 0; n < 200000 && !completed; n += n < 300 ? 1 : n / 40) {
    b.arena.fail_after(n);
    {
      IntelGen8GraphicsDevice dev(b.arena, *b.gt);
      const auto run = [&]() {
        if (!dev.initialize()) return false;
        b.frame = dev.frame_address();
        g::ImageDesc d;
        d.extent = {W, H};
        d.usage = g::kImageColorAttachment;
        g::IImage* t = dev.create_image(d);
        if (!t) return false;
        g::ShaderModuleDesc vsd, fsd;
        vsd.stage = g::ShaderStage::Vertex;
        vsd.tgsi = kColorVs;
        fsd.stage = g::ShaderStage::Fragment;
        fsd.tgsi = kColorFs;
        g::IShaderModule* vs = dev.create_shader_module(vsd);
        g::IShaderModule* fs = dev.create_shader_module(fsd);
        if (!vs || !fs) return false;
        g::GraphicsPipelineDesc pd;
        pd.vertex_shader = vs;
        pd.fragment_shader = fs;
        pd.vertex_stride = 32;
        pd.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
        pd.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
        pd.attribute_count = 2;
        pd.varying_count = 1;
        pd.cull_mode = g::CullMode::None;
        g::IPipeline* pipe = dev.create_graphics_pipeline(pd);
        if (!pipe) return false;
        g::IBuffer* vb = dev.create_buffer(6 * 32, g::kBufferVertex);
        if (!vb) return false;
        float v[48];
        const float c[4] = {0, 1, 0, 1};
        rect(v, -1, -1, 1, 1, 0, c);
        fill(vb, v, sizeof v);
        g::ICommandBuffer* cb = dev.create_command_buffer();
        if (!cb) return false;
        g::RenderPassBegin pass;
        pass.color = t;
        pass.clear_color = true;
        cb->begin();
        cb->begin_render_pass(pass);
        cb->bind_pipeline(pipe);
        cb->bind_vertex_buffer(vb, 0);
        cb->draw(6);
        cb->end_render_pass();
        if (!dev.submit(cb)) return false;
        std::vector<uint32_t> p = pixels_of(t);
        const bool drawn = !p.empty() && p[0] == 0xFF00FF00u;
        if (!drawn) {
          printf("  allocation %u: ran, but the target has %08x\n", n, p.empty() ? 0u : p[0]);
          CHECK(false);
        }
        return drawn;
      };
      completed = run();
      if (!completed) {
        ++failures;
        const Gen8GdFailure f = dev.failure();
        // (A failed allocation inside the command recorder shows as NotRecorded.)
        // (The TGSI parser of the back end reports a failed allocation as a parse error: ShaderRefused.)
        if (f != Gen8GdFailure::OutOfMemory && f != Gen8GdFailure::NotRecorded && f != Gen8GdFailure::SubmitRefused &&
            f != Gen8GdFailure::ShaderRefused && f != Gen8GdFailure::None) {
          printf("  allocation %u: %s at line %u\n", n, gen8_gd_failure_name(f), dev.last_submit_failure());
          CHECK(false);
        }
      }
    }
    b.arena.clear_failures();
    CHECK(b.arena.live_device_allocations() == device_memory);
    if (b.arena.live_heap_allocations() != heap) {
      printf("  allocation %u: %llu heap allocations left\n", n, (unsigned long long)(b.arena.live_heap_allocations() - heap));
      CHECK(false);
      break;
    }
    if (!b.gt->running()) break;
  }
  CHECK(completed && failures > 3);
  if (!completed || failures <= 3) printf("  completed %d after %u failures\n", completed, failures);
}

}  // namespace

int main() {
  test_lifecycle();
  test_clear(0x1616);
  test_clear(0x22b0);
  test_triangle_and_depth();
  test_interpolation_and_cull();
  test_module_lifetime();
  test_blend_and_targets();
  test_instances_indices_constants();
  test_texture();
  test_refusals();
  test_present();
  test_hang_and_suspend();
  test_threads();
  test_out_of_memory();
  if (g_failed) {
    printf("IntelGen8GraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8GraphicsDeviceTest: all passed\n");
  return 0;
}
