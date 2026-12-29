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

// Host test of the Gen4 3D device (IntelGen4GraphicsDevice, checklist G13) on the whole-board model with a running IntelGen4Core: every
// batch the device submits is run, where the ring's command streamer meets it, by the 3D pipeline model (tests/FakeIntelGen4Render.hpp,
// every kernel executed on the EU models) reading GPU memory through the GTT the driver wrote. On 965G, G45 and Ironlake: clears of
// colour and Y-tiled depth, smooth and flat triangles, the depth test, blending, R8G8B8A8 targets, indexed draws with a base vertex, the
// scissor and the viewport, batches and heaps that fill up, the program cache, textures and samplers as the state reaches the GPU, the
// cull state, present through the blitter, a hung batch, and every refusal of the device.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelGen4Board.hpp"
#include "FakeIntelGen4Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4GraphicsDevice.hpp"

using namespace hardware::intel_gen4;
using hardware::intel_mem::MemStatus;
namespace g = graphics;
namespace fr = fake_intel_gen4_render;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t k965G = 0x29A2, kG45 = 0x2E22, kIronlake = 0x0042;
constexpr uint16_t kDevices[] = {k965G, kG45, kIronlake};
constexpr uint32_t kW = 64, kH = 64;

const char* kVertex = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* kVertexScaled =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..2]\n"
    "MAD OUT[0], IN[0], CONST[0], CONST[1]\nMOV OUT[1], IN[1]\nEND\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nMOV OUT[0], IN[0]\nEND\n";
const char* kFragmentTinted =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL CONST[0..2]\nMUL OUT[0], IN[0], CONST[2]\nEND\n";
const char* kFragmentFlat = "FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL OUT[0], COLOR[0]\nMOV OUT[0], IN[0]\nEND\n";
const char* kFragmentTextured =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL SAMP[0..1]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 2D, FLOAT\n"
    "DCL TEMP[0..1]\nTEX TEMP[0], IN[0], SAMP[0], 2D\nTEX TEMP[1], IN[0], SAMP[1], 2D\nADD OUT[0], TEMP[0], TEMP[1]\nEND\n";

struct Vertex {
  float pos[4];
  float color[4];
};

// The board, a running core, the device, and the pipeline model behind the render ring.
struct Machine {
  explicit Machine(uint16_t id, const GdLimits& limits = {}) : board(id) {
    core = IntelGen4Core::create(board.config());
    CHECK(core && core->start() == MemStatus::Ok);
    memory.page = [this](uint32_t a) { return board.ggtt_page(a); };
    board.on_batch = [this](const drivertest::BatchStart& b) { run(b); };
    device = UniquePointer<IntelGen4GraphicsDevice>::make(board.arena, board.arena, *core, limits);
    CHECK(device && device->initialize() == MemStatus::Ok);
    batch_dwords = limits.batch_bytes / 4;
  }
  ~Machine() {
    device = UniquePointer<IntelGen4GraphicsDevice>();
    if (core) core->stop();
  }
  void run(const drivertest::BatchStart& b) {
    ++batches;
    std::vector<uint32_t> words(batch_dwords);
    for (uint32_t i = 0; i < batch_dwords; ++i) words[i] = memory.in(b.address + 4 * i, 4) ? memory.r32(b.address + 4 * i) : 0;
    last_batch = words;
    fr::RenderModel model(board.group, memory);
    if (!model.run(words)) {
      ++model_failures;
      if (!quiet_model) printf("  model: %s\n", model.error() ? model.error() : "?");
    }
    stats.draws += model.stats().draws;
    stats.pixels_written += model.stats().pixels_written;
    stats.depth_failed += model.stats().depth_failed;
    stats.clipped += model.stats().clipped;
  }
  // The colour image as 0xAARRGGBB values.
  std::vector<uint32_t> pixels(g::IImage* image) {
    const g::Extent2D e = image->extent();
    std::vector<uint32_t> out(e.width * e.height, 0);
    CHECK(image->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
    return out;
  }
  // A D32 depth value of a Y-tiled image (9.2), read through the GTT.
  float depth(g::IImage* image, uint32_t pitch, uint32_t x, uint32_t y) {
    const uint32_t xb = x * 4;
    const uint32_t a = device->gpu_address(image) + ((y / 32) * (pitch / 128) + xb / 128) * 4096 + ((xb % 128) / 16) * 512 + (y % 32) * 16 + xb % 16;
    return fr::bf(memory.r32(a));
  }

  drivertest::IntelGen4Board board;
  UniquePointer<IntelGen4Core> core;
  UniquePointer<IntelGen4GraphicsDevice> device;
  fr::Memory memory;
  fr::Stats stats;
  uint32_t batch_dwords = 0, batches = 0, model_failures = 0;
  bool quiet_model = false;   // a test that only decodes state the model cannot run (culling) sets it
  std::vector<uint32_t> last_batch;
};

g::IImage* color_image(IntelGen4GraphicsDevice& d, g::Format f = g::Format::B8G8R8A8Unorm, uint32_t usage = g::kImageColorAttachment) {
  g::ImageDesc desc;
  desc.extent = {kW, kH};
  desc.format = f;
  desc.usage = usage;
  return d.create_image(desc);
}
g::IImage* depth_image(IntelGen4GraphicsDevice& d) {
  g::ImageDesc desc;
  desc.extent = {kW, kH};
  desc.format = g::Format::D32Float;
  desc.usage = g::kImageDepthAttachment;
  return d.create_image(desc);
}
g::IShaderModule* module(IntelGen4GraphicsDevice& d, g::ShaderStage stage, const char* text, bool gl = false) {
  g::ShaderModuleDesc desc;
  desc.stage = stage;
  desc.tgsi = text;
  desc.tgsi_gl = gl;
  g::IShaderModule* m = d.create_shader_module(desc);
  if (!m) printf("  module: %s\n", d.last_message());
  return m;
}
g::GraphicsPipelineDesc pipeline_desc(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = sizeof(Vertex);
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  p.attributes[1] = {1, g::VertexFormat::Float4, 16};
  p.attribute_count = 2;
  p.varying_count = 1;
  p.cull_mode = g::CullMode::None;
  return p;
}
g::IBuffer* vertex_buffer(IntelGen4GraphicsDevice& d, const std::vector<Vertex>& v) {
  g::IBuffer* b = d.create_buffer(v.size() * sizeof(Vertex), g::kBufferVertex);
  if (!b) return nullptr;
  ByteView m = b->map();
  memcpy(m.data(), v.data(), v.size() * sizeof(Vertex));
  b->unmap();
  return b;
}
g::RenderPassBegin pass(g::IImage* color, g::IImage* depth, g::Vec4 clear = {0, 0, 0, 1}, float z = 1.0f) {
  g::RenderPassBegin p;
  p.color = color;
  p.depth = depth;
  p.clear_color_value = clear;
  p.clear_depth_value = z;
  return p;
}
bool close_pixel(uint32_t got, uint32_t want, uint32_t tolerance) {
  for (uint32_t k = 0; k < 4; ++k) {
    const int a = int((got >> (8 * k)) & 0xFF), b = int((want >> (8 * k)) & 0xFF);
    if (a - b > int(tolerance) || b - a > int(tolerance)) return false;
  }
  return true;
}
uint32_t argb(float r, float gr, float b, float a) {
  auto q = [](float v) { return uint32_t(lrintf((v < 0 ? 0 : (v > 1 ? 1 : v)) * 255.0f)); };
  return q(b) | q(gr) << 8 | q(r) << 16 | q(a) << 24;
}
// Pixel (x, y) of the target for a clip-space position (the interface's +Y down).
void to_window(float cx, float cy, float* x, float* y) {
  *x = (cx + 1) * kW / 2;
  *y = (cy + 1) * kH / 2;
}
// Whether the centre of pixel (x, y) is inside the window-space triangle by more than `margin` pixels (1), outside by more (0), or too
// close to an edge to tell (-1).
int inside(const float sx[3], const float sy[3], uint32_t x, uint32_t y, float margin) {
  const float px = float(x) + 0.5f, py = float(y) + 0.5f;
  const float det = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
  bool in = true, clear = true;
  for (uint32_t k = 0; k < 3; ++k) {
    const uint32_t a = (k + 1) % 3, b = (k + 2) % 3;
    const float e = ((sx[b] - sx[a]) * (py - sy[a]) - (sy[b] - sy[a]) * (px - sx[a])) / det;
    const float len = sqrtf((sx[b] - sx[a]) * (sx[b] - sx[a]) + (sy[b] - sy[a]) * (sy[b] - sy[a]));
    const float dist = e * fabsf(det) / len;
    in = in && dist > 0;
    clear = clear && fabsf(dist) > margin;
  }
  return clear ? (in ? 1 : 0) : -1;
}

// Where the commands of a batch start, up to MI_BATCH_BUFFER_END, walked by the lengths of 10.1 (as the pipeline model does).
std::vector<size_t> headers(const std::vector<uint32_t>& batch, GenIndex gen) {
  std::vector<size_t> out;
  size_t i = 0;
  while (i < batch.size()) {
    const uint32_t h = batch[i], type = h >> 29;
    uint32_t len = 1;
    if (type == 0) {
      const uint32_t op = (h >> 23) & 0x3F;
      if (op == 0x0A) break;
      len = op < 0x10 ? 1u : (h & 0x3Fu) + 2u;
    } else if (type == 3) {
      const uint32_t top = h & 0xFFFF0000u, slot = gen_slot(gen);
      len = top == cmd::PipelineSelect::kHeader[slot] || top == cmd::StateVfStatistics3d::kHeader[slot] ? 1u : (h & 0xFFu) + 2u;
    } else {
      len = (h & 0xFFu) + 2u;
    }
    out.push_back(i);
    i += len;
  }
  return out;
}

// --- Tests ---------------------------------------------------------------------------------------------------------------------------

void test_info_and_resources() {
  Machine m(kG45);
  IntelGen4GraphicsDevice& d = *m.device;
  const g::DeviceInfo i = d.info();
  CHECK(i.accelerated && i.kind == g::DeviceKind::Gpu && i.max_push_constant_bytes == kGdPushConstantBytes);
  CHECK(i.features == (g::kFeatureBlendState | g::kFeatureAddressModes | g::kFeatureLines) && i.features2 == 0 && i.features3 == 0 && i.features4 == 0);
  CHECK(i.limits.color_targets == 1 && i.limits.vertex_buffers == 8 && i.limits.texture_units == 16 && i.limits.varyings == 7 && !i.limits.stencil);
  CHECK(d.max_image_dimension() == 8192 && i.blend_constant);
  // Images the device takes and those it refuses.
  g::IImage* ok = color_image(d, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImageSampled | g::kImagePresent);
  CHECK(ok != nullptr && d.gpu_address(ok) != 0 && (d.gpu_address(ok) & 4095) == 0);
  CHECK(color_image(d, g::Format::R8G8B8A8Unorm, g::kImageColorAttachment | g::kImagePresent) == nullptr);   // (the display takes BGRA)
  CHECK(color_image(d, g::Format::R16G16B16A16Float) == nullptr);
  CHECK(color_image(d, g::Format::B8G8R8A8Unorm, g::kImageStorage | g::kImageSampled) == nullptr);
  g::ImageDesc desc;
  desc.extent = {kW, kH};
  desc.format = g::Format::D32Float;
  desc.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(d.create_image(desc) == nullptr);   // (limits.sampled_depth is clear)
  desc.usage = g::kImageDepthAttachment;
  desc.stencil = true;
  CHECK(d.create_image(desc) == nullptr);   // (no stencil)
  desc.stencil = false;
  desc.samples = 4;
  CHECK(d.create_image(desc) == nullptr);
  desc.samples = 1;
  desc.extent = {8193, 4};
  CHECK(d.create_image(desc) == nullptr);
  desc.extent = {0, 4};
  CHECK(d.create_image(desc) == nullptr);
  desc.extent = {kW, kH};
  desc.format = g::Format::B8G8R8A8Unorm;
  desc.usage = g::kImageSampled;
  desc.mip_levels = 8;
  CHECK(d.create_image(desc) == nullptr);   // (64 x 64 has 7 levels)
  desc.mip_levels = 7;
  g::IImage* mips = d.create_image(desc);
  CHECK(mips != nullptr);
  // Buffers: vertex and index only.
  CHECK(d.create_buffer(64, g::kBufferStorage) == nullptr && d.create_buffer(0, g::kBufferVertex) == nullptr);
  g::IBuffer* b = d.create_buffer(100, g::kBufferVertex | g::kBufferIndex);
  CHECK(b != nullptr && b->size() == 100 && b->map().size() == 100 && d.gpu_address(b) != 0);
  // Pixels in and out, a rectangle, every level and the box filter between them.
  std::vector<uint32_t> pix(kW * kH);
  for (uint32_t k = 0; k < pix.size(); ++k) pix[k] = 0xFF000000u | (k * 2654435761u >> 8);
  CHECK(ok->write_pixels(ArrayView<const uint32_t>(pix.data(), pix.size())));
  CHECK(m.pixels(ok) == pix);
  const uint32_t patch[4] = {0x11223344, 0x55667788, 0x99AABBCC, 0xDDEEFF00};
  CHECK(ok->write_rect(g::Rect2D{3, 5, 2, 2}, ArrayView<const uint32_t>(patch, 4), 2));
  std::vector<uint32_t> back = m.pixels(ok);
  CHECK(back[5 * kW + 3] == patch[0] && back[5 * kW + 4] == patch[1] && back[6 * kW + 3] == patch[2] && back[6 * kW + 4] == patch[3] && back[0] == pix[0]);
  CHECK(!ok->write_rect(g::Rect2D{63, 0, 2, 1}, ArrayView<const uint32_t>(patch, 4), 2));
  std::vector<uint32_t> white(kW * kH, 0xFFFFFFFFu);
  CHECK(mips->write_pixels(ArrayView<const uint32_t>(white.data(), white.size())) && mips->generate_mipmaps());
  uint32_t one = 0;
  CHECK(mips->read_mip_pixels(6, ArrayView<uint32_t>(&one, 1)) && one == 0xFFFFFFFFu);
  std::vector<uint32_t> l3(64);
  CHECK(mips->read_mip_pixels(3, ArrayView<uint32_t>(l3.data(), l3.size())) && l3[63] == 0xFFFFFFFFu);
  // An R8G8B8A8 image keeps R, G, B, A in memory; the interface's values stay 0xAARRGGBB.
  g::IImage* rgba = color_image(d, g::Format::R8G8B8A8Unorm, g::kImageSampled);
  const uint32_t px = 0x80112233u;
  std::vector<uint32_t> fill(kW * kH, px);
  CHECK(rgba->write_pixels(ArrayView<const uint32_t>(fill.data(), fill.size())));
  CHECK(m.memory.r32(d.gpu_address(rgba)) == 0x80332211u && m.pixels(rgba)[7] == px);
  // Not the device's objects.
  CHECK(d.gpu_address(static_cast<g::IImage*>(nullptr)) == 0);
  d.destroy_image(ok);
  d.destroy_image(mips);
  d.destroy_image(rgba);
  d.destroy_buffer(b);
}

void test_clear() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* c = color_image(d);
    g::IImage* z = depth_image(d);
    g::IImage* rgba = color_image(d, g::Format::R8G8B8A8Unorm);
    CHECK(c && z && rgba);
    g::ICommandBuffer* cb = d.create_command_buffer();
    cb->begin();
    cb->begin_render_pass(pass(c, z, {1, 0.5f, 0, 1}, 0.25f));
    cb->end_render_pass();
    cb->begin_render_pass(pass(rgba, nullptr, {0, 0, 1, 0.5f}));
    cb->end_render_pass();
    const bool ok = d.submit(cb);
    if (!ok) printf("  [%04x] clear: %s at %s\n", id, gd_failure_name(d.failure()), d.failed_step());
    CHECK(ok && m.model_failures == 0 && m.batches == 1);
    const std::vector<uint32_t> p = m.pixels(c);
    uint32_t bad = 0;
    for (uint32_t v : p) bad += !close_pixel(v, argb(1, 0.5f, 0, 1), 1);
    CHECK(bad == 0);
    const std::vector<uint32_t> q = m.pixels(rgba);
    bad = 0;
    for (uint32_t v : q) bad += !close_pixel(v, argb(0, 0, 1, 0.5f), 1);
    CHECK(bad == 0);
    // The depth image holds the clear value everywhere (the clear draw writes depth with the test ALWAYS).
    bad = 0;
    for (uint32_t y = 0; y < kH; y += 7)
      for (uint32_t x = 0; x < kW; x += 5) bad += fabsf(m.depth(z, 256, x, y) - 0.25f) > 1e-6f;
    CHECK(bad == 0);
    // A depth-only clear leaves the colour alone; no clear at all runs nothing.
    g::RenderPassBegin keep = pass(c, z, {0, 0, 0, 0}, 0.75f);
    keep.clear_color = false;
    cb->begin();
    cb->begin_render_pass(keep);
    cb->end_render_pass();
    CHECK(d.submit(cb) && m.pixels(c)[100] == p[100] && fabsf(m.depth(z, 256, 10, 10) - 0.75f) < 1e-6f);
    const uint32_t before = m.batches;
    keep.clear_depth = false;
    cb->begin();
    cb->begin_render_pass(keep);
    cb->end_render_pass();
    CHECK(d.submit(cb) && m.batches == before);
    d.destroy_command_buffer(cb);
  }
}

// A smooth triangle: inside pixels interpolate the vertex colours (linear here: w is 1), outside ones keep the clear colour.
void test_triangle() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* c = color_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    g::IPipeline* p = d.create_graphics_pipeline(pipeline_desc(vs, fs));
    CHECK(p != nullptr);
    const std::vector<Vertex> v = {{{-0.8f, -0.8f, 0.5f, 1}, {1, 0, 0, 1}}, {{0.9f, -0.6f, 0.5f, 1}, {0, 1, 0, 1}}, {{-0.2f, 0.9f, 0.5f, 1}, {0, 0, 1, 1}}};
    g::IBuffer* vb = vertex_buffer(d, v);
    g::ICommandBuffer* cb = d.create_command_buffer();
    cb->begin();
    cb->begin_render_pass(pass(c, nullptr, {0, 0, 0, 1}));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    cb->end_render_pass();
    const bool ok = d.submit(cb);
    if (!ok) printf("  [%04x] triangle: %s at %s\n", id, gd_failure_name(d.failure()), d.failed_step());
    CHECK(ok && m.model_failures == 0);
    const std::vector<uint32_t> px = m.pixels(c);
    float sx[3], sy[3];
    for (uint32_t k = 0; k < 3; ++k) to_window(v[k].pos[0], v[k].pos[1], &sx[k], &sy[k]);
    uint32_t in = 0, out = 0, bad = 0;
    for (uint32_t y = 0; y < kH; ++y)
      for (uint32_t x = 0; x < kW; ++x) {
        const int r = inside(sx, sy, x, y, 0.05f);
        if (r < 0) continue;
        const uint32_t got = px[y * kW + x];
        if (r == 0) {
          ++out;
          bad += got != 0xFF000000u;
          continue;
        }
        ++in;
        // Barycentric weights of the pixel centre.
        const float X = float(x) + 0.5f, Y = float(y) + 0.5f;
        const float det = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
        const float l1 = ((X - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (Y - sy[0])) / det;
        const float l2 = ((sx[1] - sx[0]) * (Y - sy[0]) - (X - sx[0]) * (sy[1] - sy[0])) / det;
        const float l0 = 1 - l1 - l2;
        bad += !close_pixel(got, argb(l0, l1, l2, 1), 2);
      }
    CHECK(bad == 0 && in > 800 && out > 1000);
    // (+Y down: the vertex at clip y 0.9 is near the bottom row)
    CHECK(px[60 * kW + 26] != 0xFF000000u || inside(sx, sy, 26, 60, 0.05f) != 1);
    d.destroy_command_buffer(cb);
    d.destroy_buffer(vb);
    d.destroy_pipeline(p);
    d.destroy_shader_module(vs);
    d.destroy_shader_module(fs);
  }
}

// Constants (CONST[0..2] shared by both kernels), flat shading with Direct3D's and GL's provoking vertex, an index buffer with a base
// vertex.
void test_constants_flat_indexed() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* c = color_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertexScaled);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragmentTinted);
    g::IShaderModule* flat = module(d, g::ShaderStage::Fragment, kFragmentFlat);
    g::IShaderModule* flat_gl = module(d, g::ShaderStage::Fragment, kFragmentFlat, true);
    g::IPipeline* tinted = d.create_graphics_pipeline(pipeline_desc(vs, fs));
    g::IPipeline* first = d.create_graphics_pipeline(pipeline_desc(vs, flat));
    g::IPipeline* last = d.create_graphics_pipeline(pipeline_desc(vs, flat_gl));
    CHECK(tinted && first && last);
    // Six vertices; the index buffer draws vertices 3, 4, 5 through indices 0, 1, 2 and a base vertex of 3.
    const std::vector<Vertex> v = {{{0, 0, 0, 1}, {0, 0, 0, 1}},          {{0, 0, 0, 1}, {0, 0, 0, 1}},         {{0, 0, 0, 1}, {0, 0, 0, 1}},
                                   {{-0.5f, -0.5f, 0.5f, 1}, {1, 0, 0, 1}}, {{0.5f, -0.5f, 0.5f, 1}, {0, 1, 0, 1}}, {{0, 0.5f, 0.5f, 1}, {0, 0, 1, 1}}};
    g::IBuffer* vb = vertex_buffer(d, v);
    g::IBuffer* ib = d.create_buffer(8, g::kBufferIndex);
    const uint16_t idx[4] = {0, 1, 2, 0};
    memcpy(ib->map().data(), idx, sizeof(idx));
    // CONST[0] scale, CONST[1] offset (the triangle moved right by 0.4), CONST[2] the tint.
    const float k[12] = {1, 1, 1, 1, 0.4f, 0, 0, 0, 1, 0.5f, 0.5f, 1};
    g::ICommandBuffer* cb = d.create_command_buffer();
    for (int which = 0; which < 3; ++which) {
      cb->begin();
      cb->begin_render_pass(pass(c, nullptr, {0, 0, 0, 1}));
      cb->bind_pipeline(which == 0 ? tinted : which == 1 ? first : last);
      cb->bind_vertex_buffer(vb);
      cb->bind_index_buffer(ib, g::IndexType::Uint16);
      cb->push_constants(k, sizeof(k));
      cb->draw_indexed(3, 0, 3);
      cb->end_render_pass();
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] indexed %d: %s at %s\n", id, which, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
      const std::vector<uint32_t> px = m.pixels(c);
      // The centroid (clip 0.4, -0.1667): pixel (44, 26).
      const uint32_t centre = px[26 * kW + 44];
      if (which == 0) CHECK(close_pixel(centre, argb(1.0f / 3, 0.5f / 3, 0.5f / 3, 1), 3));
      if (which == 1) CHECK(centre == 0xFFFF0000u);   // the first vertex (Direct3D)
      if (which == 2) CHECK(centre == 0xFF0000FFu);   // the last vertex (the GL translator's)
      CHECK(px[26 * kW + 12] == 0xFF000000u);          // left of the moved triangle
    }
    CHECK(tinted && static_cast<const g::IPipeline*>(tinted)->constant_bytes() == 48);
    d.destroy_command_buffer(cb);
  }
}

// The depth test against a Y-tiled D32 buffer, and blending.
void test_depth_and_blend() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* c = color_image(d);
    g::IImage* z = depth_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
    pd.depth_test = true;
    pd.depth_write = true;
    pd.depth_compare = g::CompareOp::Less;
    g::IPipeline* depth = d.create_graphics_pipeline(pd);
    g::GraphicsPipelineDesc bd = pipeline_desc(vs, fs);
    bd.alpha_blend = true;
    g::IPipeline* blend = d.create_graphics_pipeline(bd);
    CHECK(depth && blend);
    // A near triangle (z 0.2) first, then a far full-screen quad (z 0.6): the quad shows around the triangle only. Then a 50% white
    // quad blended over all of it (no depth test).
    const std::vector<Vertex> v = {{{-0.5f, -0.5f, 0.2f, 1}, {1, 0, 0, 1}}, {{0.5f, -0.5f, 0.2f, 1}, {1, 0, 0, 1}}, {{0, 0.5f, 0.2f, 1}, {1, 0, 0, 1}},
                                   {{-1, -1, 0.6f, 1}, {0, 1, 0, 1}},       {{1, -1, 0.6f, 1}, {0, 1, 0, 1}},       {{1, 1, 0.6f, 1}, {0, 1, 0, 1}},
                                   {{-1, -1, 0.6f, 1}, {0, 1, 0, 1}},       {{1, 1, 0.6f, 1}, {0, 1, 0, 1}},        {{-1, 1, 0.6f, 1}, {0, 1, 0, 1}},
                                   {{-1, -1, 0, 1}, {1, 1, 1, 0.5f}},       {{1, -1, 0, 1}, {1, 1, 1, 0.5f}},       {{1, 1, 0, 1}, {1, 1, 1, 0.5f}},
                                   {{-1, -1, 0, 1}, {1, 1, 1, 0.5f}},       {{1, 1, 0, 1}, {1, 1, 1, 0.5f}},        {{-1, 1, 0, 1}, {1, 1, 1, 0.5f}}};
    g::IBuffer* vb = vertex_buffer(d, v);
    g::ICommandBuffer* cb = d.create_command_buffer();
    cb->begin();
    cb->begin_render_pass(pass(c, z, {0, 0, 0, 1}, 1.0f));
    cb->bind_pipeline(depth);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    cb->draw(6, 3);
    cb->end_render_pass();
    bool ok = d.submit(cb);
    if (!ok) printf("  [%04x] depth: %s at %s\n", id, gd_failure_name(d.failure()), d.failed_step());
    CHECK(ok && m.model_failures == 0 && m.stats.depth_failed > 0);
    std::vector<uint32_t> px = m.pixels(c);
    CHECK(px[32 * kW + 32] == 0xFFFF0000u && px[2 * kW + 2] == 0xFF00FF00u && px[61 * kW + 61] == 0xFF00FF00u);
    CHECK(fabsf(m.depth(z, 256, 32, 32) - 0.2f) < 1e-5f && fabsf(m.depth(z, 256, 2, 2) - 0.6f) < 1e-5f);
    // Blending over the result; the pass keeps colour and depth (no clear).
    g::RenderPassBegin keep = pass(c, z);
    keep.clear_color = keep.clear_depth = false;
    cb->begin();
    cb->begin_render_pass(keep);
    cb->bind_pipeline(blend);
    cb->bind_vertex_buffer(vb);
    cb->draw(6, 9);
    cb->end_render_pass();
    ok = d.submit(cb);
    CHECK(ok && m.model_failures == 0);
    px = m.pixels(c);
    // Red -> (1, 0.5, 0.5); green -> (0.5, 1, 0.5); alpha 0.5 * 0.5 + 1 * 0.5 = 0.75.
    CHECK(close_pixel(px[32 * kW + 32], 0xBFFF8080u, 1) && close_pixel(px[2 * kW + 2], 0xBF80FF80u, 1));
    // The depth state reached CC: the depth pipeline's LESS test and write.
    d.destroy_command_buffer(cb);
  }
}

// The scissor cuts a full-screen quad; a viewport puts it in one quadrant.
void test_scissor_viewport() {
  Machine m(kIronlake);
  IntelGen4GraphicsDevice& d = *m.device;
  g::IImage* c = color_image(d);
  g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
  g::IPipeline* p = d.create_graphics_pipeline(pipeline_desc(vs, fs));
  const std::vector<Vertex> v = {{{-1, -1, 0.5f, 1}, {1, 1, 1, 1}}, {{1, -1, 0.5f, 1}, {1, 1, 1, 1}}, {{1, 1, 0.5f, 1}, {1, 1, 1, 1}},
                                 {{-1, -1, 0.5f, 1}, {1, 1, 1, 1}}, {{1, 1, 0.5f, 1}, {1, 1, 1, 1}}, {{-1, 1, 0.5f, 1}, {1, 1, 1, 1}}};
  g::IBuffer* vb = vertex_buffer(d, v);
  g::ICommandBuffer* cb = d.create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass(c, nullptr));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->set_scissor(g::Rect2D{10, 20, 30, 5});
  cb->draw(6);
  cb->end_render_pass();
  CHECK(d.submit(cb) && m.model_failures == 0);
  std::vector<uint32_t> px = m.pixels(c);
  uint32_t white = 0, bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) {
      const bool in = x >= 10 && x < 40 && y >= 20 && y < 25;
      white += px[y * kW + x] == 0xFFFFFFFFu;
      bad += px[y * kW + x] != (in ? 0xFFFFFFFFu : 0xFF000000u);
    }
  CHECK(bad == 0 && white == 150);
  // The viewport: the bottom-right quadrant (rows 32 and down: +Y down).
  cb->begin();
  cb->begin_render_pass(pass(c, nullptr));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->set_viewport(g::Viewport{32, 32, 32, 32, 0, 1});
  cb->draw(6);
  cb->end_render_pass();
  CHECK(d.submit(cb) && m.model_failures == 0);
  px = m.pixels(c);
  bad = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) bad += px[y * kW + x] != ((x >= 32 && y >= 32) ? 0xFFFFFFFFu : 0xFF000000u);
  CHECK(bad == 0);
  // An empty scissor draws nothing (and is no error).
  cb->begin();
  cb->begin_render_pass(pass(c, nullptr, {0, 0, 1, 1}));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->set_scissor(g::Rect2D{70, 0, 10, 10});
  cb->draw(6);
  cb->end_render_pass();
  CHECK(d.submit(cb) && m.pixels(c)[0] == 0xFF0000FFu);
  d.destroy_command_buffer(cb);
}

// Small batches and heaps: many draws spill into several batches, each with its own prologue, and the picture is whole.
void test_batch_spill() {
  for (uint16_t id : {k965G, kIronlake}) {
    GdLimits limits;
    limits.batch_bytes = 4096;
    limits.heap_bytes = 16384;
    Machine m(id, limits);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* c = color_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    g::IPipeline* p = d.create_graphics_pipeline(pipeline_desc(vs, fs));
    // 64 squares of 8 x 8 pixels (two triangles each), one per draw, each its own colour.
    std::vector<Vertex> v;
    for (uint32_t s = 0; s < 64; ++s) {
      const float x0 = float(s % 8) / 4 - 1, y0 = float(s / 8) / 4 - 1, x1 = x0 + 0.25f, y1 = y0 + 0.25f;
      const float r = float(s % 8) / 7, gr = float(s / 8) / 7;
      const float q[6][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1}};
      for (const auto& xy : q) v.push_back({{xy[0], xy[1], 0.5f, 1}, {r, gr, 1, 1}});
    }
    g::IBuffer* vb = vertex_buffer(d, v);
    g::ICommandBuffer* cb = d.create_command_buffer();
    cb->begin();
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    for (uint32_t s = 0; s < 64; ++s) cb->draw(6, s * 6);
    cb->end_render_pass();
    const bool ok = d.submit(cb);
    if (!ok) printf("  [%04x] spill: %s at %s\n", id, gd_failure_name(d.failure()), d.failed_step());
    CHECK(ok && m.model_failures == 0 && m.batches > 2 && d.batches_submitted() == m.batches);
    const std::vector<uint32_t> px = m.pixels(c);
    uint32_t bad = 0;
    for (uint32_t s = 0; s < 64; ++s) {
      const uint32_t x = (s % 8) * 8 + 4, y = (s / 8) * 8 + 4;
      bad += !close_pixel(px[y * kW + x], argb(float(s % 8) / 7, float(s / 8) / 7, 1, 1), 1);
    }
    CHECK(bad == 0);
    d.destroy_command_buffer(cb);
  }
}

// The program cache: pipelines with the same modules and depth state share a program; another state or module makes another.
// A clip-space position for window position (x, y) of the 64 x 64 target (the inverse of to_window).
float clip_x(float x) { return x * 2 / kW - 1; }
float clip_y(float y) { return y * 2 / kH - 1; }
Vertex at(float x, float y, float z, float r, float gr, float b) { return Vertex{{clip_x(x), clip_y(y), z, 1}, {r, gr, b, 1}}; }

// Lines and points (kFeatureLines): one-pixel aliased lines without their last pixel, smooth colours along the line (the setup kernel's
// line gradient: the projection on the line), flat colours from the first or the last vertex, a line clipped at the far plane by the
// clip kernel, lines of a culling pipeline (never culled), one-pixel points, a depth-tested line, an incomplete last line, indexed lines.
void test_lines_points() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* c = color_image(d);
    g::IImage* z = depth_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    g::IShaderModule* flat = module(d, g::ShaderStage::Fragment, kFragmentFlat);
    g::IShaderModule* flat_gl = module(d, g::ShaderStage::Fragment, kFragmentFlat, true);
    g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
    pd.cull_mode = g::CullMode::Back;   // (lines and points are not culled; the model refuses a culling SF state)
    g::IPipeline* smooth = d.create_graphics_pipeline(pd);
    g::IPipeline* first = d.create_graphics_pipeline(pipeline_desc(vs, flat));
    g::IPipeline* last = d.create_graphics_pipeline(pipeline_desc(vs, flat_gl));
    pd = pipeline_desc(vs, fs);
    pd.depth_test = true;
    pd.depth_compare = g::CompareOp::Less;
    pd.depth_write = true;
    g::IPipeline* tested = d.create_graphics_pipeline(pd);
    CHECK(smooth && first && last && tested);
    g::ICommandBuffer* cb = d.create_command_buffer();
    auto draw = [&](g::IPipeline* p, g::PrimitiveTopology t, const std::vector<Vertex>& v, uint32_t count, g::IImage* depth = nullptr, float zclear = 1.0f) {
      g::IBuffer* vb = vertex_buffer(d, v);
      cb->begin();
      cb->begin_render_pass(pass(c, depth, {0, 0, 0, 1}, zclear));
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer(vb);
      cb->set_primitive_topology(t);
      cb->draw(count);
      cb->end_render_pass();
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] lines: %s at %s\n", id, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
      d.destroy_buffer(vb);
      return m.pixels(c);
    };
    auto lit = [](const std::vector<uint32_t>& px) {
      uint32_t n = 0;
      for (uint32_t v : px) n += v != 0xFF000000u;
      return n;
    };

    // An x-major smooth line from window (4.5, 10.5) red to (60.5, 30.5) green: one pixel per column 4 to 59 (the row nearest the line
    // at the pixel centre), nothing at column 60 (the last pixel), the colour by the projection of the centre on the line. The third
    // vertex (an incomplete second line) is not drawn.
    {
      const std::vector<Vertex> v = {at(4.5f, 10.5f, 0.5f, 1, 0, 0), at(60.5f, 30.5f, 0.5f, 0, 1, 0), at(10.5f, 50.5f, 0.5f, 0, 0, 1)};
      const std::vector<uint32_t> px = draw(smooth, g::PrimitiveTopology::LineList, v, 3);
      uint32_t bad = 0;
      for (uint32_t x = 4; x < 60; ++x) {
        const float t = float(x - 4) / 56;
        const uint32_t y = uint32_t(ceilf(10 + t * 20 - 0.5f));   // (the row whose centre is within [-0.5, 0.5) of the line)
        const float proj = (float(x - 4) * 56 + float(y - 10) * 20) / (56.0f * 56 + 20.0f * 20);
        bad += !close_pixel(px[y * kW + x], argb(1 - proj, proj, 0, 1), 3);
      }
      CHECK(bad == 0 && lit(px) == 56 && px[30 * kW + 60] == 0xFF000000u);
    }
    // A y-major line drawn twice with flat colours: Direct3D's first vertex, then the GL translator's last vertex.
    for (int which = 0; which < 2; ++which) {
      const std::vector<Vertex> v = {at(20.5f, 5.5f, 0.5f, 1, 0, 0), at(26.5f, 40.5f, 0.5f, 0, 0, 1)};
      const std::vector<uint32_t> px = draw(which == 0 ? first : last, g::PrimitiveTopology::LineList, v, 2);
      uint32_t bad = 0;
      for (uint32_t y = 5; y < 40; ++y) {
        const uint32_t x = uint32_t(ceilf(20 + float(y - 5) / 35 * 6 - 0.5f));
        bad += px[y * kW + x] != (which == 0 ? 0xFFFF0000u : 0xFF0000FFu);
      }
      CHECK(bad == 0 && lit(px) == 35);
    }
    // Points: the pixel each position falls in.
    {
      const std::vector<Vertex> v = {at(10.3f, 50.7f, 0.5f, 1, 0, 0), at(33.9f, 2.2f, 0.5f, 0, 1, 0), at(63.5f, 63.5f, 0.5f, 0, 0, 1)};
      const std::vector<uint32_t> px = draw(smooth, g::PrimitiveTopology::PointList, v, 3);
      CHECK(px[50 * kW + 10] == 0xFFFF0000u && px[2 * kW + 33] == 0xFF00FF00u && px[63 * kW + 63] == 0xFF0000FFu && lit(px) == 3);
    }
    // A line from z 0.5 to 1.5 is clipped at the far plane (z = w) halfway: columns 4 to 31 are drawn, the rest is not.
    {
      const uint64_t clipped = m.stats.clipped;
      const std::vector<Vertex> v = {at(4.5f, 20.5f, 0.5f, 1, 0, 0), at(60.5f, 20.5f, 1.5f, 0, 1, 0)};
      const std::vector<uint32_t> px = draw(smooth, g::PrimitiveTopology::LineList, v, 2);
      uint32_t bad = 0;
      for (uint32_t x = 4; x < 32; ++x) {
        const float t = float(x - 4) / 56;
        bad += !close_pixel(px[20 * kW + x], argb(1 - t, t, 0, 1), 3);
      }
      for (uint32_t x = 33; x < kW; ++x) bad += px[20 * kW + x] != 0xFF000000u;
      CHECK(bad == 0 && m.stats.clipped > clipped && lit(px) <= 29 && lit(px) >= 28);
    }
    // The depth test: a line at z 0.5 behind a depth of 0.25 (LESS) draws nothing, in front of 0.75 draws, and writes 0.5.
    {
      const std::vector<Vertex> v = {at(4.5f, 12.5f, 0.5f, 1, 1, 1), at(40.5f, 12.5f, 0.5f, 1, 1, 1)};
      CHECK(lit(draw(tested, g::PrimitiveTopology::LineList, v, 2, z, 0.25f)) == 0);
      CHECK(lit(draw(tested, g::PrimitiveTopology::LineList, v, 2, z, 0.75f)) == 36);
      CHECK(fabsf(m.depth(z, 256, 20, 12) - 0.5f) < 1e-6f && fabsf(m.depth(z, 256, 20, 13) - 0.75f) < 1e-6f);
    }
    // Indexed: two lines through an index buffer with a base vertex (vertices 2-3 and 3-1 of the buffer).
    {
      const std::vector<Vertex> v = {at(0, 0, 0.5f, 0, 0, 0), at(50.5f, 40.5f, 0.5f, 0, 0, 1), at(10.5f, 40.5f, 0.5f, 1, 0, 0),
                                     at(30.5f, 40.5f, 0.5f, 0, 1, 0)};
      g::IBuffer* vb = vertex_buffer(d, v);
      g::IBuffer* ib = d.create_buffer(8, g::kBufferIndex);
      const uint16_t idx[4] = {1, 2, 2, 0};
      memcpy(ib->map().data(), idx, sizeof(idx));
      ib->unmap();
      cb->begin();
      cb->begin_render_pass(pass(c, nullptr, {0, 0, 0, 1}));
      cb->bind_pipeline(first);
      cb->bind_vertex_buffer(vb);
      cb->bind_index_buffer(ib, g::IndexType::Uint16);
      cb->set_primitive_topology(g::PrimitiveTopology::LineList);
      cb->draw_indexed(4, 0, 1);
      cb->end_render_pass();
      CHECK(d.submit(cb) && m.model_failures == 0);
      const std::vector<uint32_t> px = m.pixels(c);
      uint32_t bad = 0;
      for (uint32_t x = 10; x < 30; ++x) bad += px[40 * kW + x] != 0xFFFF0000u;   // first vertex red
      for (uint32_t x = 30; x < 50; ++x) bad += px[40 * kW + x] != 0xFF00FF00u;   // first vertex green
      CHECK(bad == 0 && lit(px) == 40);
      d.destroy_buffer(ib);
      d.destroy_buffer(vb);
    }
    // The SF state of a line draw: width 1 (u3.1 field 2), no antialiasing, no last pixel, the point width 1 from the state.
    {
      const std::vector<Vertex> v = {at(4.5f, 10.5f, 0.5f, 1, 0, 0), at(60.5f, 10.5f, 0.5f, 0, 1, 0)};
      (void)draw(smooth, g::PrimitiveTopology::LineList, v, 2);
      const uint32_t sf = d.last_placement().sf;
      std::vector<uint32_t> st(8);
      for (uint32_t k = 0; k < 8; ++k) st[k] = m.memory.r32(sf + 4 * k);
      const ArrayView<const uint32_t> sv(st.data(), st.size());
      namespace sfs = state::SfState;
      const GenIndex gen = gen_index(m.board.group);
      CHECK(unpack(sv, gen, sfs::kLineWidth) == 2 && unpack(sv, gen, sfs::kAntialiasingEnable) == 0 && unpack(sv, gen, sfs::kLastPixelEnable) == 0);
      CHECK(unpack(sv, gen, sfs::kPointWidth) == 8 && unpack(sv, gen, sfs::kPointWidthSource) == 1 && unpack(sv, gen, sfs::kCullMode) == 1);
    }
    d.destroy_command_buffer(cb);
  }
}

void test_program_cache() {
  Machine m(kG45);
  IntelGen4GraphicsDevice& d = *m.device;
  const uint32_t base = d.programs_cached();   // the two clear programs
  CHECK(base == 2);
  g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
  g::IShaderModule* fs2 = module(d, g::ShaderStage::Fragment, kFragment);
  g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
  g::IPipeline* a = d.create_graphics_pipeline(pd);
  pd.cull_mode = g::CullMode::Back;   // (raster state is not part of the program)
  g::IPipeline* b = d.create_graphics_pipeline(pd);
  // One program per primitive class (triangles, lines, points).
  CHECK(a && b && d.programs_cached() == base + 3);
  pd.depth_test = true;
  g::IPipeline* c = d.create_graphics_pipeline(pd);   // without and with a depth image: the plain programs and one per class for the test
  CHECK(c && d.programs_cached() == base + 6);
  pd.fragment_shader = fs2;
  g::IPipeline* e = d.create_graphics_pipeline(pd);
  CHECK(e && d.programs_cached() == base + 12);
  d.destroy_pipeline(a);
  CHECK(d.programs_cached() == base + 12);
  d.destroy_pipeline(b);
  d.destroy_pipeline(c);
  CHECK(d.programs_cached() == base + 6);
  d.destroy_shader_module(fs2);   // (the program keeps its kernels)
  d.destroy_pipeline(e);
  CHECK(d.programs_cached() == base);
  // A module made after another was destroyed is not taken for it, even at the same address.
  g::IShaderModule* fs3 = module(d, g::ShaderStage::Fragment, kFragmentFlat);
  g::IPipeline* f = d.create_graphics_pipeline(pipeline_desc(vs, fs3));
  CHECK(f && d.programs_cached() == base + 3);
  d.destroy_pipeline(f);
}

// Textures: the surface and sampler state of each unit as it reaches the GPU (the pipeline model's sampler answers with the message
// parameters, so the pixels are not compared), the render-cache flush before sampling an image drawn into in the same batch.
void test_textures() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* target = color_image(d);
    g::IImage* drawn = color_image(d, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImageSampled);
    g::ImageDesc td;
    td.extent = {16, 8};
    td.format = g::Format::R8G8B8A8Unorm;
    td.usage = g::kImageSampled;
    td.mip_levels = 4;
    g::IImage* tex = d.create_image(td);
    CHECK(target && drawn && tex);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragmentTextured);
    g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
    pd.texture_count = 1;
    CHECK(d.create_graphics_pipeline(pd) == nullptr);   // (the shader samples unit 1)
    pd.texture_count = 2;
    g::IPipeline* p = d.create_graphics_pipeline(pd);
    CHECK(p != nullptr);
    const std::vector<Vertex> v = {{{-1, -1, 0.5f, 1}, {0, 0, 0, 1}}, {{1, -1, 0.5f, 1}, {1, 0, 0, 1}}, {{1, 1, 0.5f, 1}, {1, 1, 0, 1}}};
    g::IBuffer* vb = vertex_buffer(d, v);
    g::SamplerDesc s0;
    s0.filter = g::Filter::Linear;
    s0.mip_filter = g::MipFilter::Linear;
    s0.address_u = g::AddressMode::ClampToBorder;
    s0.address_v = g::AddressMode::MirrorRepeat;
    s0.border = g::BorderColor::OpaqueWhite;
    g::SamplerDesc s1;
    s1.address_u = g::AddressMode::MirrorOnce;
    g::ICommandBuffer* cb = d.create_command_buffer();
    // Unit 1 not bound: refused.
    cb->begin();
    cb->begin_render_pass(pass(target, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_texture(0, tex, s0);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(!d.submit(cb) && d.failure() == GdFailure::TextureRefused);
    // A pass drawing into `drawn`, then a pass sampling it: one batch, with the render-cache flush between them.
    cb->begin();
    cb->begin_render_pass(pass(drawn, nullptr, {1, 1, 1, 1}));
    cb->end_render_pass();
    cb->begin_render_pass(pass(target, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_texture(0, tex, s0);
    cb->bind_texture(1, drawn, s1);
    cb->draw(3);
    cb->end_render_pass();
    const uint32_t before = m.batches;
    const bool ok = d.submit(cb);
    if (!ok) printf("  [%04x] textures: %s at %s\n", id, gd_failure_name(d.failure()), d.failed_step());
    CHECK(ok && m.model_failures == 0 && m.batches == before + 1);
    // A PIPE_CONTROL that writes the render cache back (11.15: Write Cache Flush) between the two draws' 3DPRIMITIVEs.
    const std::vector<size_t> heads = headers(m.last_batch, gen_index(m.board.group));
    int first_prim = -1, flush = -1, second_prim = -1;
    for (size_t i = 0; i < heads.size(); ++i) {
      const uint32_t h = m.last_batch[heads[i]];
      if ((h >> 16) == (cmd::Primitive3d::kHeader[0] >> 16)) {
        if (first_prim < 0) first_prim = int(i);
        else if (flush >= 0 && second_prim < 0) second_prim = int(i);
      }
      if (first_prim >= 0 && flush < 0 && (h >> 16) == (cmd::PipeControl::kHeader[0] >> 16) && (h & (1u << 12)) != 0) flush = int(i);
    }
    CHECK(first_prim >= 0 && flush > first_prim && second_prim > flush);
    // The binding table of the last draw: the render target, the null surface up to the texture base, then the two textures.
    const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
    const GenIndex gen = gen_index(m.board.group);
    namespace rs = state::RenderSurfaceState;
    namespace ss = state::SamplerState;
    uint32_t found = 0;
    // (the table is as long as the pixel kernel's texture binding base plus its textures; entries past it are read from the heap too
    // and do not name the textures)
    for (uint32_t e = 0; e < kMaxBindingTableEntries; ++e) {
      if (!m.memory.in(pl.binding_table + 4 * e, 4)) break;
      const uint32_t surf = d.heap_base() + (m.memory.r32(pl.binding_table + 4 * e) & ~31u);
      if (!m.memory.in(surf, 24)) continue;
      std::vector<uint32_t> w(6);
      for (uint32_t k = 0; k < 6; ++k) w[k] = m.memory.r32(surf + 4 * k);
      const ArrayView<const uint32_t> sv(w.data(), gen == GenIndex::Gen4 ? 5 : 6);
      const uint32_t address = uint32_t(unpack(sv, gen, rs::kSurfaceBaseAddress));
      if (address == d.gpu_address(tex)) {
        found |= 1;
        CHECK(unpack(sv, gen, rs::kSurfaceFormat) == format::kR8g8b8a8Unorm && unpack(sv, gen, rs::kWidth) == 15 && unpack(sv, gen, rs::kHeight) == 7);
        CHECK(unpack(sv, gen, rs::kMipCountLod) == 3);
      }
      if (address == d.gpu_address(drawn)) found |= 2;
    }
    CHECK(found == 3);
    // Sampler 0: linear filters, linear mips, clamp-to-border in U, mirror in V; sampler 1: mirror once.
    std::vector<uint32_t> w(8);
    for (uint32_t k = 0; k < 8; ++k) w[k] = m.memory.r32(pl.samplers + 4 * k);
    const ArrayView<const uint32_t> s0v(w.data(), 4), s1v(w.data() + 4, 4);
    CHECK(unpack(s0v, gen, ss::kMinModeFilter) == 1 && unpack(s0v, gen, ss::kMagModeFilter) == 1 && unpack(s0v, gen, ss::kMipModeFilter) == 3);
    CHECK(unpack(s0v, gen, ss::kTcxAddressControlMode) == enums::TextureCoordinateMode::kClampBorder &&
          unpack(s0v, gen, ss::kTcyAddressControlMode) == enums::TextureCoordinateMode::kMirror);
    CHECK(unpack(s1v, gen, ss::kTcxAddressControlMode) == enums::TextureCoordinateMode::kMirrorOnce && unpack(s1v, gen, ss::kMinModeFilter) == 0);
    // A texture that is the pass's own target is refused.
    cb->begin();
    cb->begin_render_pass(pass(drawn, nullptr));
    cb->bind_texture(1, drawn, s1);
    cb->end_render_pass();
    CHECK(!d.submit(cb) && d.failure() == GdFailure::BadPass);
    // Min/max reduction and texel coordinates are not offered.
    g::SamplerDesc reduce = s1;
    reduce.reduction = g::SamplerReduction::Minimum;
    cb->begin();
    cb->begin_render_pass(pass(target, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_texture(0, tex, s0);
    cb->bind_texture(1, drawn, reduce);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(!d.submit(cb) && d.failure() == GdFailure::TextureRefused);
    d.destroy_command_buffer(cb);
  }
}

// The raster state of a pipeline as SF_STATE and COLOR_CALC_STATE carry it.
void test_unit_state() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* c = color_image(d);
    g::IImage* z = depth_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
    pd.cull_mode = g::CullMode::None;
    pd.depth_test = true;
    pd.depth_write = false;
    pd.depth_compare = g::CompareOp::GreaterEqual;
    pd.blend.custom = true;
    pd.blend.enable = true;
    pd.blend.src_color = g::BlendFactor::ConstantColor;
    pd.blend.dst_color = g::BlendFactor::InvSrcColor;
    pd.blend.src_alpha = g::BlendFactor::One;
    pd.blend.dst_alpha = g::BlendFactor::Zero;
    pd.blend.color_op = g::BlendOp::ReverseSubtract;
    pd.blend.alpha_op = g::BlendOp::Max;
    pd.blend.write_mask = 0x5;   // red and blue
    pd.blend.constant[0] = 0.25f;
    g::IPipeline* p = d.create_graphics_pipeline(pd);
    pd.cull_mode = g::CullMode::Back;
    pd.front_face = g::FrontFace::Clockwise;
    pd.blend = g::BlendState{};
    g::IPipeline* culled = d.create_graphics_pipeline(pd);
    CHECK(p && culled);
    const std::vector<Vertex> v = {{{-1, -1, 0.5f, 1}, {1, 1, 1, 1}}, {{1, -1, 0.5f, 1}, {1, 1, 1, 1}}, {{1, 1, 0.5f, 1}, {1, 1, 1, 1}}};
    g::IBuffer* vb = vertex_buffer(d, v);
    g::ICommandBuffer* cb = d.create_command_buffer();
    const GenIndex gen = gen_index(m.board.group);
    namespace sf = state::SfState;
    namespace cc = state::ColorCalcState;
    namespace rs = state::RenderSurfaceState;
    auto words = [&](uint32_t address, uint32_t n) {
      std::vector<uint32_t> w(n);
      for (uint32_t k = 0; k < n; ++k) w[k] = m.memory.r32(address + 4 * k);
      return w;
    };
    // The blended pipeline (the model has no REVERSE_SUBTRACT, so this batch is only decoded: its run is expected to stop).
    cb->begin();
    cb->begin_render_pass(pass(c, z));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(d.submit(cb));
    m.model_failures = 0;
    const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
    std::vector<uint32_t> s = words(pl.cc, 8);
    ArrayView<const uint32_t> v8(s.data(), 8);
    CHECK(unpack(v8, gen, cc::kDepthTestEnable) == 1 && unpack(v8, gen, cc::kDepthBufferWriteEnable) == 0 &&
          unpack(v8, gen, cc::kDepthTestFunction) == enums::CompareFunction3d::kGequal);
    CHECK(unpack(v8, gen, cc::kColorBufferBlendEnable) == 1 && unpack(v8, gen, cc::kIndependentAlphaBlendEnable) == 1);
    CHECK(unpack(v8, gen, cc::kSourceBlendFactor) == enums::ColorBufferBlendFactor3d::kConstColor &&
          unpack(v8, gen, cc::kDestinationBlendFactor) == enums::ColorBufferBlendFactor3d::kInvSrcColor &&
          unpack(v8, gen, cc::kColorBlendFunction) == enums::ColorBufferBlendFunction3d::kReverseSubtract);
    CHECK(unpack(v8, gen, cc::kSourceAlphaBlendFactor) == enums::ColorBufferBlendFactor3d::kOne &&
          unpack(v8, gen, cc::kDestinationAlphaBlendFactor) == enums::ColorBufferBlendFactor3d::kZero &&
          unpack(v8, gen, cc::kAlphaBlendFunction) == enums::ColorBufferBlendFunction3d::kMax);
    // Write mask red and blue: green and alpha disabled in the render target's surface state (bits: 0 blue, 1 green, 2 red, 3 alpha).
    const uint32_t rt = d.heap_base() + (m.memory.r32(pl.binding_table) & ~31u);
    std::vector<uint32_t> r = words(rt, 6);
    CHECK(unpack(ArrayView<const uint32_t>(r.data(), gen == GenIndex::Gen4 ? 5 : 6), gen, rs::kColorBufferComponentWriteDisables) == 0xA);
    // The constant colour went out as 3DSTATE_CONSTANT_COLOR (0x7901, four floats).
    bool constant = false;
    for (size_t at : headers(m.last_batch, gen))
      constant = constant || (m.last_batch[at] == cmd::StateConstantColor3d::kHeader[0] && fr::bf(m.last_batch[at + 1]) == 0.25f);
    CHECK(constant);
    // Back-face culling with clockwise front faces: cull mode 3 (back), front winding 0 (CW).
    m.quiet_model = true;
    cb->begin();
    cb->begin_render_pass(pass(c, z));
    cb->bind_pipeline(culled);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(d.submit(cb));
    CHECK(m.model_failures == 1);   // (the model does not cull)
    m.model_failures = 0;
    m.quiet_model = false;
    s = words(d.last_placement().sf, 8);
    v8 = ArrayView<const uint32_t>(s.data(), 8);
    CHECK(unpack(v8, gen, sf::kCullMode) == 3 && unpack(v8, gen, sf::kFrontWinding) == 0);
    d.destroy_command_buffer(cb);
  }
}

// present(): XY_SRC_COPY_BLT from the image into the surface set_present_surface gave, alone in its batch.
void test_present() {
  for (uint16_t id : {k965G, kIronlake}) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* img = color_image(d, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImagePresent);
    g::IImage* plain = color_image(d);
    g::IImage* scanout = color_image(d);   // stands in for the display's surface
    CHECK(img && plain && scanout);
    CHECK(!d.present(img));   // no surface yet
    GdPresentSurface surface;
    surface.address = d.gpu_address(scanout);
    surface.pitch = 256;
    surface.width = 48;
    surface.height = 40;
    surface.tiling = Tiling::Y;
    CHECK(d.set_present_surface(surface) == MemStatus::BadArgument);
    surface.tiling = Tiling::Linear;
    surface.pitch = 100;   // narrower than a row
    CHECK(d.set_present_surface(surface) == MemStatus::BadArgument);
    surface.pitch = 256;
    CHECK(d.set_present_surface(surface) == MemStatus::Ok);
    CHECK(!d.present(plain));   // not made for present
    const uint32_t before = m.batches;
    CHECK(d.present(img) && m.batches == before + 1);
    // The batch: exactly what blt_copy writes for the two surfaces, then the end.
    std::vector<uint32_t> want(64, 0);
    IntelMemCommandWriter w{ArrayView<uint32_t>(want.data(), want.size())};
    BltSurface dst{surface.address, 256, Tiling::Linear, 4}, src{d.gpu_address(img), 256, Tiling::Linear, 4};
    CHECK(blt_copy(gen_index(m.board.group), dst, 0, 0, src, 0, 0, 48, 40, w) == MemStatus::Ok);
    bool same = w.count() > 0;
    for (uint64_t i = 0; i < w.count(); ++i) same = same && m.last_batch[i] == want[i];
    CHECK(same && m.last_batch[w.count()] == 0x05000000u);
    d.clear_present_surface();
    CHECK(!d.present(img));
  }
}

// Refusals: each leaves the device usable, and nothing of a refused command buffer runs.
void test_refusals() {
  Machine m(kG45);
  IntelGen4GraphicsDevice& d = *m.device;
  g::IImage* c = color_image(d);
  g::IImage* z = depth_image(d);
  g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
  // Modules: geometry and compute stages, functions instead of TGSI, broken text, features not offered.
  g::ShaderModuleDesc md;
  md.stage = g::ShaderStage::Geometry;
  md.tgsi = "GEOM\nEND\n";
  CHECK(d.create_shader_module(md) == nullptr);
  md.stage = g::ShaderStage::Vertex;
  md.tgsi = nullptr;
  CHECK(d.create_shader_module(md) == nullptr);
  md.tgsi = "VERT\nNOT AN OPCODE\nEND\n";
  CHECK(d.create_shader_module(md) == nullptr && *d.last_message() != 0);
  md.tgsi = kVertex;
  md.writes_point_size = true;
  CHECK(d.create_shader_module(md) == nullptr);
  // Pipelines.
  g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
  pd.stencil.enable = true;
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.blend.custom = pd.blend.enable = true;
  pd.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.attribute_count = 1;   // IN[1] fed by nothing
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.attributes[1].format = g::VertexFormat::Rgb10A2Unorm;   // needs a fix-up in the kernel
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.attributes[1].per_instance = true;
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.attributes[1].location = 0;   // two attributes for IN[0]
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.color_target_count = 2;
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(fs, vs);
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.attributes[1].format = g::VertexFormat::Unorm8x4;   // converted by the fetcher: taken
  pd.attributes[1].slot = 1;
  pd.attributes[1].offset = 0;
  pd.slot_strides[1] = 4;
  g::IPipeline* two_slots = d.create_graphics_pipeline(pd);
  CHECK(two_slots != nullptr);
  g::IPipeline* p = d.create_graphics_pipeline(pipeline_desc(vs, fs));
  CHECK(p != nullptr);
  const std::vector<Vertex> v = {{{-1, -1, 0.5f, 1}, {1, 1, 1, 1}}, {{1, -1, 0.5f, 1}, {1, 1, 1, 1}}, {{1, 1, 0.5f, 1}, {1, 1, 1, 1}}};
  g::IBuffer* vb = vertex_buffer(d, v);
  g::IBuffer* ib = d.create_buffer(16, g::kBufferIndex);
  g::ICommandBuffer* cb = d.create_command_buffer();
  auto run = [&](const char* what, GdFailure expect, auto&& record) {
    const uint32_t before = m.batches;
    cb->begin();
    record();
    const bool ok = d.submit(cb);
    if (ok || d.failure() != expect) printf("  refusal '%s': %s (%s)\n", what, ok ? "accepted" : gd_failure_name(d.failure()), gd_failure_name(expect));
    CHECK(!ok && d.failure() == expect && d.last_submit_failure() != 0 && m.batches == before);
  };
  run("draw outside a pass", GdFailure::BadDraw, [&] {
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
  });
  run("no pipeline", GdFailure::BadDraw, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->draw(3);
    cb->end_render_pass();
  });
  run("no vertex buffer", GdFailure::BadDraw, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->draw(3);
    cb->end_render_pass();
  });
  run("slot 1 unbound", GdFailure::BadDraw, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(two_slots);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    cb->end_render_pass();
  });
  run("line adjacency", GdFailure::Unsupported, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->set_primitive_topology(g::PrimitiveTopology::LineListAdjacency);
    cb->draw(4);
    cb->end_render_pass();
  });
  run("triangle adjacency", GdFailure::Unsupported, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->set_primitive_topology(g::PrimitiveTopology::TriangleListAdjacency);
    cb->draw(6);
    cb->end_render_pass();
  });
  run("patches", GdFailure::Unsupported, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->set_primitive_topology(g::PrimitiveTopology::PatchList);
    cb->draw(3);
    cb->end_render_pass();
  });
  run("lines past the index buffer", GdFailure::BadDraw, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_index_buffer(ib, g::IndexType::Uint16);
    cb->set_primitive_topology(g::PrimitiveTopology::LineList);
    cb->draw_indexed(10);
    cb->end_render_pass();
  });
  run("instances", GdFailure::Unsupported, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(3, 0, 2);
    cb->end_render_pass();
  });
  run("misaligned index offset", GdFailure::BadDraw, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_index_buffer(ib, g::IndexType::Uint32, 2);
    cb->draw_indexed(3);
    cb->end_render_pass();
  });
  run("indices past the buffer", GdFailure::BadDraw, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_index_buffer(ib, g::IndexType::Uint16);
    cb->draw_indexed(6, 3);
    cb->end_render_pass();
  });
  run("a pass not ended", GdFailure::BadPass, [&] { cb->begin_render_pass(pass(c, nullptr)); });
  run("an end without a pass", GdFailure::BadPass, [&] { cb->end_render_pass(); });
  run("targets of two sizes", GdFailure::BadPass, [&] {
    g::ImageDesc small;
    small.extent = {32, 32};
    small.format = g::Format::D32Float;
    small.usage = g::kImageDepthAttachment;
    static g::IImage* other = nullptr;
    if (!other) other = d.create_image(small);
    cb->begin_render_pass(pass(c, other));
    cb->end_render_pass();
  });
  run("a depth image as colour", GdFailure::BadPass, [&] {
    cb->begin_render_pass(pass(z, nullptr));
    cb->end_render_pass();
  });
  run("a query", GdFailure::Unsupported, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->begin_query(0, g::QueryKind::Occlusion);
    cb->end_render_pass();
  });
  // Not the device's command buffer.
  CHECK(!d.submit(nullptr) && d.failure() == GdFailure::NotRecorded);
  // After all that, a draw works.
  cb->begin();
  cb->begin_render_pass(pass(c, nullptr));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(d.submit(cb) && m.model_failures == 0 && d.failure() == GdFailure::None);
  d.destroy_command_buffer(cb);
}

// A batch that never completes: submit() gives up after its wait, the core recovers the ring, and the next submit runs.
void test_hang() {
  Machine m(kG45);
  IntelGen4GraphicsDevice& d = *m.device;
  g::IImage* c = color_image(d);
  g::ICommandBuffer* cb = d.create_command_buffer();
  m.board.hang = true;
  m.board.reset_clears_hang = true;
  cb->begin();
  cb->begin_render_pass(pass(c, nullptr, {1, 1, 1, 1}));
  cb->end_render_pass();
  CHECK(!d.submit(cb) && d.failure() == GdFailure::BatchFailed);
  CHECK(!m.board.hang && m.board.resets > 0);   // (the reset of the recovery ended it)
  CHECK(m.core->running() && m.core->last_recovery().count >= 1);
  cb->begin();
  cb->begin_render_pass(pass(c, nullptr, {0, 1, 0, 1}));
  cb->end_render_pass();
  const bool ok = d.submit(cb);
  if (!ok) printf("  after the hang: %s\n", gd_failure_name(d.failure()));
  CHECK(ok && m.pixels(c)[5] == 0xFF00FF00u);
  d.destroy_command_buffer(cb);
}

// The device needs a running core, and limits in range.
void test_initialize() {
  drivertest::IntelGen4Board board(kG45);
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  CHECK(core != nullptr);
  {
    IntelGen4GraphicsDevice d(board.arena, *core);
    CHECK(d.initialize() == MemStatus::NotReady && !d.ready() && d.create_buffer(16, g::kBufferVertex) == nullptr && d.create_command_buffer() == nullptr);
  }
  CHECK(core->start() == MemStatus::Ok);
  {
    GdLimits bad;
    bad.batch_bytes = 1000;
    IntelGen4GraphicsDevice d(board.arena, *core, bad);
    CHECK(d.initialize() == MemStatus::BadArgument);
  }
  {
    GdLimits bad;
    bad.heap_bytes = 8192;
    IntelGen4GraphicsDevice d(board.arena, *core, bad);
    CHECK(d.initialize() == MemStatus::BadArgument);
  }
  {
    IntelGen4GraphicsDevice d(board.arena, *core);
    CHECK(d.initialize() == MemStatus::Ok && d.ready() && d.initialize() == MemStatus::Ok && d.batch_address() != 0);
  }
  core->stop();
}

}  // namespace

int main() {
  test_initialize();
  test_info_and_resources();
  test_clear();
  test_triangle();
  test_constants_flat_indexed();
  test_depth_and_blend();
  test_scissor_viewport();
  test_batch_spill();
  test_lines_points();
  test_program_cache();
  test_textures();
  test_unit_state();
  test_present();
  test_refusals();
  test_hang();
  if (g_failed) {
    printf("IntelGen4GraphicsDeviceTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4GraphicsDeviceTest: all passed\n");
  return 0;
}
