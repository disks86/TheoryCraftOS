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
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "FakeIntelGen4Board.hpp"
#include "FakeIntelGen4Render.hpp"
#include "Graphics/BlockCompression.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Surface.hpp"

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
    model.depth_count_ = depth_count;   // (the counters run on across batches, as the hardware's do)
    model.timestamp_ = timestamp;
    const bool ran = model.run(words);
    depth_count = model.depth_count_;
    timestamp = model.timestamp_;
    if (!ran) {
      ++model_failures;
      if (!quiet_model) printf("  model: %s\n", model.error() ? model.error() : "?");
    }
    stats.draws += model.stats().draws;
    stats.pixels_written += model.stats().pixels_written;
    stats.depth_failed += model.stats().depth_failed;
    stats.stencil_failed += model.stats().stencil_failed;
    stats.clipped += model.stats().clipped;
    stats.culled += model.stats().culled;
    stats.back_lines += model.stats().back_lines;
  }
  // The colour image as 0xAARRGGBB values.
  std::vector<uint32_t> pixels(g::IImage* image) {
    const g::Extent2D e = image->extent();
    std::vector<uint32_t> out(e.width * e.height, 0);
    CHECK(image->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
    return out;
  }
  // A D32 depth value of a Y-tiled image (9.2), read through the GTT.
  float depth(g::IImage* image, uint32_t pitch, uint32_t x, uint32_t y, uint32_t bpp = 4) {
    return fr::bf(memory.r32(tiled_y(image, pitch, x, y, bpp)));
  }
  // The stencil byte of a D32_FLOAT_S8X24_UINT image (8 bytes a pixel: the depth dword, then the stencil in the low byte of the next).
  uint32_t stencil(g::IImage* image, uint32_t pitch, uint32_t x, uint32_t y) { return memory.r32(tiled_y(image, pitch, x, y, 8) + 4) & 0xFF; }
  uint32_t tiled_y(g::IImage* image, uint32_t pitch, uint32_t x, uint32_t y, uint32_t bpp) {
    const uint32_t xb = x * bpp;
    return device->gpu_address(image) + ((y / 32) * (pitch / 128) + xb / 128) * 4096 + ((xb % 128) / 16) * 512 + (y % 32) * 16 + xb % 16;
  }

  drivertest::IntelGen4Board board;
  UniquePointer<IntelGen4Core> core;
  UniquePointer<IntelGen4GraphicsDevice> device;
  fr::Memory memory;
  fr::Stats stats;
  uint32_t batch_dwords = 0, batches = 0, model_failures = 0;
  uint64_t depth_count = 0, timestamp = 0;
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
g::IImage* stencil_image(IntelGen4GraphicsDevice& d) {
  g::ImageDesc desc;
  desc.extent = {kW, kH};
  desc.format = g::Format::D32Float;
  desc.usage = g::kImageDepthAttachment;
  desc.stencil = true;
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
  CHECK(i.features == (g::kFeatureBlendState | g::kFeatureAddressModes | g::kFeatureLines | g::kFeatureInstancing | g::kFeatureOcclusionQueries |
                       g::kFeatureMultipleTargets | g::kFeatureSrgbFormats | g::kFeatureUnorm16Formats | g::kFeatureCompressedFormats |
                       g::kFeatureVertexFormats | g::kFeatureTextureKinds |
                         (is_gen4(m.board.group) ? 0u : g::kFeatureTimestampQueries)) &&
        i.features2 == (g::kFeature2LogicOps | g::kFeature2SamplerState | g::kFeature2SeparateFilters | g::kFeature2RasterizerState) &&
        i.features3 == g::kFeature3ProvokingVertexLast && i.features4 == 0);
  CHECK(i.limits.color_targets == 8 && i.limits.vertex_buffers == 8 && i.limits.texture_units == 16 && i.limits.varyings == 7 && i.limits.stencil);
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
  g::IImage* zs = d.create_image(desc);   // D32_FLOAT_S8X24_UINT: 8 bytes a pixel, Y-tiled
  CHECK(zs != nullptr && (d.gpu_address(zs) & 4095) == 0);
  d.destroy_image(zs);
  desc.format = g::Format::B8G8R8A8Unorm;
  desc.usage = g::kImageColorAttachment;
  CHECK(d.create_image(desc) == nullptr);   // (a stencil plane goes with a depth image only)
  desc.format = g::Format::D32Float;
  desc.usage = g::kImageDepthAttachment;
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
    // kFeature3ProvokingVertexLast: a Direct3D module's flat varying from the last vertex because the pipeline asks for it, and the GL
    // translator's module, which takes the last vertex anyway, with the request too.
    g::GraphicsPipelineDesc ld = pipeline_desc(vs, flat);
    ld.provoking_last = true;
    g::IPipeline* asked_last = d.create_graphics_pipeline(ld);
    ld.fragment_shader = flat_gl;
    g::IPipeline* gl_asked_last = d.create_graphics_pipeline(ld);
    CHECK(tinted && first && last && asked_last && gl_asked_last);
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
    g::IPipeline* const order[5] = {tinted, first, last, asked_last, gl_asked_last};
    for (int which = 0; which < 5; ++which) {
      cb->begin();
      cb->begin_render_pass(pass(c, nullptr, {0, 0, 0, 1}));
      cb->bind_pipeline(order[which]);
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
      if (which >= 2) CHECK(centre == 0xFF0000FFu);   // the last vertex (the GL translator's, or provoking_last)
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

// sRGB images (kFeatureSrgbFormats; Formats companion: B8G8R8A8_UNORM_SRGB and R8G8B8A8_UNORM_SRGB render, blend and sample on every
// generation). A linear clear colour is stored encoded, blending works on the decoded destination and stores the result encoded (the
// alpha linear), the CPU sees the stored codes, the binding table names the sRGB codes for targets and textures, a B8G8R8A8 sRGB image is
// presentable and an R8G8B8A8 one is not, a logic operation on a pass of sRGB targets writes the colour itself (11.11: UNORM only), and a
// pass that mixes sRGB and UNORM targets under a logic operation is refused.
uint32_t srgb_code(double l) {
  l = l < 0 ? 0 : (l > 1 ? 1 : l);
  const double e = l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1.0 / 2.4) - 0.055;
  return uint32_t(lrint(e * 255.0));
}
double srgb_linear(uint32_t code) {
  const double c = code / 255.0;
  return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
// 0xAARRGGBB of a linear colour stored in an sRGB image.
uint32_t srgb_argb(double r, double gr, double b, double a) { return srgb_code(b) | srgb_code(gr) << 8 | srgb_code(r) << 16 | uint32_t(lrint(a * 255.0)) << 24; }

void test_srgb() {
  const char* kTwo =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[0]\nEND\n";
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    const GenIndex gen = gen_index(m.board.group);
    g::IImage* bgra = color_image(d, g::Format::B8G8R8A8Srgb, g::kImageColorAttachment | g::kImageSampled | g::kImagePresent);
    g::IImage* rgba = color_image(d, g::Format::R8G8B8A8Srgb, g::kImageColorAttachment | g::kImageSampled);
    g::IImage* unorm = color_image(d);
    g::IImage* target = color_image(d);
    CHECK(bgra && rgba && unorm && target);
    CHECK(color_image(d, g::Format::R8G8B8A8Srgb, g::kImageColorAttachment | g::kImagePresent) == nullptr);   // (the display takes BGRA)
    CHECK(color_image(d, g::Format::B8G8R8A8Srgb, g::kImageDepthAttachment) == nullptr);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    g::IShaderModule* two_fs = module(d, g::ShaderStage::Fragment, kTwo);
    g::IShaderModule* tex_fs = module(d, g::ShaderStage::Fragment, kFragmentTextured);
    CHECK(vs && fs && two_fs && tex_fs);
    g::GraphicsPipelineDesc bd = pipeline_desc(vs, fs);
    bd.alpha_blend = true;
    g::IPipeline* blend = d.create_graphics_pipeline(bd);
    g::IPipeline* plain = d.create_graphics_pipeline(pipeline_desc(vs, fs));
    g::GraphicsPipelineDesc ld = pipeline_desc(vs, fs);
    ld.logic_op_enable = true;
    ld.logic_op = g::LogicOp::Invert;
    g::IPipeline* logic = d.create_graphics_pipeline(ld);
    ld = pipeline_desc(vs, two_fs);
    ld.color_target_count = 2;
    ld.logic_op_enable = true;
    ld.logic_op = g::LogicOp::Invert;
    g::IPipeline* logic_two = d.create_graphics_pipeline(ld);
    g::GraphicsPipelineDesc td = pipeline_desc(vs, tex_fs);
    td.texture_count = 2;
    g::IPipeline* textured = d.create_graphics_pipeline(td);
    CHECK(blend && plain && logic && logic_two && textured);
    // A full-screen quad of 50% white, and one of the colour (0.2, 0.6, 0.9, 0.4).
    std::vector<Vertex> v;
    static constexpr float kCorners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (const g::Vec4& c : {g::Vec4{1, 1, 1, 0.5f}, g::Vec4{0.2f, 0.6f, 0.9f, 0.4f}})
      for (const auto& p : kCorners) v.push_back({{p[0], p[1], 0.5f, 1}, {c.x, c.y, c.z, c.w}});
    g::IBuffer* vb = vertex_buffer(d, v);
    g::ICommandBuffer* cb = d.create_command_buffer();
    auto run = [&](const char* what) {
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] srgb %s: %s at %s\n", id, what, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
    };
    auto all_close = [&](g::IImage* image, uint32_t want, const char* what) {
      uint32_t bad = 0, first = 0;
      for (uint32_t p : m.pixels(image)) {
        if (!close_pixel(p, want, 1) && bad++ == 0) first = p;
      }
      if (bad) printf("  [%04x] srgb %s: 0x%08x, want 0x%08x\n", id, what, first, want);
      CHECK(bad == 0);
    };
    for (g::IImage* t : {bgra, rgba}) {
      // The clear: linear (0.25, 0.5, 0.05, 0.5) stored encoded, alpha as it is.
      cb->begin();
      cb->begin_render_pass(pass(t, nullptr, {0.25f, 0.5f, 0.05f, 0.5f}));
      cb->end_render_pass();
      run("clear");
      all_close(t, srgb_argb(0.25, 0.5, 0.05, 0.5), "clear");
      // 50% white blended over it in linear space: 0.5 + 0.5 * c (from the decoded stored codes), alpha 0.5 * 0.5 + 0.5 * 0.5.
      g::RenderPassBegin keep = pass(t, nullptr);
      keep.clear_color = false;
      cb->begin();
      cb->begin_render_pass(keep);
      cb->bind_pipeline(blend);
      cb->bind_vertex_buffer(vb);
      cb->draw(6);
      cb->end_render_pass();
      run("blend");
      const uint32_t stored = srgb_argb(0.25, 0.5, 0.05, 0.5);
      const double r = 0.5 + 0.5 * srgb_linear((stored >> 16) & 0xFF), gr = 0.5 + 0.5 * srgb_linear((stored >> 8) & 0xFF),
                   b = 0.5 + 0.5 * srgb_linear(stored & 0xFF);
      all_close(t, srgb_argb(r, gr, b, 0.5), "blend");
      // (blending the codes instead would give 0.5 + 0.5 * code / 255: far from it for a dark channel)
      const int code_blend = int(lrint(255.0 * (0.5 + 0.5 * ((stored & 0xFF) / 255.0))));
      CHECK(abs(int(m.pixels(t)[0] & 0xFF) - code_blend) > 16);
      // An unblended colour is stored encoded.
      cb->begin();
      cb->begin_render_pass(keep);
      cb->bind_pipeline(plain);
      cb->bind_vertex_buffer(vb);
      cb->draw(6, 6);
      cb->end_render_pass();
      run("plain");
      all_close(t, srgb_argb(0.2, 0.6, 0.9, 0.4), "plain");
      // The binding table's render target is the sRGB code of the image's channel order.
      {
        const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
        const uint32_t surf = d.heap_base() + (m.memory.r32(pl.binding_table) & ~31u);
        std::vector<uint32_t> w(6);
        for (uint32_t k = 0; k < 6; ++k) w[k] = m.memory.r32(surf + 4 * k);
        const ArrayView<const uint32_t> sv(w.data(), gen == GenIndex::Gen4 ? 5 : 6);
        namespace rs = state::RenderSurfaceState;
        CHECK(unpack(sv, gen, rs::kSurfaceFormat) == (t == bgra ? format::kB8g8r8a8UnormSrgb : format::kR8g8b8a8UnormSrgb));
        CHECK(unpack(sv, gen, rs::kSurfaceBaseAddress) == d.gpu_address(t));
      }
      // A logic operation on an sRGB target writes the colour itself: COLOR_CALC_STATE has neither the operation nor blending.
      cb->begin();
      cb->begin_render_pass(keep);
      cb->bind_pipeline(logic);
      cb->bind_vertex_buffer(vb);
      cb->draw(6);
      cb->end_render_pass();
      run("logic");
      all_close(t, srgb_argb(1, 1, 1, 0.5), "logic");
      {
        const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
        std::vector<uint32_t> w(8);
        for (uint32_t k = 0; k < 8; ++k) w[k] = m.memory.r32(pl.cc + 4 * k);
        const ArrayView<const uint32_t> ccv(w.data(), 8);
        namespace cc = state::ColorCalcState;
        CHECK(unpack(ccv, gen, cc::kLogicOpEnable) == 0 && unpack(ccv, gen, cc::kColorBufferBlendEnable) == 0);
      }
    }
    // The CPU sees the stored codes, both ways.
    {
      std::vector<uint32_t> codes(kW * kH);
      for (uint32_t i = 0; i < codes.size(); ++i) codes[i] = 0x80000000u | (i * 2654435761u & 0x00FFFFFFu);
      CHECK(rgba->write_pixels(ArrayView<const uint32_t>(codes.data(), codes.size())));
      CHECK(m.pixels(rgba) == codes);
      // (R8G8B8A8: the bytes in memory are R, G, B, A)
      const uint32_t first = m.memory.r32(d.gpu_address(rgba));
      CHECK(first == (0x80000000u | (codes[0] & 0xFF00u) | ((codes[0] >> 16) & 0xFF) | ((codes[0] & 0xFF) << 16)));
    }
    // Two sRGB targets under a logic operation: both written with the colour; an sRGB and a UNORM target: refused (one CC state).
    {
      g::RenderPassBegin rp = pass(bgra, nullptr, {0, 0, 0, 0});
      rp.color_target_count = 2;
      rp.extra_colors[0] = rgba;
      cb->begin();
      cb->begin_render_pass(rp);
      cb->bind_pipeline(logic_two);
      cb->bind_vertex_buffer(vb);
      cb->draw(6, 6);
      cb->end_render_pass();
      run("logic two");
      all_close(bgra, srgb_argb(0.2, 0.6, 0.9, 0.4), "logic two 0");
      all_close(rgba, srgb_argb(0.2, 0.6, 0.9, 0.4), "logic two 1");
      rp.extra_colors[0] = unorm;
      cb->begin();
      cb->begin_render_pass(rp);
      cb->bind_pipeline(logic_two);
      cb->bind_vertex_buffer(vb);
      cb->draw(6, 6);
      cb->end_render_pass();
      CHECK(!d.submit(cb) && d.failure() == GdFailure::Unsupported);
      // The same pass without the logic operation is fine, and the UNORM target keeps the colour unencoded.
      ld = pipeline_desc(vs, two_fs);
      ld.color_target_count = 2;
      g::IPipeline* two = d.create_graphics_pipeline(ld);
      CHECK(two != nullptr);
      cb->begin();
      cb->begin_render_pass(rp);
      cb->bind_pipeline(two);
      cb->bind_vertex_buffer(vb);
      cb->draw(6, 6);
      cb->end_render_pass();
      run("mixed");
      all_close(bgra, srgb_argb(0.2, 0.6, 0.9, 0.4), "mixed 0");
      all_close(unorm, argb(0.2f, 0.6f, 0.9f, 0.4f), "mixed 1");
    }
    // Textures: the binding table names the sRGB codes (the sampler decodes them), and the sampler keeps its linear filter (every
    // generation filters them).
    {
      g::SamplerDesc s0;
      s0.filter = g::Filter::Linear;
      cb->begin();
      cb->begin_render_pass(pass(target, nullptr));
      cb->bind_pipeline(textured);
      cb->bind_vertex_buffer(vb);
      cb->bind_texture(0, bgra, s0);
      cb->bind_texture(1, rgba, s0);
      cb->draw(3);
      cb->end_render_pass();
      run("textures");
      const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
      namespace rs = state::RenderSurfaceState;
      namespace ss = state::SamplerState;
      uint32_t found = 0;
      for (uint32_t e = 0; e < kMaxBindingTableEntries; ++e) {
        if (!m.memory.in(pl.binding_table + 4 * e, 4)) break;
        const uint32_t surf = d.heap_base() + (m.memory.r32(pl.binding_table + 4 * e) & ~31u);
        if (!m.memory.in(surf, 24)) continue;
        std::vector<uint32_t> w(6);
        for (uint32_t k = 0; k < 6; ++k) w[k] = m.memory.r32(surf + 4 * k);
        const ArrayView<const uint32_t> sv(w.data(), gen == GenIndex::Gen4 ? 5 : 6);
        const uint32_t address = uint32_t(unpack(sv, gen, rs::kSurfaceBaseAddress));
        if (address == d.gpu_address(bgra)) found |= (unpack(sv, gen, rs::kSurfaceFormat) == format::kB8g8r8a8UnormSrgb) ? 1u : 4u;
        if (address == d.gpu_address(rgba)) found |= (unpack(sv, gen, rs::kSurfaceFormat) == format::kR8g8b8a8UnormSrgb) ? 2u : 4u;
      }
      CHECK(found == 3);
      std::vector<uint32_t> w(8);
      for (uint32_t k = 0; k < 8; ++k) w[k] = m.memory.r32(pl.samplers + 4 * k);
      const ArrayView<const uint32_t> s0v(w.data(), 4), s1v(w.data() + 4, 4);
      CHECK(unpack(s0v, gen, ss::kMinModeFilter) == 1 && unpack(s0v, gen, ss::kMagModeFilter) == 1);
      CHECK(unpack(s1v, gen, ss::kMinModeFilter) == 1 && unpack(s1v, gen, ss::kMagModeFilter) == 1);
    }
    // Present: the sRGB B8G8R8A8 image's codes are blitted as they are.
    {
      g::IImage* scanout = color_image(d);
      GdPresentSurface surface;
      surface.address = d.gpu_address(scanout);
      surface.pitch = 256;
      surface.width = kW;
      surface.height = kH;
      surface.tiling = Tiling::Linear;
      CHECK(d.set_present_surface(surface) == MemStatus::Ok);
      CHECK(d.present(bgra));
      d.clear_present_surface();
    }
    d.destroy_command_buffer(cb);
  }
}

// The wide formats (kFeatureFloatFormats on Ironlake, kFeatureUnorm16Formats on G4X and Ironlake): R16G16B16A16_FLOAT,
// R32G32B32A32_FLOAT and R16G16B16A16_UNORM targets cleared and drawn into (float values neither clamped nor converted, UNORM ones
// clamped and rounded to 16 bits), blended, written and read by the CPU as Vec4s, the binding table's formats for targets and textures
// (the linear filter kept on Ironlake), a logic operation skipped on a float target and applied to the 16-bit UNORM channels, a pass
// mixing a float target with a UNORM one under a logic operation refused, and every refusal (no levels, no present, no depth, no
// 32-bit pixel access, the chips without the feature).
void test_wide_formats() {
  const char* kTwo =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[0]\nEND\n";
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    const GenIndex gen = gen_index(m.board.group);
    const bool floats = gen == GenIndex::Ironlake, unorm16 = gen != GenIndex::Gen4;
    CHECK(((d.info().features & g::kFeatureFloatFormats) != 0) == floats && ((d.info().features & g::kFeatureUnorm16Formats) != 0) == unorm16);
    const uint32_t both = g::kImageColorAttachment | g::kImageSampled;
    for (g::Format f : {g::Format::R16G16B16A16Float, g::Format::R32G32B32A32Float, g::Format::R16G16B16A16Unorm}) {
      const bool offered = f == g::Format::R16G16B16A16Unorm ? unorm16 : floats;
      g::IImage* img = color_image(d, f, both);
      CHECK((img != nullptr) == offered);
      if (img) d.destroy_image(img);
      CHECK(color_image(d, f, g::kImageColorAttachment | g::kImagePresent) == nullptr);
      CHECK(color_image(d, f, g::kImageDepthAttachment) == nullptr);
      g::ImageDesc md;
      md.extent = {16, 16};
      md.format = f;
      md.usage = g::kImageSampled;
      md.mip_levels = 2;
      CHECK(d.create_image(md) == nullptr);   // (without mipmaps)
    }
    if (!unorm16) continue;
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    g::IShaderModule* two_fs = module(d, g::ShaderStage::Fragment, kTwo);
    g::IShaderModule* tex_fs = module(d, g::ShaderStage::Fragment, kFragmentTextured);
    CHECK(vs && fs && two_fs && tex_fs);
    g::GraphicsPipelineDesc bd = pipeline_desc(vs, fs);
    bd.alpha_blend = true;
    g::IPipeline* blend = d.create_graphics_pipeline(bd);
    g::IPipeline* plain = d.create_graphics_pipeline(pipeline_desc(vs, fs));
    g::GraphicsPipelineDesc ld = pipeline_desc(vs, fs);
    ld.logic_op_enable = true;
    ld.logic_op = g::LogicOp::Invert;
    g::IPipeline* logic = d.create_graphics_pipeline(ld);
    ld = pipeline_desc(vs, two_fs);
    ld.color_target_count = 2;
    ld.logic_op_enable = true;
    ld.logic_op = g::LogicOp::CopyInverted;
    g::IPipeline* logic_two = d.create_graphics_pipeline(ld);
    g::GraphicsPipelineDesc td = pipeline_desc(vs, tex_fs);
    td.texture_count = 2;
    g::IPipeline* textured = d.create_graphics_pipeline(td);
    CHECK(blend && plain && logic && logic_two && textured);
    std::vector<Vertex> v;
    static constexpr float kCorners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (const g::Vec4& c : {g::Vec4{1, 1, 1, 0.5f}, g::Vec4{0.2f, 0.6f, 0.9f, 0.4f}})
      for (const auto& p : kCorners) v.push_back({{p[0], p[1], 0.5f, 1}, {c.x, c.y, c.z, c.w}});
    g::IBuffer* vb = vertex_buffer(d, v);
    g::ICommandBuffer* cb = d.create_command_buffer();
    auto run = [&](const char* what) {
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] wide %s: %s at %s\n", id, what, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
    };
    auto read = [&](g::IImage* image) {
      std::vector<g::Vec4> out(kW * kH);
      CHECK(image->read_pixels_float(ArrayView<g::Vec4>(out.data(), out.size())));
      return out;
    };
    auto all_near = [&](g::IImage* image, g::Vec4 want, float tolerance, const char* what) {
      uint32_t bad = 0;
      g::Vec4 first{};
      for (const g::Vec4& p : read(image)) {
        const bool near = fabsf(p.x - want.x) <= tolerance && fabsf(p.y - want.y) <= tolerance && fabsf(p.z - want.z) <= tolerance && fabsf(p.w - want.w) <= tolerance;
        if (!near && bad++ == 0) first = p;
      }
      if (bad) printf("  [%04x] wide %s: (%g %g %g %g), want (%g %g %g %g)\n", id, what, first.x, first.y, first.z, first.w, want.x, want.y, want.z, want.w);
      CHECK(bad == 0);
    };
    std::vector<g::Format> formats = {g::Format::R16G16B16A16Unorm};
    if (floats) formats.insert(formats.begin(), {g::Format::R16G16B16A16Float, g::Format::R32G32B32A32Float});
    for (g::Format f : formats) {
      const bool is_unorm = f == g::Format::R16G16B16A16Unorm;
      const float tol = f == g::Format::R16G16B16A16Float ? 2e-3f : (is_unorm ? 2e-5f : 1e-6f);
      const uint16_t code = f == g::Format::R16G16B16A16Float ? format::kR16g16b16a16Float : (is_unorm ? format::kR16g16b16a16Unorm : format::kR32g32b32a32Float);
      g::IImage* t = color_image(d, f, both);
      CHECK(t != nullptr);
      if (!t) continue;
      // No 32-bit pixel access to a wide image.
      std::vector<uint32_t> words(kW * kH);
      CHECK(!t->read_pixels(ArrayView<uint32_t>(words.data(), words.size())) && !t->write_pixels(ArrayView<const uint32_t>(words.data(), words.size())));
      CHECK(!t->generate_mipmaps());
      // The clear: a float target keeps the values as they are, a UNORM one clamps them.
      const g::Vec4 clear = {2.5f, -1.0f, 0.25f, 0.5f};
      cb->begin();
      cb->begin_render_pass(pass(t, nullptr, clear));
      cb->end_render_pass();
      run("clear");
      const g::Vec4 stored = is_unorm ? g::Vec4{1.0f, 0.0f, 16384.0f / 65535.0f, 32768.0f / 65535.0f} : clear;
      all_near(t, stored, tol, "clear");
      // 50% white blended over it (source alpha, one minus source alpha): 0.5 + 0.5 * stored for the colour, 0.5 * 0.5 + 0.5 * stored for
      // the alpha.
      g::RenderPassBegin keep = pass(t, nullptr);
      keep.clear_color = false;
      cb->begin();
      cb->begin_render_pass(keep);
      cb->bind_pipeline(blend);
      cb->bind_vertex_buffer(vb);
      cb->draw(6);
      cb->end_render_pass();
      run("blend");
      all_near(t, {0.5f + 0.5f * stored.x, 0.5f + 0.5f * stored.y, 0.5f + 0.5f * stored.z, 0.25f + 0.5f * stored.w}, tol + 2e-5f, "blend");
      // An unblended colour.
      cb->begin();
      cb->begin_render_pass(keep);
      cb->bind_pipeline(plain);
      cb->bind_vertex_buffer(vb);
      cb->draw(6, 6);
      cb->end_render_pass();
      run("plain");
      all_near(t, {0.2f, 0.6f, 0.9f, 0.4f}, tol, "plain");
      {
        const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
        const uint32_t surf = d.heap_base() + (m.memory.r32(pl.binding_table) & ~31u);
        std::vector<uint32_t> w(6);
        for (uint32_t k = 0; k < 6; ++k) w[k] = m.memory.r32(surf + 4 * k);
        const ArrayView<const uint32_t> sv(w.data(), gen == GenIndex::Gen4 ? 5 : 6);
        namespace rs = state::RenderSurfaceState;
        CHECK(unpack(sv, gen, rs::kSurfaceFormat) == code && unpack(sv, gen, rs::kTiledSurface) == 0);
        CHECK(unpack(sv, gen, rs::kSurfacePitch) + 1 == kW * (f == g::Format::R32G32B32A32Float ? 16u : 8u));
      }
      // The logic operation: skipped on a float target (the colour written), applied to each 16-bit UNORM channel (INVERT: ~stored).
      cb->begin();
      cb->begin_render_pass(keep);
      cb->bind_pipeline(logic);
      cb->bind_vertex_buffer(vb);
      cb->draw(6);
      cb->end_render_pass();
      run("logic");
      if (is_unorm) {
        auto inv = [](float x) { return float(0xFFFFu & ~uint32_t(lrintf(x * 65535.0f))) / 65535.0f; };
        const g::Vec4 q = {lrintf(0.2f * 65535.0f) / 65535.0f, lrintf(0.6f * 65535.0f) / 65535.0f, lrintf(0.9f * 65535.0f) / 65535.0f, lrintf(0.4f * 65535.0f) / 65535.0f};
        all_near(t, {inv(q.x), inv(q.y), inv(q.z), inv(q.w)}, 1e-6f, "logic");
      } else {
        all_near(t, {1, 1, 1, 0.5f}, tol, "logic");
      }
      {
        const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
        std::vector<uint32_t> w(8);
        for (uint32_t k = 0; k < 8; ++k) w[k] = m.memory.r32(pl.cc + 4 * k);
        const ArrayView<const uint32_t> ccv(w.data(), 8);
        namespace cc = state::ColorCalcState;
        CHECK(unpack(ccv, gen, cc::kLogicOpEnable) == (is_unorm ? 1u : 0u) && unpack(ccv, gen, cc::kColorBufferBlendEnable) == 0);
      }
      // The CPU's view: values written and read back (halves rounded to nearest, UNORM values clamped and rounded).
      std::vector<g::Vec4> in(kW * kH);
      for (uint32_t i = 0; i < in.size(); ++i) in[i] = {float(i) / 7.0f - 100.0f, 1.0f / 3.0f, 1.5f, -0.25f};
      CHECK(t->write_pixels_float(ArrayView<const g::Vec4>(in.data(), in.size())));
      CHECK(!t->write_pixels_float(ArrayView<const g::Vec4>(in.data(), in.size() - 1)));
      const std::vector<g::Vec4> back = read(t);
      bool same = true;
      for (uint32_t i = 0; i < in.size(); ++i) {
        const g::Vec4 w = in[i];
        g::Vec4 want = w;
        if (f == g::Format::R16G16B16A16Float) {
          want = {g::half_to_float(g::float_to_half(w.x)), g::half_to_float(g::float_to_half(w.y)), g::half_to_float(g::float_to_half(w.z)), g::half_to_float(g::float_to_half(w.w))};
        } else if (is_unorm) {
          auto q16 = [](float x) { return float(lrintf((x < 0 ? 0 : (x > 1 ? 1 : x)) * 65535.0f)) / 65535.0f; };
          want = {q16(w.x), q16(w.y), q16(w.z), q16(w.w)};
        }
        same = same && back[i].x == want.x && back[i].y == want.y && back[i].z == want.z && back[i].w == want.w;
      }
      CHECK(same);
      // (R, G, B, A in memory order: the first pixel's red channel first)
      if (f == g::Format::R32G32B32A32Float) CHECK(m.memory.r32(d.gpu_address(t)) == fr::fb(in[0].x) && m.memory.r32(d.gpu_address(t) + 8) == fr::fb(in[0].z));
      if (f == g::Format::R16G16B16A16Unorm) CHECK((m.memory.r32(d.gpu_address(t)) & 0xFFFF) == 0 && (m.memory.r32(d.gpu_address(t) + 4) & 0xFFFF) == 65535);
      // As a texture: the binding table names the format, the linear filter stays.
      g::IImage* target = color_image(d);
      g::SamplerDesc s0;
      s0.filter = g::Filter::Linear;
      cb->begin();
      cb->begin_render_pass(pass(target, nullptr));
      cb->bind_pipeline(textured);
      cb->bind_vertex_buffer(vb);
      cb->bind_texture(0, t, s0);
      cb->bind_texture(1, t, s0);
      cb->draw(3);
      cb->end_render_pass();
      run("texture");
      const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
      namespace rs = state::RenderSurfaceState;
      namespace ss = state::SamplerState;
      bool found = false;
      for (uint32_t e = 0; e < kMaxBindingTableEntries; ++e) {
        if (!m.memory.in(pl.binding_table + 4 * e, 4)) break;
        const uint32_t surf = d.heap_base() + (m.memory.r32(pl.binding_table + 4 * e) & ~31u);
        if (!m.memory.in(surf, 24)) continue;
        std::vector<uint32_t> w(6);
        for (uint32_t k = 0; k < 6; ++k) w[k] = m.memory.r32(surf + 4 * k);
        const ArrayView<const uint32_t> sv(w.data(), gen == GenIndex::Gen4 ? 5 : 6);
        if (unpack(sv, gen, rs::kSurfaceBaseAddress) == d.gpu_address(t)) found = found || unpack(sv, gen, rs::kSurfaceFormat) == code;
      }
      CHECK(found);
      std::vector<uint32_t> w(4);
      for (uint32_t k = 0; k < 4; ++k) w[k] = m.memory.r32(pl.samplers + 4 * k);
      const ArrayView<const uint32_t> s0v(w.data(), 4);
      CHECK(unpack(s0v, gen, ss::kMinModeFilter) == 1 && unpack(s0v, gen, ss::kMagModeFilter) == 1);
      d.destroy_image(target);
      d.destroy_image(t);
    }
    // Two targets under a logic operation: a float and a UNORM one is refused (one CC state for both); two UNORM ones are fine.
    {
      g::IImage* u16 = color_image(d, g::Format::R16G16B16A16Unorm, both);
      g::IImage* u8 = color_image(d);
      g::IImage* f16 = floats ? color_image(d, g::Format::R16G16B16A16Float, both) : nullptr;
      CHECK(u16 && u8 && (f16 != nullptr) == floats);
      g::RenderPassBegin rp = pass(u16, nullptr, {0, 0, 0, 0});
      rp.color_target_count = 2;
      rp.extra_colors[0] = u8;
      cb->begin();
      cb->begin_render_pass(rp);
      cb->bind_pipeline(logic_two);
      cb->bind_vertex_buffer(vb);
      cb->draw(6, 6);
      cb->end_render_pass();
      run("logic two");
      // (COPY_INVERTED: ~source on each)
      CHECK(close_pixel(m.pixels(u8)[0], ~argb(0.2f, 0.6f, 0.9f, 0.4f), 0));
      if (f16) {
        rp.color = f16;
        cb->begin();
        cb->begin_render_pass(rp);
        cb->bind_pipeline(logic_two);
        cb->bind_vertex_buffer(vb);
        cb->draw(6, 6);
        cb->end_render_pass();
        CHECK(!d.submit(cb) && d.failure() == GdFailure::Unsupported);
      }
    }
    d.destroy_command_buffer(cb);
  }
}

// Block-compressed textures (kFeatureCompressedFormats): BC1 to BC3, UNORM and sRGB, with levels. write_compressed puts each row of
// blocks of a level where 9.3's layout has it (checked through the GTT against the layout of 4 x 4 blocks), the binding table names the
// format with the image's size, levels and the pitch of a row of blocks, the sampler keeps its linear filter, and every refusal (an
// attachment, a wrong size, a layer or level the image lacks, the 32-bit pixel calls).
void test_compressed() {
  struct Case {
    g::Format format;
    uint16_t code;
  };
  const Case cases[] = {{g::Format::Bc1Unorm, format::kBc1Unorm},     {g::Format::Bc2Unorm, format::kBc2Unorm},     {g::Format::Bc3Unorm, format::kBc3Unorm},
                        {g::Format::Bc1Srgb, format::kBc1UnormSrgb}, {g::Format::Bc2Srgb, format::kBc2UnormSrgb}, {g::Format::Bc3Srgb, format::kBc3UnormSrgb}};
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    const GenIndex gen = gen_index(m.board.group);
    CHECK((d.info().features & g::kFeatureCompressedFormats) != 0);
    g::IImage* target = color_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* tex_fs = module(d, g::ShaderStage::Fragment, kFragmentTextured);
    g::GraphicsPipelineDesc td = pipeline_desc(vs, tex_fs);
    td.texture_count = 2;
    g::IPipeline* textured = d.create_graphics_pipeline(td);
    const std::vector<Vertex> v = {{{-1, -1, 0.5f, 1}, {0, 0, 0, 1}}, {{1, -1, 0.5f, 1}, {1, 0, 0, 1}}, {{1, 1, 0.5f, 1}, {1, 1, 0, 1}}};
    g::IBuffer* vb = vertex_buffer(d, v);
    g::ICommandBuffer* cb = d.create_command_buffer();
    CHECK(target && textured && vb && cb);
    for (const Case& c : cases) {
      g::ImageDesc desc;
      desc.extent = {20, 12};
      desc.format = c.format;
      desc.usage = g::kImageSampled;
      desc.mip_levels = 3;   // 20 x 12, 10 x 6, 5 x 3
      g::ImageDesc bad = desc;
      bad.usage = g::kImageSampled | g::kImageColorAttachment;
      CHECK(d.create_image(bad) == nullptr);
      g::IImage* img = d.create_image(desc);
      CHECK(img != nullptr);
      if (!img) continue;
      // The same layout the device must have used: 4 x 4 blocks of the format's size, linear.
      SurfaceDesc sd;
      sd.width = 20;
      sd.height = 12;
      sd.levels = 3;
      sd.block_width = sd.block_height = 4;
      sd.bytes_per_block = g::compressed_block_bytes(c.format);
      SurfaceLayout layout;
      uint32_t pitch = 0;
      uint64_t size = 0;
      CHECK(layout_surface(m.board.group, sd, &layout) == MemStatus::Ok && surface_size(layout, Tiling::Linear, &pitch, &size) == MemStatus::Ok);
      for (uint32_t level = 0; level < 3; ++level) {
        const uint32_t w = g::mip_extent(20, level), h = g::mip_extent(12, level);
        const uint64_t bytes = g::compressed_image_bytes(c.format, w, h), row = g::compressed_row_bytes(c.format, w);
        std::vector<uint8_t> blocks(bytes);
        for (uint64_t i = 0; i < bytes; ++i) blocks[i] = uint8_t(i * 7 + level * 31 + uint32_t(c.code));
        CHECK(!img->write_compressed(level, 0, ConstByteView(blocks.data(), bytes - 1)));
        CHECK(!img->write_compressed(level, 1, ConstByteView(blocks.data(), bytes)));
        CHECK(img->write_compressed(level, 0, ConstByteView(blocks.data(), bytes)));
        uint32_t x = 0, y = 0;
        uint64_t base = 0;
        CHECK(slice_position(layout, level, 0, &x, &y) == MemStatus::Ok && texel_offset(layout, Tiling::Linear, pitch, x, y, &base) == MemStatus::Ok);
        bool same = true;
        for (uint64_t r = 0; r < (h + 3) / 4; ++r)
          for (uint64_t i = 0; i < row; ++i) same = same && m.memory.r8(d.gpu_address(img) + uint32_t(base + r * pitch + i)) == blocks[r * row + i];
        CHECK(same);
      }
      std::vector<uint8_t> blocks(g::compressed_image_bytes(c.format, 20, 12));
      CHECK(!img->write_compressed(3, 0, ConstByteView(blocks.data(), blocks.size())));
      std::vector<uint32_t> words(20 * 12);
      CHECK(!img->read_pixels(ArrayView<uint32_t>(words.data(), words.size())) && !img->write_pixels(ArrayView<const uint32_t>(words.data(), words.size())));
      CHECK(!img->generate_mipmaps());
      // Sampled: the binding table's surface and the sampler.
      g::SamplerDesc s0;
      s0.filter = g::Filter::Linear;
      s0.mip_filter = g::MipFilter::Linear;
      cb->begin();
      cb->begin_render_pass(pass(target, nullptr));
      cb->bind_pipeline(textured);
      cb->bind_vertex_buffer(vb);
      cb->bind_texture(0, img, s0);
      cb->bind_texture(1, img, s0);
      cb->draw(3);
      cb->end_render_pass();
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] compressed: %s at %s\n", id, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
      const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
      namespace rs = state::RenderSurfaceState;
      namespace ss = state::SamplerState;
      uint32_t found = 0;
      for (uint32_t e = 0; e < kMaxBindingTableEntries; ++e) {
        if (!m.memory.in(pl.binding_table + 4 * e, 4)) break;
        const uint32_t surf = d.heap_base() + (m.memory.r32(pl.binding_table + 4 * e) & ~31u);
        if (!m.memory.in(surf, 24)) continue;
        std::vector<uint32_t> w(6);
        for (uint32_t k = 0; k < 6; ++k) w[k] = m.memory.r32(surf + 4 * k);
        const ArrayView<const uint32_t> sv(w.data(), gen == GenIndex::Gen4 ? 5 : 6);
        if (unpack(sv, gen, rs::kSurfaceBaseAddress) != d.gpu_address(img)) continue;
        ++found;
        CHECK(unpack(sv, gen, rs::kSurfaceFormat) == c.code && unpack(sv, gen, rs::kWidth) == 19 && unpack(sv, gen, rs::kHeight) == 11);
        CHECK(unpack(sv, gen, rs::kMipCountLod) == 2 && unpack(sv, gen, rs::kSurfacePitch) + 1 == pitch && unpack(sv, gen, rs::kTiledSurface) == 0);
      }
      CHECK(found == 2);
      std::vector<uint32_t> w(4);
      for (uint32_t k = 0; k < 4; ++k) w[k] = m.memory.r32(pl.samplers + 4 * k);
      const ArrayView<const uint32_t> s0v(w.data(), 4);
      CHECK(unpack(s0v, gen, ss::kMinModeFilter) == 1 && unpack(s0v, gen, ss::kMagModeFilter) == 1 && unpack(s0v, gen, ss::kMipModeFilter) == 3);
      d.destroy_image(img);
    }
    d.destroy_command_buffer(cb);
  }
}

// Logic operations in place of blending (kFeature2LogicOps, 11.11): every one of the sixteen over a cleared target on B8G8R8A8 and
// R8G8B8A8, the result compared with the interface's definition on the stored bytes; the write mask still applies, a blend state the
// pipeline also has is not used (CC_STATE gets the logic operation alone), the CC dwords, and an operation out of range refused.
void test_logic_ops() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    const GenIndex gen = gen_index(m.board.group);
    g::IImage* bgra = color_image(d);
    g::IImage* rgba = color_image(d, g::Format::R8G8B8A8Unorm);
    CHECK(bgra && rgba);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    // The source colour 0xA55A3CC3 (A 0xA5, R 0x5A, G 0x3C, B 0xC3) over the cleared 0x669933CC.
    const float sr = 0x5A / 255.0f, sg = 0x3C / 255.0f, sb = 0xC3 / 255.0f, sa = 0xA5 / 255.0f;
    const std::vector<Vertex> v = {{{-1, -1, 0.5f, 1}, {sr, sg, sb, sa}}, {{1, -1, 0.5f, 1}, {sr, sg, sb, sa}}, {{1, 1, 0.5f, 1}, {sr, sg, sb, sa}},
                                   {{-1, -1, 0.5f, 1}, {sr, sg, sb, sa}}, {{1, 1, 0.5f, 1}, {sr, sg, sb, sa}}, {{-1, 1, 0.5f, 1}, {sr, sg, sb, sa}}};
    g::IBuffer* vb = vertex_buffer(d, v);
    const uint32_t source = 0xA55A3CC3u, cleared = 0x669933CCu;
    const g::Vec4 clear = {0x99 / 255.0f, 0x33 / 255.0f, 0xCC / 255.0f, 0x66 / 255.0f};
    g::ICommandBuffer* cb = d.create_command_buffer();
    namespace cc = state::ColorCalcState;
    for (uint32_t op = 0; op < g::kLogicOpCount; ++op) {
      for (int form = 0; form < 3; ++form) {   // 0 B8G8R8A8, 1 R8G8B8A8, 2 B8G8R8A8 with a write mask and a blend state beside
        if (form != 0 && op % 5 != 1) continue;   // (every operation on B8G8R8A8; a few on the others)
        g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
        pd.logic_op_enable = true;
        pd.logic_op = static_cast<g::LogicOp>(op);
        uint32_t keep = 0;   // the channels the write mask leaves as they were
        if (form == 2) {
          pd.blend.custom = true;
          pd.blend.enable = true;
          pd.blend.src_color = pd.blend.src_alpha = g::BlendFactor::SrcAlpha;
          pd.blend.dst_color = pd.blend.dst_alpha = g::BlendFactor::InvSrcAlpha;
          pd.blend.write_mask = 0x5;   // red and blue
          keep = 0xFF00FF00u;
        }
        g::IPipeline* p = d.create_graphics_pipeline(pd);
        CHECK(p != nullptr);
        if (!p) continue;
        g::IImage* target = form == 1 ? rgba : bgra;
        cb->begin();
        cb->begin_render_pass(pass(target, nullptr, clear));
        cb->bind_pipeline(p);
        cb->bind_vertex_buffer(vb);
        cb->draw(6);
        cb->end_render_pass();
        const bool ok = d.submit(cb);
        if (!ok) printf("  [%04x] logic op %u: %s at %s\n", id, op, gd_failure_name(d.failure()), d.failed_step());
        CHECK(ok && m.model_failures == 0);
        const uint32_t want = (g::apply_logic_op(pd.logic_op, source, cleared) & ~keep) | (cleared & keep);
        const std::vector<uint32_t> px = m.pixels(target);
        const bool all = px[0] == want && px[kW * kH - 1] == want && px[33 * kW + 17] == want;
        if (!all) printf("  [%04x] logic op %u form %d: 0x%08x, want 0x%08x\n", id, op, form, px[0], want);
        CHECK(all);
        // COLOR_CALC_STATE of the draw: the logic operation on, its function, blending off.
        const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
        std::vector<uint32_t> w(8);
        for (uint32_t k = 0; k < 8; ++k) w[k] = m.memory.r32(pl.cc + 4 * k);
        const ArrayView<const uint32_t> ccv(w.data(), 8);
        CHECK(unpack(ccv, gen, cc::kLogicOpEnable) == 1 && unpack(ccv, gen, cc::kColorBufferBlendEnable) == 0);
        const uint32_t function = uint32_t(unpack(ccv, gen, cc::kLogicOpFunction));
        // (3D_Logic_Op_Function's value is the truth table: bit 2s+d for source bit s, destination bit d)
        for (uint32_t sbit = 0; sbit < 2; ++sbit)
          for (uint32_t dbit = 0; dbit < 2; ++dbit)
            CHECK(((function >> (2 * sbit + dbit)) & 1u) == (g::apply_logic_op(pd.logic_op, 0u - sbit, 0u - dbit) & 1u));
        d.destroy_pipeline(p);
      }
    }
    // A pipeline without the logic operation blends again (the state is the pipeline's, not left over).
    g::GraphicsPipelineDesc bd = pipeline_desc(vs, fs);
    bd.alpha_blend = true;
    g::IPipeline* blend = d.create_graphics_pipeline(bd);
    cb->begin();
    cb->begin_render_pass(pass(bgra, nullptr, clear));
    cb->bind_pipeline(blend);
    cb->bind_vertex_buffer(vb);
    cb->draw(6);
    cb->end_render_pass();
    CHECK(blend && d.submit(cb) && m.model_failures == 0);
    {
      const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
      std::vector<uint32_t> w(8);
      for (uint32_t k = 0; k < 8; ++k) w[k] = m.memory.r32(pl.cc + 4 * k);
      const ArrayView<const uint32_t> ccv(w.data(), 8);
      CHECK(unpack(ccv, gen, cc::kLogicOpEnable) == 0 && unpack(ccv, gen, cc::kColorBufferBlendEnable) == 1);
    }
    // An operation past the sixteen is refused.
    g::GraphicsPipelineDesc bad = pipeline_desc(vs, fs);
    bad.logic_op_enable = true;
    bad.logic_op = static_cast<g::LogicOp>(g::kLogicOpCount);
    CHECK(d.create_graphics_pipeline(bad) == nullptr);
    bad.logic_op_enable = false;   // (the field is not read without the enable)
    g::IPipeline* fine = d.create_graphics_pipeline(bad);
    CHECK(fine != nullptr);
    d.destroy_command_buffer(cb);
  }
}

// The stencil test against a D32_FLOAT_S8X24_UINT image (11.11, 11.14): stencil clears alone and with depth, a marking pipeline that
// writes no colour, EQUAL and NOTEQUAL tests, the compare and write masks, every operation on its outcome (fail, depth fail, pass),
// clamping and wrapping, a stencil pipeline on a pass whose depth image has no stencil plane (the test off), and the CC dwords.
void test_stencil() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* c = color_image(d);
    g::IImage* zs = stencil_image(d);
    g::IImage* z = depth_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    CHECK(c && zs && z && vs && fs);
    auto stencil_pipeline = [&](g::CompareOp cmp, uint8_t ref, g::StencilOp fail, g::StencilOp zfail, g::StencilOp pass_op, uint8_t cmask, uint8_t wmask,
                                bool color, bool depth) {
      g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
      pd.stencil.enable = true;
      pd.stencil.compare = cmp;
      pd.stencil.reference = ref;
      pd.stencil.fail_op = fail;
      pd.stencil.depth_fail_op = zfail;
      pd.stencil.pass_op = pass_op;
      pd.stencil.compare_mask = cmask;
      pd.stencil.write_mask = wmask;
      pd.blend.custom = true;
      pd.blend.write_mask = color ? 0xF : 0;
      pd.depth_test = pd.depth_write = depth;
      pd.depth_compare = g::CompareOp::Less;
      g::IPipeline* p = d.create_graphics_pipeline(pd);
      if (!p) printf("  [%04x] stencil pipeline: %s\n", id, d.last_message());
      return p;
    };
    using SO = g::StencilOp;
    g::IPipeline* mark = stencil_pipeline(g::CompareOp::Always, 0x5A, SO::Keep, SO::Keep, SO::Replace, 0xFF, 0xFF, false, false);
    g::IPipeline* equal = stencil_pipeline(g::CompareOp::Equal, 0x5A, SO::Keep, SO::Keep, SO::Keep, 0xFF, 0xFF, true, false);
    g::IPipeline* other = stencil_pipeline(g::CompareOp::NotEqual, 0x5A, SO::Keep, SO::Keep, SO::IncrementClamp, 0xFF, 0xFF, true, false);
    g::IPipeline* masked = stencil_pipeline(g::CompareOp::Equal, 0x0A, SO::Keep, SO::Keep, SO::Invert, 0x0F, 0xF0, true, false);
    g::IPipeline* depth = stencil_pipeline(g::CompareOp::Always, 0, SO::Zero, SO::DecrementWrap, SO::IncrementWrap, 0xFF, 0xFF, true, true);
    CHECK(mark && equal && other && masked && depth);
    std::vector<Vertex> v = {{{-0.5f, -0.5f, 0.2f, 1}, {1, 0, 0, 1}}, {{0.5f, -0.5f, 0.2f, 1}, {1, 0, 0, 1}}, {{0, 0.5f, 0.2f, 1}, {1, 0, 0, 1}}};
    auto quad = [&](float zv, float r, float gr, float b) {
      const float q[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
      for (const auto& p : q) v.push_back({{p[0], p[1], zv, 1}, {r, gr, b, 1}});
    };
    quad(0.5f, 0, 1, 0);   // 3: green
    quad(0.5f, 0, 0, 1);   // 9: blue
    quad(0.5f, 1, 0, 0);   // 15: red
    quad(0.7f, 1, 1, 1);   // 21: white, behind
    g::IBuffer* vb = vertex_buffer(d, v);
    constexpr uint32_t kPitch = kW * 8;
    g::ICommandBuffer* cb = d.create_command_buffer();
    auto run = [&](const char* what) {
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] stencil %s: %s at %s\n", id, what, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
    };
    // Pass 1: clear to stencil 3, mark the triangle 0x5A without colour, green where it is 0x5A, blue (and stencil + 1) elsewhere.
    g::RenderPassBegin first = pass(c, zs, {0, 0, 0, 1}, 1.0f);
    first.clear_stencil_value = 3;
    cb->begin();
    cb->begin_render_pass(first);
    cb->bind_vertex_buffer(vb);
    cb->bind_pipeline(mark);
    cb->draw(3);
    cb->bind_pipeline(equal);
    cb->draw(6, 3);
    cb->bind_pipeline(other);
    cb->draw(6, 9);
    cb->end_render_pass();
    run("marks");
    std::vector<uint32_t> px = m.pixels(c);
    CHECK(px[32 * kW + 32] == 0xFF00FF00u && px[2 * kW + 2] == 0xFF0000FFu && px[61 * kW + 61] == 0xFF0000FFu);
    CHECK(m.stencil(zs, kPitch, 32, 32) == 0x5A && m.stencil(zs, kPitch, 2, 2) == 4 && m.stencil(zs, kPitch, 61, 61) == 4);
    CHECK(fabsf(m.depth(zs, kPitch, 32, 32, 8) - 1.0f) < 1e-6f && m.stats.stencil_failed > 0);
    // Pass 2 (nothing cleared): the masks (0x5A & 0x0F == 0x0A passes: Invert through the write mask 0xF0 gives 0xAA; 4 fails: kept),
    // then a depth-tested quad at 0.5 (passes: +1 with wrap, depth written), then one at 0.7 (fails depth: -1).
    g::RenderPassBegin keep = pass(c, zs);
    keep.clear_color = keep.clear_depth = keep.clear_stencil = false;
    cb->begin();
    cb->begin_render_pass(keep);
    cb->bind_vertex_buffer(vb);
    cb->bind_pipeline(masked);
    cb->draw(6, 15);
    cb->end_render_pass();
    run("masks");
    px = m.pixels(c);
    CHECK(px[32 * kW + 32] == 0xFFFF0000u && px[2 * kW + 2] == 0xFF0000FFu);
    CHECK(m.stencil(zs, kPitch, 32, 32) == 0xAA && m.stencil(zs, kPitch, 2, 2) == 4);
    cb->begin();
    cb->begin_render_pass(keep);
    cb->bind_vertex_buffer(vb);
    cb->bind_pipeline(depth);
    cb->draw(6, 3);
    cb->end_render_pass();
    run("depth pass");
    CHECK(m.stencil(zs, kPitch, 32, 32) == 0xAB && m.stencil(zs, kPitch, 2, 2) == 5 && fabsf(m.depth(zs, kPitch, 2, 2, 8) - 0.5f) < 1e-6f);
    CHECK(m.pixels(c)[2 * kW + 2] == 0xFF00FF00u);
    cb->begin();
    cb->begin_render_pass(keep);
    cb->bind_vertex_buffer(vb);
    cb->bind_pipeline(depth);
    cb->draw(6, 21);
    cb->end_render_pass();
    run("depth fail");
    CHECK(m.stencil(zs, kPitch, 32, 32) == 0xAA && m.stencil(zs, kPitch, 2, 2) == 4 && m.pixels(c)[2 * kW + 2] == 0xFF00FF00u);
    // A stencil clear alone keeps depth and colour; decrement-wrap at 0 gives 255, increment-clamp at 255 stays.
    g::RenderPassBegin only = keep;
    only.clear_stencil = true;
    only.clear_stencil_value = 0;
    cb->begin();
    cb->begin_render_pass(only);
    cb->bind_vertex_buffer(vb);
    cb->bind_pipeline(depth);
    cb->draw(6, 21);
    cb->end_render_pass();
    run("stencil clear");
    CHECK(m.stencil(zs, kPitch, 2, 2) == 255 && m.stencil(zs, kPitch, 32, 32) == 255 && fabsf(m.depth(zs, kPitch, 2, 2, 8) - 0.5f) < 1e-6f);
    CHECK(m.pixels(c)[2 * kW + 2] == 0xFF00FF00u);
    cb->begin();
    cb->begin_render_pass(keep);
    cb->bind_vertex_buffer(vb);
    cb->bind_pipeline(other);
    cb->draw(6, 9);
    cb->end_render_pass();
    run("clamp");
    CHECK(m.stencil(zs, kPitch, 2, 2) == 255 && m.pixels(c)[2 * kW + 2] == 0xFF0000FFu);
    // A depth clear alone keeps the stencil.
    g::RenderPassBegin zonly = pass(c, zs, {0, 0, 0, 1}, 0.25f);
    zonly.clear_color = zonly.clear_stencil = false;
    cb->begin();
    cb->begin_render_pass(zonly);
    cb->end_render_pass();
    run("depth clear");
    CHECK(m.stencil(zs, kPitch, 5, 5) == 255 && fabsf(m.depth(zs, kPitch, 5, 5, 8) - 0.25f) < 1e-6f);
    // The colour calculator of the masked pipeline: test enable, EQUAL (3), pass op INVERT (7), masks and reference.
    {
      cb->begin();
      cb->begin_render_pass(keep);
      cb->bind_vertex_buffer(vb);
      cb->bind_pipeline(masked);
      cb->draw(6, 15);
      cb->end_render_pass();
      run("state");
      const uint32_t at = d.last_placement().cc;
      std::vector<uint32_t> ccw(8);
      for (uint32_t k = 0; k < 8; ++k) ccw[k] = m.memory.r32(at + 4 * k);
      const ArrayView<const uint32_t> cv(ccw.data(), ccw.size());
      namespace cs = state::ColorCalcState;
      const GenIndex gen = gen_index(m.board.group);
      CHECK(unpack(cv, gen, cs::kStencilTestEnable) == 1 && unpack(cv, gen, cs::kStencilTestFunction) == 3 && unpack(cv, gen, cs::kStencilPassDepthPassOp) == 7);
      CHECK(unpack(cv, gen, cs::kStencilTestMask) == 0x0F && unpack(cv, gen, cs::kStencilWriteMask) == 0xF0 && unpack(cv, gen, cs::kStencilReferenceValue) == 0x0A);
      CHECK(unpack(cv, gen, cs::kStencilBufferWriteEnable) == 1 && unpack(cv, gen, cs::kDoubleSidedStencilEnable) == 0);
    }
    // A stencil pipeline on a pass whose depth image has no stencil plane: the test is off, the quad is drawn everywhere.
    cb->begin();
    cb->begin_render_pass(pass(c, z, {0, 0, 0, 1}, 1.0f));
    cb->bind_vertex_buffer(vb);
    cb->bind_pipeline(equal);
    cb->draw(6, 3);
    cb->end_render_pass();
    run("no plane");
    px = m.pixels(c);
    CHECK(px[2 * kW + 2] == 0xFF00FF00u && px[32 * kW + 32] == 0xFF00FF00u);
    // A pipeline that writes no stencil (write mask 0) has the buffer write enable off.
    g::IPipeline* reader = stencil_pipeline(g::CompareOp::Equal, 0xFF, SO::Zero, SO::Zero, SO::Zero, 0xFF, 0, true, false);
    CHECK(reader != nullptr);
    cb->begin();
    cb->begin_render_pass(keep);
    cb->bind_vertex_buffer(vb);
    cb->bind_pipeline(reader);
    cb->draw(6, 15);
    cb->end_render_pass();
    run("no write");
    CHECK(m.stencil(zs, kPitch, 2, 2) == 255 && m.pixels(c)[2 * kW + 2] == 0xFFFF0000u);
    d.destroy_pipeline(reader);
    d.destroy_command_buffer(cb);
  }
}

// Vertex formats beyond the float and four-component ones (11.5): the packed formats the fetcher reads directly (B8G8R8A8 and
// B8G8R8X8 through B8G8R8A8_UNORM, R10G10B10A2_UNORM/UINT, R11G11B10_FLOAT) and the three-component 8- and 16-bit integers fetched as
// their four-component form, each the colour of a full-screen quad from its own tightly packed buffer in slot 1. The integer buffers
// hold exactly six attributes, so the last fetch reads past the attribute's end into the buffer's slack (on Ironlake within the end
// address the device gives the fetcher).
void test_vertex_formats() {
  const char* kUnsigned =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\nDCL TEMP[0]\n"
      "MOV OUT[0], IN[0]\nU2F TEMP[0], IN[1]\nMUL OUT[1], TEMP[0], CONST[0]\nEND\n";
  const char* kSigned =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\nDCL TEMP[0]\n"
      "MOV OUT[0], IN[0]\nI2F TEMP[0], IN[1]\nMUL OUT[1], TEMP[0], CONST[0]\nEND\n";
  struct Case {
    const char* name;
    g::VertexFormat format;
    int shader;   // 0 the plain kVertex, 1 U2F, 2 I2F
    std::vector<uint8_t> attribute;
    float scale[4];
    uint32_t expect;
  };
  auto word = [](uint32_t w) { return std::vector<uint8_t>{uint8_t(w), uint8_t(w >> 8), uint8_t(w >> 16), uint8_t(w >> 24)}; };
  const float k255 = 1.0f / 255.0f;
  const Case cases[] = {
      {"Bgra8Unorm", g::VertexFormat::Bgra8Unorm, 0, {0x33, 0x66, 0x99, 0x80}, {}, 0x80996633u},
      {"Bgrx8Unorm", g::VertexFormat::Bgrx8Unorm, 0, {0x33, 0x66, 0x99, 0x00}, {}, 0xFF996633u},
      {"Rgb10A2Unorm", g::VertexFormat::Rgb10A2Unorm, 0, word(1023u | 512u << 10 | 0u << 20 | 3u << 30), {}, argb(1, 512.0f / 1023, 0, 1)},
      {"Rgb10A2Uint", g::VertexFormat::Rgb10A2Uint, 1, word(255u | 128u << 10 | 0u << 20 | 1u << 30), {k255, k255, k255, 1}, argb(1, 128 * k255, 0, 1)},
      {"Rg11B10Float", g::VertexFormat::Rg11B10Float, 0, word(0x3C0u | 0x380u << 11 | 0x1A0u << 22), {}, argb(1, 0.5f, 0.25f, 1)},
      {"Uint8x3", g::VertexFormat::Uint8x3, 1, {255, 128, 64}, {k255, k255, k255, 1}, argb(1, 128 * k255, 64 * k255, 1)},
      {"Sint8x3", g::VertexFormat::Sint8x3, 2, {127, 64, 0xC0}, {1.0f / 127, 1.0f / 127, -1.0f / 64, 1}, argb(1, 64.0f / 127, 1, 1)},
      {"Uint16x3", g::VertexFormat::Uint16x3, 1, {0x00, 0x01, 0x80, 0x00, 0x40, 0x00}, {1.0f / 256, 1.0f / 256, 1.0f / 256, 1}, argb(1, 0.5f, 0.25f, 1)},
      {"Sint16x3", g::VertexFormat::Sint16x3, 2, {0x00, 0xFF, 0x80, 0x00, 0x40, 0x00}, {-1.0f / 256, 1.0f / 256, 1.0f / 256, 1}, argb(1, 0.5f, 0.25f, 1)},
  };
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* target = color_image(d);
    g::IShaderModule* vs[3] = {module(d, g::ShaderStage::Vertex, kVertex), module(d, g::ShaderStage::Vertex, kUnsigned),
                               module(d, g::ShaderStage::Vertex, kSigned)};
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    CHECK(target && vs[0] && vs[1] && vs[2] && fs);
    const std::vector<Vertex> quad = {{{-1, -1, 0.5f, 1}, {0, 0, 0, 0}}, {{1, -1, 0.5f, 1}, {0, 0, 0, 0}}, {{1, 1, 0.5f, 1}, {0, 0, 0, 0}},
                                      {{-1, -1, 0.5f, 1}, {0, 0, 0, 0}}, {{1, 1, 0.5f, 1}, {0, 0, 0, 0}}, {{-1, 1, 0.5f, 1}, {0, 0, 0, 0}}};
    g::IBuffer* positions = vertex_buffer(d, quad);
    g::ICommandBuffer* cb = d.create_command_buffer();
    CHECK(positions && cb);
    for (const Case& c : cases) {
      g::GraphicsPipelineDesc pd = pipeline_desc(vs[c.shader], fs);
      pd.attributes[1] = {1, c.format, 0};
      pd.attributes[1].slot = 1;
      const uint32_t stride = g::vertex_format_bytes(c.format);
      pd.slot_strides[1] = stride;
      g::IPipeline* p = d.create_graphics_pipeline(pd);
      if (!p) printf("  [%04x] format %s refused: %s\n", id, c.name, d.last_message());
      CHECK(p != nullptr);
      if (!p) continue;
      CHECK(c.attribute.size() == stride);
      g::IBuffer* colours = d.create_buffer(6 * stride, g::kBufferVertex);
      CHECK(colours != nullptr);
      ByteView map = colours->map();
      for (uint32_t v = 0; v < 6; ++v)
        for (uint32_t b = 0; b < stride; ++b) map[v * stride + b] = c.attribute[b];
      colours->unmap();
      cb->begin();
      cb->begin_render_pass(pass(target, nullptr, {0, 0, 0, 0}));
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer(positions);
      cb->bind_vertex_buffer_slot(1, colours, 0);
      cb->push_constants(c.scale, sizeof(c.scale));
      cb->draw(6);
      cb->end_render_pass();
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] format %s: %s at %s\n", id, c.name, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
      uint32_t bad = 0;
      for (uint32_t px : m.pixels(target)) bad += !close_pixel(px, c.expect, 1);
      if (bad) printf("  [%04x] format %s: %u pixels off (%08x, expected %08x)\n", id, c.name, bad, m.pixels(target)[0], c.expect);
      CHECK(bad == 0);
      d.destroy_buffer(colours);
      d.destroy_pipeline(p);
    }
    d.destroy_command_buffer(cb);
  }
}

// Every plain vertex format of kFeatureVertexFormats (graphics::VertexFormat 0 .. 47) on every generation: each component a different
// code (the most negative SNORM code among them), the value the shader sees computed here from the interface's definition (Unorm
// v / (2^n - 1), Snorm v / (2^(n-1) - 1) with the most negative code -1, integers as integers, Half decoded, missing components 0 and W
// 1), turned into a colour by a MAD with constants chosen per type. Half3 is fetched as R16G16B16A16_FLOAT with W stored by the control
// (VertexFixup::Widen3To4), the three-component 8- and 16-bit integers the same way.
void test_vertex_formats_all() {
  const char* kShaders[3] = {
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
      "MOV OUT[0], IN[0]\nMAD OUT[1], IN[1], CONST[0], CONST[1]\nEND\n",
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
      "MOV OUT[0], IN[0]\nU2F TEMP[0], IN[1]\nMAD OUT[1], TEMP[0], CONST[0], CONST[1]\nEND\n",
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
      "MOV OUT[0], IN[0]\nI2F TEMP[0], IN[1]\nMAD OUT[1], TEMP[0], CONST[0], CONST[1]\nEND\n"};
  using T = g::VertexType;
  // Per type: the raw codes of the four components (as 64-bit integers, or the float bits), the shader (0 float, 1 U2F, 2 I2F), and
  // the scale and bias that put every value in 0..1.
  struct TypeCase {
    T type;
    int64_t raw[4];
    int shader;
    float scale, bias;
  };
  auto f32 = [](float f) { uint32_t u; memcpy(&u, &f, 4); return int64_t(u); };
  const TypeCase types[] = {
      {T::Float, {f32(0.75f), f32(0.5f), f32(-0.25f), f32(1.0f)}, 0, 0.5f, 0.5f},
      {T::Unorm8, {255, 128, 64, 32}, 0, 1, 0},
      {T::Snorm8, {127, 64, -128, -32}, 0, 0.5f, 0.5f},
      {T::Uint8, {200, 100, 50, 25}, 1, 1.0f / 200, 0},
      {T::Sint8, {-100, 50, -25, 12}, 2, 1.0f / 200, 0.5f},
      {T::Unorm16, {65535, 32768, 16384, 8192}, 0, 1, 0},
      {T::Snorm16, {32767, -16384, -32768, 8192}, 0, 0.5f, 0.5f},
      {T::Uint16, {60000, 1000, 30000, 7}, 1, 1.0f / 60000, 0},
      {T::Sint16, {-30000, 1000, 15000, -7}, 2, 1.0f / 60000, 0.5f},
      {T::Half, {0x3C00, 0x3800, 0xB400, 0x3A00}, 0, 0.5f, 0.5f},
      {T::Uint32, {100000, 1000, 70000, 1}, 1, 1.0f / 100000, 0},
      {T::Sint32, {-100000, 1000, 70000, -1}, 2, 1.0f / 200000, 0.5f},
  };
  auto half = [](uint32_t h) {
    const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
    const float f = e == 0 ? std::ldexp(float(m), -24) : std::ldexp(1.0f + float(m) / 1024.0f, int(e) - 15);
    return (h & 0x8000u) ? -f : f;
  };
  // The value the shader reads for component k of a format of n components of type t (the interface's definition).
  auto value = [&](const TypeCase& t, uint32_t n, uint32_t k) -> float {
    if (k >= n) return k == 3 ? 1.0f : 0.0f;
    const int64_t r = t.raw[k];
    switch (t.type) {
      case T::Float: { const uint32_t u = uint32_t(r); float f; memcpy(&f, &u, 4); return f; }
      case T::Unorm8: return float(r) / 255.0f;
      case T::Unorm16: return float(r) / 65535.0f;
      case T::Snorm8: return std::max(float(r) / 127.0f, -1.0f);
      case T::Snorm16: return std::max(float(r) / 32767.0f, -1.0f);
      case T::Half: return half(uint32_t(r));
      default: return float(r);
    }
  };
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    CHECK((d.info().features & g::kFeatureVertexFormats) != 0);
    g::IImage* target = color_image(d);
    g::IShaderModule* vs[3] = {module(d, g::ShaderStage::Vertex, kShaders[0]), module(d, g::ShaderStage::Vertex, kShaders[1]),
                               module(d, g::ShaderStage::Vertex, kShaders[2])};
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    CHECK(target && vs[0] && vs[1] && vs[2] && fs);
    const std::vector<Vertex> quad = {{{-1, -1, 0.5f, 1}, {0, 0, 0, 0}}, {{1, -1, 0.5f, 1}, {0, 0, 0, 0}}, {{1, 1, 0.5f, 1}, {0, 0, 0, 0}},
                                      {{-1, -1, 0.5f, 1}, {0, 0, 0, 0}}, {{1, 1, 0.5f, 1}, {0, 0, 0, 0}}, {{-1, 1, 0.5f, 1}, {0, 0, 0, 0}}};
    g::IBuffer* positions = vertex_buffer(d, quad);
    g::ICommandBuffer* cb = d.create_command_buffer();
    CHECK(positions && cb);
    uint32_t tried = 0;
    for (const TypeCase& t : types) {
      for (uint32_t n = 1; n <= 4; ++n) {
        const g::VertexFormat format = static_cast<g::VertexFormat>(static_cast<uint32_t>(t.type) * 4 + n - 1);
        CHECK(g::vertex_format_type(format) == t.type && g::vertex_format_components(format) == n);
        const uint32_t size = g::vertex_type_bytes(t.type);
        const uint32_t stride = g::vertex_format_bytes(format);   // packed tightly: a widened fetch reads into the next vertex
        g::GraphicsPipelineDesc pd = pipeline_desc(vs[t.shader], fs);
        pd.attributes[1] = {1, format, 0};
        pd.attributes[1].slot = 1;
        pd.slot_strides[1] = stride;
        g::IPipeline* p = d.create_graphics_pipeline(pd);
        if (!p) printf("  [%04x] vertex format %u refused: %s\n", id, unsigned(format), d.last_message());
        CHECK(p != nullptr);
        if (!p) continue;
        ++tried;
        g::IBuffer* attributes = d.create_buffer(6 * stride, g::kBufferVertex);
        CHECK(attributes != nullptr);
        ByteView map = attributes->map();
        for (uint32_t v = 0; v < 6; ++v)
          for (uint32_t k = 0; k < n; ++k)
            for (uint32_t b = 0; b < size; ++b) map[v * stride + k * size + b] = uint8_t(uint64_t(t.raw[k]) >> (8 * b));
        attributes->unmap();
        const float constants[8] = {t.scale, t.scale, t.scale, t.scale, t.bias, t.bias, t.bias, t.bias};
        float c[4];
        for (uint32_t k = 0; k < 4; ++k) c[k] = value(t, n, k) * t.scale + t.bias;
        const uint32_t expect = argb(c[0], c[1], c[2], c[3]);
        cb->begin();
        cb->begin_render_pass(pass(target, nullptr, {0, 0, 0, 0}));
        cb->bind_pipeline(p);
        cb->bind_vertex_buffer(positions);
        cb->bind_vertex_buffer_slot(1, attributes, 0);
        cb->push_constants(constants, sizeof(constants));
        cb->draw(6);
        cb->end_render_pass();
        const bool ok = d.submit(cb);
        if (!ok || m.model_failures != 0) printf("  [%04x] vertex format %u: %s at %s\n", id, unsigned(format), gd_failure_name(d.failure()), d.failed_step());
        CHECK(ok && m.model_failures == 0);
        uint32_t bad = 0;
        for (uint32_t px : m.pixels(target)) bad += !close_pixel(px, expect, 1);
        if (bad) printf("  [%04x] vertex format %u: %u pixels off (%08x, expected %08x)\n", id, unsigned(format), bad, m.pixels(target)[0], expect);
        CHECK(bad == 0);
        d.destroy_buffer(attributes);
        d.destroy_pipeline(p);
      }
    }
    CHECK(tried == 48);
    d.destroy_command_buffer(cb);
  }
}

// The texture kinds (kFeatureTextureKinds, 9.3, 11.12, 11.13): volumes, arrays and cubes of one level, sampled only. Each layer is written
// and read back and lands where 9.3's layouts put it (computed here from the document's formulas: the 2D layout's QPitch h(0) + h(1) +
// 22 rows, the 3D layout's slices h(0) apart at level 0, cubes in the 3D layout on 965 and G4X and in the 2D layout on Ironlake); a
// draw samples each through a kernel of its target (the sampler message carries u, v and r: the model's sampler answers with its
// parameters, so the colour's blue is r), with the surface type, depth and cube face enables of 11.12 and the sampler's third mode
// (clamp; a cube's three modes clamp, not "cube": no filtering across faces). Refusals: an image of another kind than the kernel's
// target, views of part of an image, levels, attachments, sizes and kinds the device does not make, 1D targets.
void test_texture_kinds() {
  auto fragment = [](const char* target) {
    static char text[3][512];
    static int next = 0;
    char* t = text[next++ % 3];
    snprintf(t, 512,
             "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL SAMP[0]\nDCL SVIEW[0], %s, FLOAT\nDCL TEMP[0]\n"
             "TEX TEMP[0], IN[0], SAMP[0], %s\nMOV OUT[0], TEMP[0]\nEND\n",
             target, target);
    return static_cast<const char*>(t);
  };
  struct KindCase {
    const char* name;
    g::TextureKind kind;
    const char* target;
    uint32_t width, height, layers;
    uint32_t surface_type, depth_field;
  };
  const KindCase kinds[] = {
      {"volume", g::TextureKind::Texture3D, "3D", 16, 8, 3, 2, 2},
      {"array", g::TextureKind::Texture2DArray, "2D_ARRAY", 16, 8, 5, 1, 4},
      {"cube", g::TextureKind::TextureCube, "CUBE", 8, 8, 1, 3, 0},
  };
  namespace rs = state::RenderSurfaceState;
  namespace ss = state::SamplerState;
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    const GenIndex gen = gen_index(m.board.group);
    CHECK((d.info().features & g::kFeatureTextureKinds) != 0);
    g::IImage* target = color_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs2d = module(d, g::ShaderStage::Fragment, fragment("2D"));
    CHECK(target && vs && fs2d);
    const std::vector<Vertex> v = {{{-1, -1, 0.5f, 1}, {0.25f, 0.5f, 0.75f, 1}}, {{1, -1, 0.5f, 1}, {0.25f, 0.5f, 0.75f, 1}},
                                   {{1, 1, 0.5f, 1}, {0.25f, 0.5f, 0.75f, 1}}};
    g::IBuffer* vb = vertex_buffer(d, v);
    g::ICommandBuffer* cb = d.create_command_buffer();
    CHECK(vb && cb);
    g::IPipeline* p2d = nullptr;
    {
      g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs2d);
      pd.texture_count = 1;
      p2d = d.create_graphics_pipeline(pd);
      CHECK(p2d != nullptr);
    }
    for (const KindCase& k : kinds) {
      g::ImageDesc td;
      td.extent = {k.width, k.height};
      td.format = g::Format::B8G8R8A8Unorm;
      td.usage = g::kImageSampled;
      td.kind = k.kind;
      td.layers = k.layers;
      g::IImage* tex = d.create_image(td);
      if (!tex) printf("  [%04x] %s refused: %s\n", id, k.name, d.last_message());
      CHECK(tex != nullptr);
      if (!tex) continue;
      const uint32_t layers = g::image_layer_count(k.kind, k.layers);
      CHECK(tex->layer_count() == layers);
      // Each layer a pattern of its own, written and read back.
      const uint32_t n = k.width * k.height;
      std::vector<uint32_t> pattern(n), back(n);
      for (uint32_t z = 0; z < layers; ++z) {
        for (uint32_t i = 0; i < n; ++i) pattern[i] = 0xFF000000u | z << 16 | i;
        CHECK(tex->write_layer_pixels(z, ArrayView<const uint32_t>(pattern.data(), n)));
      }
      CHECK(!tex->write_layer_pixels(layers, ArrayView<const uint32_t>(pattern.data(), n)));
      CHECK(!tex->write_layer_pixels(0, ArrayView<const uint32_t>(pattern.data(), n - 1)));
      // Where 9.3 puts layer z: linear, the pitch of the level-0 width (aligned to 4 texels) times 4 bytes.
      const bool three_d = k.kind == g::TextureKind::Texture3D || (k.kind == g::TextureKind::TextureCube && gen != GenIndex::Ironlake);
      const uint32_t h0 = (k.height + 1) & ~1u, h1 = ((k.height / 2 ? k.height / 2 : 1) + 1) & ~1u;
      const uint32_t rows_apart = three_d ? h0 : h0 + h1 + 22;
      const uint32_t pitch = ((k.width + 3) & ~3u) * 4;
      uint32_t misplaced = 0;
      for (uint32_t z = 0; z < layers; ++z) {
        CHECK(tex->read_layer_pixels(z, ArrayView<uint32_t>(back.data(), n)));
        for (uint32_t i = 0; i < n; ++i) {
          misplaced += back[i] != (0xFF000000u | z << 16 | i);
          const uint32_t x = i % k.width, y = i / k.width;
          misplaced += m.memory.r32(d.gpu_address(tex) + (z * rows_apart + y) * pitch + x * 4) != (0xFF000000u | z << 16 | i);
        }
      }
      if (misplaced) printf("  [%04x] %s: %u texels misplaced\n", id, k.name, misplaced);
      CHECK(misplaced == 0);
      // A draw through a kernel of the image's target.
      g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, fragment(k.target));
      CHECK(fs != nullptr);
      g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
      pd.texture_count = 1;
      g::IPipeline* p = d.create_graphics_pipeline(pd);
      CHECK(p != nullptr);
      g::SamplerDesc sd;
      sd.address_u = g::AddressMode::Repeat;
      sd.address_v = g::AddressMode::MirrorRepeat;
      auto draw = [&](g::IPipeline* pipeline, bool with_view, const g::TextureView& view) {
        cb->begin();
        cb->begin_render_pass(pass(target, nullptr));
        cb->bind_pipeline(pipeline);
        cb->bind_vertex_buffer(vb);
        if (with_view) cb->bind_texture_view(0, tex, sd, view);
        else cb->bind_texture(0, tex, sd);
        cb->draw(3);
        cb->end_render_pass();
        return d.submit(cb);
      };
      const bool ok = draw(p, false, {});
      if (!ok) printf("  [%04x] %s draw: %s at %s\n", id, k.name, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
      // The sampler got u, v and r: blue is the r of the coordinate.
      uint32_t coloured = 0;
      for (uint32_t px : m.pixels(target)) coloured += close_pixel(px | 0xFF000000u, argb(0.25f, 0.5f, 0.75f, 1), 1);
      CHECK(coloured > 0);
      // The surface (11.12) and the sampler (11.13).
      const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
      bool found = false;
      for (uint32_t e = 0; e < kMaxBindingTableEntries; ++e) {
        if (!m.memory.in(pl.binding_table + 4 * e, 4)) break;
        const uint32_t surf = d.heap_base() + (m.memory.r32(pl.binding_table + 4 * e) & ~31u);
        if (!m.memory.in(surf, 24)) continue;
        std::vector<uint32_t> w(6);
        for (uint32_t q = 0; q < 6; ++q) w[q] = m.memory.r32(surf + 4 * q);
        const ArrayView<const uint32_t> sv(w.data(), gen == GenIndex::Gen4 ? 5 : 6);
        if (uint32_t(unpack(sv, gen, rs::kSurfaceBaseAddress)) != d.gpu_address(tex)) continue;
        found = true;
        CHECK(unpack(sv, gen, rs::kSurfaceType) == k.surface_type && unpack(sv, gen, rs::kDepth) == k.depth_field);
        CHECK(unpack(sv, gen, rs::kWidth) == k.width - 1 && unpack(sv, gen, rs::kHeight) == k.height - 1 && unpack(sv, gen, rs::kSurfacePitch) == pitch - 1);
        const uint32_t faces = uint32_t(unpack(sv, gen, rs::kCubeFaceEnablePositiveX) + unpack(sv, gen, rs::kCubeFaceEnableNegativeX) +
                                        unpack(sv, gen, rs::kCubeFaceEnablePositiveY) + unpack(sv, gen, rs::kCubeFaceEnableNegativeY) +
                                        unpack(sv, gen, rs::kCubeFaceEnablePositiveZ) + unpack(sv, gen, rs::kCubeFaceEnableNegativeZ));
        CHECK(faces == (k.kind == g::TextureKind::TextureCube ? 6u : 0u));
      }
      CHECK(found);
      std::vector<uint32_t> sw(4);
      for (uint32_t q = 0; q < 4; ++q) sw[q] = m.memory.r32(pl.samplers + 4 * q);
      const ArrayView<const uint32_t> s0(sw.data(), 4);
      const uint64_t clamp = enums::TextureCoordinateMode::kClamp;
      if (k.kind == g::TextureKind::TextureCube) {
        CHECK(unpack(s0, gen, ss::kTcxAddressControlMode) == clamp && unpack(s0, gen, ss::kTcyAddressControlMode) == clamp &&
              unpack(s0, gen, ss::kTczAddressControlMode) == clamp);
      } else {
        CHECK(unpack(s0, gen, ss::kTcxAddressControlMode) == enums::TextureCoordinateMode::kWrap &&
              unpack(s0, gen, ss::kTcyAddressControlMode) == enums::TextureCoordinateMode::kMirror &&
              unpack(s0, gen, ss::kTczAddressControlMode) == clamp);
      }
      // A view of the whole image of its own kind is taken; a view of part of it, or of another kind, is not.
      g::TextureView whole;
      whole.kind = k.kind;
      CHECK(draw(p, true, whole) && m.model_failures == 0);
      whole.layer_count = layers;
      whole.level_count = 1;
      CHECK(draw(p, true, whole));
      g::TextureView part = whole;
      part.layer_count = 1;
      CHECK(!draw(p, true, part) && d.failure() == GdFailure::Unsupported);
      part = whole;
      part.kind = g::TextureKind::Texture2D;
      CHECK(!draw(p, true, part) && d.failure() == GdFailure::Unsupported);
      // A kernel of another target: refused, nothing runs.
      const uint32_t before = m.batches;
      CHECK(!draw(p2d, false, {}) && d.failure() == GdFailure::TextureRefused && m.batches == before);
      d.destroy_pipeline(p);
      d.destroy_shader_module(fs);
      d.destroy_image(tex);
    }
    // A 2D image under a kernel of a layered target: refused.
    {
      g::ImageDesc td;
      td.extent = {8, 8};
      td.format = g::Format::B8G8R8A8Unorm;
      td.usage = g::kImageSampled;
      g::IImage* flat = d.create_image(td);
      g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, fragment("CUBE"));
      g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
      pd.texture_count = 1;
      g::IPipeline* p = d.create_graphics_pipeline(pd);
      CHECK(flat && fs && p);
      cb->begin();
      cb->begin_render_pass(pass(target, nullptr));
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer(vb);
      cb->bind_texture(0, flat, g::SamplerDesc{});
      cb->draw(3);
      cb->end_render_pass();
      CHECK(!d.submit(cb) && d.failure() == GdFailure::TextureRefused);
      // The pipeline keeps the kernel's targets when the module goes.
      d.destroy_shader_module(fs);
      CHECK(!d.submit(cb) && d.failure() == GdFailure::TextureRefused);
      d.destroy_pipeline(p);
      d.destroy_image(flat);
    }
    // The wide formats and block-compressed images layer by layer.
    if (gen == GenIndex::Ironlake) {
      g::ImageDesc td;
      td.extent = {4, 2};
      td.format = g::Format::R32G32B32A32Float;
      td.usage = g::kImageSampled;
      td.kind = g::TextureKind::Texture2DArray;
      td.layers = 3;
      g::IImage* wide = d.create_image(td);
      CHECK(wide != nullptr);
      if (wide) {
        std::vector<g::Vec4> in(8), out(8);
        for (uint32_t z = 0; z < 3; ++z) {
          for (uint32_t i = 0; i < 8; ++i) in[i] = g::Vec4{float(z), float(i), 0.5f, -1.0f};
          CHECK(wide->write_layer_pixels_float(z, ArrayView<const g::Vec4>(in.data(), 8)));
        }
        CHECK(!wide->write_layer_pixels_float(3, ArrayView<const g::Vec4>(in.data(), 8)));
        CHECK(!wide->write_layer_pixels(0, ArrayView<const uint32_t>(nullptr, 0)));
        uint32_t wrong = 0;
        for (uint32_t z = 0; z < 3; ++z) {
          CHECK(wide->read_layer_pixels_float(z, ArrayView<g::Vec4>(out.data(), 8)));
          for (uint32_t i = 0; i < 8; ++i) wrong += out[i].x != float(z) || out[i].y != float(i) || out[i].z != 0.5f || out[i].w != -1.0f;
        }
        CHECK(wrong == 0);
        d.destroy_image(wide);
      }
    }
    {
      g::ImageDesc td;
      td.extent = {8, 8};
      td.format = g::Format::Bc1Unorm;
      td.usage = g::kImageSampled;
      td.kind = g::TextureKind::TextureCube;
      g::IImage* bc = d.create_image(td);
      CHECK(bc != nullptr);
      if (bc) {
        std::vector<uint8_t> blocks(g::compressed_image_bytes(g::Format::Bc1Unorm, 8, 8));
        for (size_t i = 0; i < blocks.size(); ++i) blocks[i] = uint8_t(i * 7 + 1);
        const ConstByteView view(blocks.data(), blocks.size());
        for (uint32_t z = 0; z < 6; ++z) CHECK(bc->write_compressed(0, z, view));
        CHECK(!bc->write_compressed(0, 6, view));
        // Face 5's first row of blocks where the layout puts it (rows of the slice are rows of blocks: 4 texel rows each).
        const bool three_d = gen != GenIndex::Ironlake;
        // Texel rows between faces: h(0) in the 3D layout; QPitch h(0) + h(1) + 22 = 34 rounded up to the 4-row block, 36, in the 2D one.
        const uint32_t qpitch = three_d ? 8 : (8 + 4 + 22 + 3) & ~3u;
        const uint32_t pitch = 2 * 8;   // two blocks of 8 bytes a row of blocks
        CHECK(m.memory.r32(d.gpu_address(bc) + (5 * qpitch / 4) * pitch) == (uint32_t(blocks[0]) | uint32_t(blocks[1]) << 8 | uint32_t(blocks[2]) << 16 | uint32_t(blocks[3]) << 24));
        d.destroy_image(bc);
      }
    }
    // What the device does not make.
    auto refused = [&](g::TextureKind kind, uint32_t w, uint32_t h, uint32_t layers, uint32_t levels, uint32_t usage) {
      g::ImageDesc td;
      td.extent = {w, h};
      td.format = g::Format::B8G8R8A8Unorm;
      td.usage = usage;
      td.kind = kind;
      td.layers = layers;
      td.mip_levels = levels;
      g::IImage* image = d.create_image(td);
      CHECK(image == nullptr);
      if (image) d.destroy_image(image);
    };
    refused(g::TextureKind::Texture3D, 8, 8, 4, 2, g::kImageSampled);                               // levels (kFeature2MipmappedLayers)
    refused(g::TextureKind::Texture2DArray, 8, 8, 4, 1, g::kImageSampled | g::kImageColorAttachment);   // kFeature2LayeredTargets
    refused(g::TextureKind::TextureCube, 8, 4, 1, 1, g::kImageSampled);                              // faces are square
    refused(g::TextureKind::Texture2DArray, 8, 8, 0, 1, g::kImageSampled);
    refused(g::TextureKind::Texture2DArray, 8, 8, g::kMaxTextureLayers + 1, 1, g::kImageSampled);
    refused(g::TextureKind::Texture3D, kGdMax3dDimension * 2, 8, 2, 1, g::kImageSampled);            // 9.3: 2048 per side
    refused(g::TextureKind::Texture2D, 8, 8, 2, 1, g::kImageSampled);
    refused(g::TextureKind::TextureCubeArray, 8, 8, 12, 1, g::kImageSampled);
    refused(g::TextureKind::Texture2DMS, 8, 8, 1, 1, g::kImageSampled);
    // 1D targets: no image kind for them.
    g::ShaderModuleDesc md;
    md.stage = g::ShaderStage::Fragment;
    md.tgsi = fragment("1D");
    CHECK(d.create_shader_module(md) == nullptr);
    d.destroy_pipeline(p2d);
    d.destroy_command_buffer(cb);
  }
}

// Several colour targets (kFeatureMultipleTargets, 11.11, 11.12): a pass of three images (B8G8R8A8, R8G8B8A8, B8G8R8A8) cleared together,
// a fragment shader writing a different colour to each through binding table entries 0 to 2, FS_COLOR0_WRITES_ALL_CBUFS, a pipeline of
// fewer targets than the pass, the write mask and blending on every target, the binding table, and the refusals.
void test_multiple_targets() {
  const char* kMrt =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL CONST[0]\n"
      "MOV OUT[0], IN[0]\nMOV OUT[1], IN[0].zyxw\nMOV OUT[2], CONST[0]\nEND\n";
  const char* kBroadcast =
      "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nMOV OUT[0], IN[0]\nEND\n";
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    g::IImage* c0 = color_image(d);
    g::IImage* c1 = color_image(d, g::Format::R8G8B8A8Unorm, g::kImageColorAttachment | g::kImageSampled);
    g::IImage* c2 = color_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* mrt_fs = module(d, g::ShaderStage::Fragment, kMrt);
    g::IShaderModule* all_fs = module(d, g::ShaderStage::Fragment, kBroadcast);
    CHECK(c0 && c1 && c2 && vs && mrt_fs && all_fs);
    g::GraphicsPipelineDesc pd = pipeline_desc(vs, mrt_fs);
    pd.color_target_count = 3;
    pd.blend.custom = true;
    pd.blend.write_mask = 0x7;   // alpha kept on every target
    g::IPipeline* mrt = d.create_graphics_pipeline(pd);
    pd = pipeline_desc(vs, all_fs);
    pd.color_target_count = 3;
    g::IPipeline* all = d.create_graphics_pipeline(pd);
    pd.color_target_count = 2;
    pd.alpha_blend = true;
    g::IPipeline* two_blended = d.create_graphics_pipeline(pd);
    CHECK(mrt && all && two_blended);
    const std::vector<Vertex> v = {{{-1, -1, 0.5f, 1}, {1, 0, 0, 0.5f}}, {{1, -1, 0.5f, 1}, {1, 0, 0, 0.5f}}, {{1, 1, 0.5f, 1}, {1, 0, 0, 0.5f}},
                                   {{-1, -1, 0.5f, 1}, {1, 0, 0, 0.5f}}, {{1, 1, 0.5f, 1}, {1, 0, 0, 0.5f}}, {{-1, 1, 0.5f, 1}, {1, 0, 0, 0.5f}}};
    g::IBuffer* vb = vertex_buffer(d, v);
    g::RenderPassBegin rp = pass(c0, nullptr, {0.25f, 0.5f, 0.75f, 1});
    rp.color_target_count = 3;
    rp.extra_colors[0] = c1;
    rp.extra_colors[1] = c2;
    g::ICommandBuffer* cb = d.create_command_buffer();
    auto run = [&](const char* what) {
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] targets %s: %s at %s\n", id, what, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
    };
    // The clear reaches every target.
    cb->begin();
    cb->begin_render_pass(rp);
    cb->end_render_pass();
    run("clear");
    const uint32_t cleared = argb(0.25f, 0.5f, 0.75f, 1);
    for (g::IImage* t : {c0, c1, c2}) {
      uint32_t bad = 0;
      for (uint32_t p : m.pixels(t)) bad += !close_pixel(p, cleared, 1);
      CHECK(bad == 0);
    }
    // One colour per target: the vertex colour, its blue-green-red swizzle, the constant; alpha not written.
    const float k[4] = {0, 1, 0, 0};
    g::RenderPassBegin keep = rp;
    keep.clear_color = false;
    cb->begin();
    cb->begin_render_pass(keep);
    cb->bind_pipeline(mrt);
    cb->bind_vertex_buffer(vb);
    cb->push_constants(k, sizeof(k));
    cb->draw(6);
    cb->end_render_pass();
    run("three colours");
    CHECK(m.pixels(c0)[17 * kW + 40] == 0xFFFF0000u && m.pixels(c1)[17 * kW + 40] == 0xFF0000FFu && m.pixels(c2)[17 * kW + 40] == 0xFF00FF00u);
    // The binding table of that draw: entries 0, 1 and 2 are the three images' surface states.
    {
      const uint32_t table = d.last_placement().binding_table;
      for (uint32_t t = 0; t < 3; ++t) {
        const uint32_t surface = d.heap_base() + (m.memory.r32(table + 4 * t) & ~31u);
        CHECK(m.memory.r32(surface + 4) == d.gpu_address(t == 0 ? c0 : t == 1 ? c1 : c2));
      }
    }
    // COLOR[0] to every target.
    cb->begin();
    cb->begin_render_pass(keep);
    cb->bind_pipeline(all);
    cb->bind_vertex_buffer(vb);
    cb->draw(6);
    cb->end_render_pass();
    run("broadcast");
    for (g::IImage* t : {c0, c1, c2}) CHECK(close_pixel(m.pixels(t)[5 * kW + 50], argb(1, 0, 0, 0.5f), 1));
    // Two blended targets of a three-target pass: target 2 is not written.
    cb->begin();
    cb->begin_render_pass(rp);
    cb->bind_pipeline(two_blended);
    cb->bind_vertex_buffer(vb);
    cb->draw(6);
    cb->end_render_pass();
    run("two of three");
    // (0.25, 0.5, 0.75, 1) under (1, 0, 0, 0.5) at alpha 0.5: (0.625, 0.25, 0.375, 0.75)
    const uint32_t blended = argb(0.625f, 0.25f, 0.375f, 0.75f);
    CHECK(close_pixel(m.pixels(c0)[30 * kW + 30], blended, 1) && close_pixel(m.pixels(c1)[30 * kW + 30], blended, 1) &&
          close_pixel(m.pixels(c2)[30 * kW + 30], cleared, 1));
    // Refusals: the pipeline wants more targets than the pass has; passes with a missing, repeated, depth or differently sized target,
    // or more than eight; an attached target bound as a texture.
    auto refused = [&](const char* what, GdFailure expect, auto&& record) {
      cb->begin();
      record();
      const bool ok = d.submit(cb);
      if (ok || d.failure() != expect) printf("  [%04x] targets refusal '%s': %s\n", id, what, ok ? "accepted" : gd_failure_name(d.failure()));
      CHECK(!ok && d.failure() == expect);
    };
    refused("pipeline of three on one target", GdFailure::BadDraw, [&] {
      cb->begin_render_pass(pass(c0, nullptr));
      cb->bind_pipeline(mrt);
      cb->bind_vertex_buffer(vb);
      cb->draw(6);
      cb->end_render_pass();
    });
    g::RenderPassBegin bad = rp;
    bad.extra_colors[1] = nullptr;
    refused("a gap", GdFailure::BadPass, [&] { cb->begin_render_pass(bad); cb->end_render_pass(); });
    bad = rp;
    bad.extra_colors[1] = c1;
    refused("a repeated target", GdFailure::BadPass, [&] { cb->begin_render_pass(bad); cb->end_render_pass(); });
    bad.extra_colors[1] = c0;
    refused("target 0 again", GdFailure::BadPass, [&] { cb->begin_render_pass(bad); cb->end_render_pass(); });
    g::IImage* z = depth_image(d);
    bad.extra_colors[1] = z;
    refused("a depth image as colour", GdFailure::BadPass, [&] { cb->begin_render_pass(bad); cb->end_render_pass(); });
    g::ImageDesc small;
    small.extent = {32, 32};
    g::IImage* half = d.create_image(small);
    bad.extra_colors[1] = half;
    refused("another size", GdFailure::BadPass, [&] { cb->begin_render_pass(bad); cb->end_render_pass(); });
    bad = rp;
    bad.color_target_count = 9;
    refused("nine targets", GdFailure::BadPass, [&] { cb->begin_render_pass(bad); cb->end_render_pass(); });
    bad = rp;
    bad.color = nullptr;
    bad.depth = z;
    refused("targets after no target 0", GdFailure::BadPass, [&] { cb->begin_render_pass(bad); cb->end_render_pass(); });
    refused("an attached target sampled", GdFailure::BadPass, [&] {
      cb->begin_render_pass(rp);
      cb->bind_texture(0, c1, g::SamplerDesc{});
      cb->end_render_pass();
    });
    d.destroy_image(half);
    d.destroy_image(z);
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
  const uint32_t base = d.programs_cached();   // the four clear programs (colour, depth, stencil, depth and stencil)
  CHECK(base == 4);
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
  // Without and with a depth image: the plain programs, one per class for the test and one per class for the test inside an occlusion query.
  g::IPipeline* c = d.create_graphics_pipeline(pd);
  CHECK(c && d.programs_cached() == base + 9);
  pd.fragment_shader = fs2;
  g::IPipeline* e = d.create_graphics_pipeline(pd);
  CHECK(e && d.programs_cached() == base + 18);
  d.destroy_pipeline(a);
  CHECK(d.programs_cached() == base + 18);
  d.destroy_pipeline(b);
  d.destroy_pipeline(c);
  CHECK(d.programs_cached() == base + 9);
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
    // kFeature2SamplerState and kFeature2SeparateFilters: sampler 0 minifies linearly with up to 8 lookups (anisotropic, ratio code
    // (8 - 2) / 2 = 3), magnifies nearest, and has a border colour of its own; sampler 1 is nearest with an anisotropy that does not
    // apply (the interface's anisotropy goes with a linear filter) and a ratio of 5 that rounds down to 4:1 where it would.
    for (int round = 0; round < 3; ++round) {
      g::SamplerDesc a0 = s0, a1 = s1;
      a0.separate_mag = true;
      a0.mag_filter = g::Filter::Nearest;
      a0.max_anisotropy = round == 2 ? 16 : 8;
      a0.custom_border = true;
      a0.border_rgba[0] = 0.25f, a0.border_rgba[1] = 0.5f, a0.border_rgba[2] = 0.75f, a0.border_rgba[3] = 0.125f;
      a1.max_anisotropy = 5;
      if (round == 1) {   // the other way round: nearest minification, linear (anisotropic) magnification
        a0.filter = g::Filter::Nearest;
        a0.mag_filter = g::Filter::Linear;
        a1.filter = g::Filter::Linear;
      }
      cb->begin();
      cb->begin_render_pass(pass(target, nullptr));
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer(vb);
      cb->bind_texture(0, tex, a0);
      cb->bind_texture(1, drawn, a1);
      cb->draw(3);
      cb->end_render_pass();
      CHECK(d.submit(cb) && m.model_failures == 0);
      const IntelGen4DrawBuilder::Placement& ap = d.last_placement();
      std::vector<uint32_t> aw(8);
      for (uint32_t k = 0; k < 8; ++k) aw[k] = m.memory.r32(ap.samplers + 4 * k);
      const ArrayView<const uint32_t> a0v(aw.data(), 4), a1v(aw.data() + 4, 4);
      constexpr uint32_t kMapNearest = 0, kMapAnisotropic = 2;   // MAPFILTER (11.13)
      if (round != 1) {
        CHECK(unpack(a0v, gen, ss::kMinModeFilter) == kMapAnisotropic && unpack(a0v, gen, ss::kMagModeFilter) == kMapNearest);
        CHECK(unpack(a0v, gen, ss::kMaximumAnisotropy) == (round == 2 ? 7u : 3u));
        CHECK(unpack(a1v, gen, ss::kMinModeFilter) == kMapNearest && unpack(a1v, gen, ss::kMagModeFilter) == kMapNearest &&
              unpack(a1v, gen, ss::kMaximumAnisotropy) == 0);
      } else {
        CHECK(unpack(a0v, gen, ss::kMinModeFilter) == kMapNearest && unpack(a0v, gen, ss::kMagModeFilter) == kMapAnisotropic &&
              unpack(a0v, gen, ss::kMaximumAnisotropy) == 3);
        CHECK(unpack(a1v, gen, ss::kMinModeFilter) == kMapAnisotropic && unpack(a1v, gen, ss::kMagModeFilter) == kMapAnisotropic &&
              unpack(a1v, gen, ss::kMaximumAnisotropy) == 1);   // 5 -> 4:1
      }
      // The rounding enables follow each filter (11.13).
      CHECK(unpack(a0v, gen, ss::kUAddressMinFilterRoundingEnable) == (round != 1 ? 1u : 0u) &&
            unpack(a0v, gen, ss::kUAddressMagFilterRoundingEnable) == (round == 1 ? 1u : 0u));
      // The custom border colour as floats in SAMPLER_BORDER_COLOR_STATE (dwords 0-3 on 965/G4X, 1-4 on Ironlake beside the other
      // representations, whose UNORM8 form is dword 0).
      const uint32_t border = uint32_t(unpack(a0v, gen, ss::kBorderColorPointer)) << 5;   // (general state base 0)
      const uint32_t f0 = gen == GenIndex::Ironlake ? 1u : 0u;
      CHECK(fr::bf(m.memory.r32(border + 4 * f0)) == 0.25f && fr::bf(m.memory.r32(border + 4 * (f0 + 1))) == 0.5f &&
            fr::bf(m.memory.r32(border + 4 * (f0 + 2))) == 0.75f && fr::bf(m.memory.r32(border + 4 * (f0 + 3))) == 0.125f);
      if (gen == GenIndex::Ironlake) CHECK(m.memory.r32(border) == 0x20BF8040u);   // (A 32, B 191, G 128, R 64)
    }
    // A ratio past kMaxAnisotropy is refused.
    {
      g::SamplerDesc over = s0;
      over.max_anisotropy = g::kMaxAnisotropy + 1;
      cb->begin();
      cb->begin_render_pass(pass(target, nullptr));
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer(vb);
      cb->bind_texture(0, tex, over);
      cb->bind_texture(1, drawn, s1);
      cb->draw(3);
      cb->end_render_pass();
      CHECK(!d.submit(cb) && d.failure() == GdFailure::TextureRefused);
    }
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
    // Back-face culling with clockwise front faces: cull mode 3 (back), front winding 0 (CW). The triangle winds clockwise on the target
    // (+Y down), so it is drawn; the same vertices in the other order are culled by the setup stage.
    const std::vector<Vertex> both = {v[0], v[1], v[2], v[0], v[2], v[1]};
    g::IBuffer* vb2 = vertex_buffer(d, both);
    const uint32_t culled_before = m.stats.culled;
    cb->begin();
    cb->begin_render_pass(pass(c, z, {0, 0, 0, 1}, 0.0f));   // (the pipeline tests GreaterEqual)
    cb->bind_pipeline(culled);
    cb->bind_vertex_buffer(vb2);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(d.submit(cb));
    CHECK(m.model_failures == 0 && m.stats.culled == culled_before && m.pixels(c)[8 * kW + 56] == 0xFFFFFFFFu);
    s = words(d.last_placement().sf, 8);
    v8 = ArrayView<const uint32_t>(s.data(), 8);
    CHECK(unpack(v8, gen, sf::kCullMode) == 3 && unpack(v8, gen, sf::kFrontWinding) == 0);
    cb->begin();
    cb->begin_render_pass(pass(c, z, {0, 0, 0, 1}, 0.0f));   // (the pipeline tests GreaterEqual)
    cb->bind_pipeline(culled);
    cb->bind_vertex_buffer(vb2);
    cb->draw(3, 3);
    cb->end_render_pass();
    CHECK(d.submit(cb));
    CHECK(m.model_failures == 0 && m.stats.culled == culled_before + 1 && m.pixels(c)[8 * kW + 56] == 0xFF000000u);
    d.destroy_buffer(vb2);
    d.destroy_command_buffer(cb);
  }
}

// The rasterizer state (kFeature2RasterizerState) through the clip kernel and the colour calculator: wireframe triangles (edges only,
// culled by the kernel, the clip-made edges left out), the depth bias of triangles (constant, slope and clamp; lines unbiased; wireframe
// edges biased), drawing without depth clipping (the depth clamped to the viewport's range), a back-face stencil state (also for a
// back-facing wireframe triangle's edges), the clip state, the raster constants in the CURBE, the program cache and the refusals.
void test_rasterizer_state() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    const GenIndex gen = gen_index(m.board.group);
    g::IImage* c = color_image(d);
    g::IImage* z = depth_image(d);
    g::IImage* zs = stencil_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    CHECK(c && z && zs && vs && fs);
    constexpr uint32_t kRed = 0xFFFF0000u, kBlack = 0xFF000000u;
    // 0-2: clockwise on the target (window (16,16), (48,16), (32,48)); 3-5 the same counter-clockwise; 6-8 past the right edge; 9-11 a
    // sloped triangle; 12-14 one past the far plane; 15-16 a line; 17-19 clockwise on the left, 20-22 counter-clockwise on the right.
    const std::vector<Vertex> v = {
        {{-0.5f, -0.5f, 0.3f, 1}, {1, 0, 0, 1}}, {{0.5f, -0.5f, 0.3f, 1}, {1, 0, 0, 1}}, {{0, 0.5f, 0.3f, 1}, {1, 0, 0, 1}},
        {{-0.5f, -0.5f, 0.3f, 1}, {1, 0, 0, 1}}, {{0, 0.5f, 0.3f, 1}, {1, 0, 0, 1}}, {{0.5f, -0.5f, 0.3f, 1}, {1, 0, 0, 1}},
        {{-0.5f, -0.5f, 0.3f, 1}, {1, 0, 0, 1}}, {{1.5f, -0.3f, 0.3f, 1}, {1, 0, 0, 1}}, {{0, 0.6f, 0.3f, 1}, {1, 0, 0, 1}},
        {{-0.5f, -0.5f, 0.2f, 1}, {1, 0, 0, 1}}, {{0.5f, -0.5f, 0.6f, 1}, {1, 0, 0, 1}}, {{0, 0.5f, 0.2f, 1}, {1, 0, 0, 1}},
        {{-0.5f, -0.5f, 0.5f, 1}, {1, 0, 0, 1}}, {{0.5f, -0.5f, 1.5f, 1}, {1, 0, 0, 1}}, {{0, 0.5f, 0.5f, 1}, {1, 0, 0, 1}},
        {{-0.8f, 0.8f, 0.4f, 1}, {1, 0, 0, 1}}, {{0.8f, 0.7f, 0.4f, 1}, {1, 0, 0, 1}},
        {{-0.9f, -0.5f, 0.5f, 1}, {1, 0, 0, 1}}, {{-0.1f, -0.5f, 0.5f, 1}, {1, 0, 0, 1}}, {{-0.5f, 0.5f, 0.5f, 1}, {1, 0, 0, 1}},
        {{0.1f, -0.5f, 0.5f, 1}, {1, 0, 0, 1}}, {{0.5f, 0.5f, 0.5f, 1}, {1, 0, 0, 1}}, {{0.9f, -0.5f, 0.5f, 1}, {1, 0, 0, 1}},
    };
    g::IBuffer* vb = vertex_buffer(d, v);
    g::ICommandBuffer* cb = d.create_command_buffer();
    CHECK(vb && cb);
    auto make = [&](g::GraphicsPipelineDesc pd) {
      g::IPipeline* p = d.create_graphics_pipeline(pd);
      if (!p) printf("  [%04x] raster pipeline: %s\n", id, d.last_message());
      return p;
    };
    auto draw = [&](g::IPipeline* p, g::IImage* depth, uint32_t count, uint32_t first, bool clear = true, uint8_t clear_stencil = 0,
                    g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList) {
      g::RenderPassBegin rp = pass(c, depth);
      rp.clear_stencil_value = clear_stencil;
      if (!clear) rp.clear_color = rp.clear_depth = rp.clear_stencil = false;
      cb->begin();
      cb->begin_render_pass(rp);
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer(vb);
      cb->set_primitive_topology(topology);
      cb->draw(count, first);
      cb->end_render_pass();
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] raster draw: %s at %s\n", id, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
      m.model_failures = 0;
    };
    auto red_count = [&]() {
      uint32_t n = 0;
      for (uint32_t p : m.pixels(c)) n += p == kRed;
      return n;
    };
    // The distance of pixel (x, y)'s centre from the segment a-b (window coordinates).
    auto segment_distance = [](float ax, float ay, float bx, float by, float px, float py) {
      const float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
      float t = len2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / len2 : 0;
      t = t < 0 ? 0 : (t > 1 ? 1 : t);
      const float ex = ax + t * dx - px, ey = ay + t * dy - py;
      return sqrtf(ex * ex + ey * ey);
    };
    // Every red pixel lies on an edge of the triangle `first` (within a pixel), and every edge has red pixels along it.
    auto check_outline = [&](uint32_t first, bool edges[3]) {
      float sx[3], sy[3];
      for (uint32_t k = 0; k < 3; ++k) to_window(v[first + k].pos[0], v[first + k].pos[1], &sx[k], &sy[k]);
      const std::vector<uint32_t> px = m.pixels(c);
      uint32_t off_edge = 0, on[3] = {};
      for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
          if (px[y * kW + x] != kRed) continue;
          bool near_any = false;
          for (uint32_t e = 0; e < 3; ++e) {
            const float dist = segment_distance(sx[e], sy[e], sx[(e + 1) % 3], sy[(e + 1) % 3], float(x) + 0.5f, float(y) + 0.5f);
            if (dist <= 1.0f && edges[e]) ++on[e];
            near_any = near_any || (dist <= 1.0f && edges[e]);
          }
          off_edge += !near_any;
        }
      CHECK(off_edge == 0);
      for (uint32_t e = 0; e < 3; ++e) CHECK(!edges[e] || on[e] >= 10);
      return off_edge;
    };

    // --- Wireframe: the outline only; filled it would be ~500 pixels.
    g::GraphicsPipelineDesc base = pipeline_desc(vs, fs);
    base.cull_mode = g::CullMode::None;
    g::GraphicsPipelineDesc wire_desc = base;
    wire_desc.fill_mode = g::FillMode::Wireframe;
    g::IPipeline* wire = make(wire_desc);
    g::IPipeline* solid = make(base);
    CHECK(wire && solid);
    const uint32_t before_wire = d.programs_cached();
    CHECK(before_wire > 0);
    draw(solid, nullptr, 3, 0);
    const uint32_t filled = red_count();
    draw(wire, nullptr, 3, 0);
    const uint32_t outline = red_count();
    bool all[3] = {true, true, true};
    check_outline(0, all);
    CHECK(filled > 400 && outline > 80 && outline < 140 && m.pixels(c)[32 * kW + 32] == kBlack);
    // The clip state: clip non-rejected (2), the raster constants after the six fixed planes (read length 6); the SF state from the
    // triangle program's (no cull: the kernel culls wireframe triangles).
    {
      const IntelGen4DrawBuilder::Placement& pl = d.last_placement();
      std::vector<uint32_t> w(11);
      for (uint32_t k = 0; k < 11; ++k) w[k] = m.memory.r32(pl.clip + 4 * k);
      const ArrayView<const uint32_t> cv(w.data(), w.size());
      namespace cl = state::ClipState;
      CHECK(unpack(cv, gen, cl::kClipMode) == 2 && unpack(cv, gen, cl::kConstantUrbEntryReadLength) == 6 &&
            unpack(cv, gen, cl::kConstantUrbEntryReadOffset) == pl.curbe_layout.read_offset(pl.curbe_layout.clip_start) &&
            unpack(cv, gen, cl::kViewportZCliptestEnable) == 1);
      const uint32_t raster = pl.curbe + pl.curbe_layout.clip_start * 64 + 3 * 32;
      CHECK(fr::bf(m.memory.r32(raster)) == 1.0f / 32 && fr::bf(m.memory.r32(raster + 4)) == 1.0f / 32 && fr::bf(m.memory.r32(raster + 8)) == 1.0f &&
            fr::bf(m.memory.r32(raster + 12)) == 0.0f && fr::bf(m.memory.r32(raster + 32)) == 1.0f);
    }
    // Culling in the kernel: the clockwise triangle is a back face for counter-clockwise front faces.
    wire_desc.cull_mode = g::CullMode::Back;
    g::IPipeline* wire_back = make(wire_desc);
    wire_desc.front_face = g::FrontFace::Clockwise;
    g::IPipeline* wire_back_cw = make(wire_desc);
    wire_desc.cull_mode = g::CullMode::Front;
    g::IPipeline* wire_front_cw = make(wire_desc);
    CHECK(wire_back && wire_back_cw && wire_front_cw);
    draw(wire_back, nullptr, 3, 0);
    CHECK(red_count() == 0);
    draw(wire_back, nullptr, 3, 3);
    CHECK(red_count() == outline);
    draw(wire_back_cw, nullptr, 3, 0);
    CHECK(red_count() == outline);
    draw(wire_front_cw, nullptr, 3, 0);
    CHECK(red_count() == 0);
    // A back face's edges go out as LINESTRIP_BF.
    const uint32_t back_before = m.stats.back_lines;
    draw(wire, nullptr, 3, 0);
    CHECK(m.stats.back_lines == back_before + 3);
    draw(wire, nullptr, 3, 3);
    CHECK(m.stats.back_lines == back_before + 3);
    // Clipped at the right edge: the edge along x = 1 is not drawn (the last column only where the triangle's own edges cross it).
    draw(wire, nullptr, 3, 6);
    {
      const std::vector<uint32_t> px = m.pixels(c);
      uint32_t last_column = 0;
      for (uint32_t y = 0; y < kH; ++y) last_column += px[y * kW + kW - 1] == kRed;
      CHECK(last_column <= 4 && red_count() > 60);
      check_outline(6, all);   // (edges 0-1 and 1-2 run past the target: their visible parts are drawn)
    }

    // --- Depth bias: depth Always and written, a triangle drawn without and with the bias; the difference is the interface's bias.
    g::GraphicsPipelineDesc zd = base;
    zd.depth_test = true;
    zd.depth_write = true;
    zd.depth_compare = g::CompareOp::Always;
    g::IPipeline* plain = make(zd);
    auto biased = [&](float constant, float slope, float clamp, uint8_t bits, g::FillMode fill = g::FillMode::Solid) {
      g::GraphicsPipelineDesc b = zd;
      b.depth_bias.constant = constant;
      b.depth_bias.slope = slope;
      b.depth_bias.clamp = clamp;
      b.depth_bias.unorm_bits = bits;
      b.fill_mode = fill;
      return make(b);
    };
    constexpr uint32_t kZPitch = kW * 4;
    auto depth_at = [&](uint32_t x, uint32_t y) { return m.depth(z, kZPitch, x, y); };
    // The window-space slope and largest depth of triangle `first`.
    auto slope_of = [&](uint32_t first, float* max_z) {
      float sx[3], sy[3], sz[3];
      for (uint32_t k = 0; k < 3; ++k) {
        to_window(v[first + k].pos[0], v[first + k].pos[1], &sx[k], &sy[k]);
        sz[k] = v[first + k].pos[2];
      }
      const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0]);
      const float dzdx = ((sz[1] - sz[0]) * (sy[2] - sy[0]) - (sz[2] - sz[0]) * (sy[1] - sy[0])) / area;
      const float dzdy = ((sz[2] - sz[0]) * (sx[1] - sx[0]) - (sz[1] - sz[0]) * (sx[2] - sx[0])) / area;
      *max_z = fmaxf(sz[0], fmaxf(sz[1], sz[2]));
      return fmaxf(fabsf(dzdx), fabsf(dzdy));
    };
    struct BiasCase {
      float constant, slope, clamp;
      uint8_t bits;
    };
    const BiasCase kCases[] = {{1000, 0, 0, 0}, {0, 2, 0, 0}, {500, 1.5f, 0, 0}, {100, 1, 0, 24}, {200, 4, 1e-3f, 0}, {-300, -1, -2e-3f, 16}};
    const uint32_t samples[3][2] = {{32, 24}, {28, 20}, {36, 30}};
    for (const BiasCase& bc : kCases) {
      g::IPipeline* bp = biased(bc.constant, bc.slope, bc.clamp, bc.bits);
      CHECK(bp != nullptr);
      if (!bp) continue;
      draw(plain, z, 3, 9);
      float before[3];
      for (uint32_t k = 0; k < 3; ++k) before[k] = depth_at(samples[k][0], samples[k][1]);
      draw(bp, z, 3, 9);
      float max_z = 0;
      const float slope = slope_of(9, &max_z);
      g::DepthBias b;
      b.constant = bc.constant;
      b.slope = bc.slope;
      b.clamp = bc.clamp;
      b.unorm_bits = bc.bits;
      const float want = g::depth_bias_value(b, slope, max_z);
      for (uint32_t k = 0; k < 3; ++k) {
        const float got = depth_at(samples[k][0], samples[k][1]) - before[k];
        if (fabsf(got - want) > 2e-6f + 1e-3f * fabsf(want)) {
          printf("  [%04x] bias %g %g %g/%u at %u,%u: %.9g, expected %.9g\n", id, bc.constant, bc.slope, bc.clamp, bc.bits, samples[k][0], samples[k][1], got, want);
          ++g_failed;
        }
      }
      d.destroy_pipeline(bp);
    }
    // Lines are not biased; a wireframe triangle's edges are.
    g::IPipeline* line_bias = biased(500, 1.5f, 0, 0);
    g::IPipeline* wire_bias = biased(500, 1.5f, 0, 0, g::FillMode::Wireframe);
    zd.fill_mode = g::FillMode::Wireframe;
    g::IPipeline* wire_plain = make(zd);
    zd.fill_mode = g::FillMode::Solid;
    CHECK(line_bias && wire_bias && wire_plain);
    draw(plain, z, 2, 15, true, 0, g::PrimitiveTopology::LineList);
    uint32_t line_y = kH;
    for (uint32_t y = 0; y < kH && line_y == kH; ++y)
      if (m.pixels(c)[y * kW + 32] == kRed) line_y = y;
    CHECK(line_y < kH);
    const float line_z = depth_at(32, line_y < kH ? line_y : 0);
    draw(line_bias, z, 2, 15, true, 0, g::PrimitiveTopology::LineList);
    CHECK(fabsf(line_z - 0.4f) < 1e-6f && depth_at(32, line_y < kH ? line_y : 0) == line_z);
    draw(wire_plain, z, 3, 9);
    float max_z = 0;
    const float slope = slope_of(9, &max_z);
    g::DepthBias wb;
    wb.constant = 500;
    wb.slope = 1.5f;
    const float want_wire = g::depth_bias_value(wb, slope, max_z);
    std::vector<float> edge_before(kW * kH, 2.0f);
    for (uint32_t y = 0; y < kH; ++y)
      for (uint32_t x = 0; x < kW; ++x)
        if (m.pixels(c)[y * kW + x] == kRed) edge_before[y * kW + x] = depth_at(x, y);
    draw(wire_bias, z, 3, 9);
    uint32_t edge_pixels = 0, edge_wrong = 0;
    const std::vector<uint32_t> px = m.pixels(c);
    for (uint32_t i = 0; i < kW * kH; ++i) {
      if (edge_before[i] > 1.5f || px[i] != kRed) continue;
      ++edge_pixels;
      edge_wrong += fabsf(depth_at(i % kW, i / kW) - edge_before[i] - want_wire) > 2e-6f + 1e-3f * want_wire;
    }
    CHECK(edge_pixels > 60 && edge_wrong == 0);

    // --- Without depth clipping: the triangle reaching past the far plane is drawn whole, its depth clamped to 1.
    g::GraphicsPipelineDesc nc = zd;
    nc.depth_clip = false;
    g::IPipeline* unclipped = make(nc);
    CHECK(unclipped != nullptr);
    draw(plain, z, 3, 12);
    const uint32_t clipped_count = red_count();
    CHECK(m.pixels(c)[17 * kW + 45] == kBlack);   // near the vertex at z 1.5: clipped away
    draw(unclipped, z, 3, 12);
    CHECK(m.pixels(c)[17 * kW + 45] == kRed && red_count() > clipped_count && depth_at(45, 17) == 1.0f && fabsf(depth_at(20, 18) - 0.6f) < 0.03f);
    {
      std::vector<uint32_t> w(11);
      for (uint32_t k = 0; k < 11; ++k) w[k] = m.memory.r32(d.last_placement().clip + 4 * k);
      const ArrayView<const uint32_t> cv(w.data(), w.size());
      CHECK(unpack(cv, gen, state::ClipState::kViewportZCliptestEnable) == 0 && unpack(cv, gen, state::ClipState::kClipMode) == 0);
    }

    // --- A back-face stencil state: REPLACE 1 on front faces, 2 on back faces; the clockwise triangle on the left is the back face.
    g::GraphicsPipelineDesc st = base;
    st.stencil.enable = true;
    st.stencil.compare = g::CompareOp::Always;
    st.stencil.pass_op = g::StencilOp::Replace;
    st.stencil.reference = 1;
    st.separate_back_stencil = true;
    st.back_stencil = st.stencil;
    st.back_stencil.reference = 2;
    st.back_stencil.write_mask = 0x0F;
    g::IPipeline* two = make(st);
    st.fill_mode = g::FillMode::Wireframe;
    g::IPipeline* two_wire = make(st);
    CHECK(two && two_wire);
    constexpr uint32_t kSPitch = kW * 8;
    draw(two, zs, 6, 17, true, 0xF0);
    CHECK(m.stencil(zs, kSPitch, 16, 24) == 0xF2 && m.stencil(zs, kSPitch, 48, 24) == 1 && m.stencil(zs, kSPitch, 32, 60) == 0xF0);
    {
      std::vector<uint32_t> w(8);
      for (uint32_t k = 0; k < 8; ++k) w[k] = m.memory.r32(d.last_placement().cc + 4 * k);
      const ArrayView<const uint32_t> cv(w.data(), w.size());
      namespace cs = state::ColorCalcState;
      CHECK(unpack(cv, gen, cs::kDoubleSidedStencilEnable) == 1 && unpack(cv, gen, cs::kBackfaceStencilReferenceValue) == 2 &&
            unpack(cv, gen, cs::kBackfaceStencilWriteMask) == 0x0F && unpack(cv, gen, cs::kBackfaceStencilPassDepthPassOp) == enums::StencilOperation3d::kReplace &&
            unpack(cv, gen, cs::kStencilReferenceValue) == 1);
    }
    // The wireframe edges take their triangle's face: 2 along the left (back-facing) triangle's base, 1 along the right one's.
    draw(two_wire, zs, 6, 17, true, 0);
    {
      const std::vector<uint32_t> spx = m.pixels(c);
      uint32_t back_edge = 0, front_edge = 0, wrong = 0;
      for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
          if (spx[y * kW + x] != kRed) continue;
          const uint32_t sv = m.stencil(zs, kSPitch, x, y);
          if (x < 31) back_edge += sv == 2, wrong += sv != 2;
          else if (x > 33) front_edge += sv == 1, wrong += sv != 1;
        }
      CHECK(back_edge > 30 && front_edge > 30 && wrong == 0 && m.stencil(zs, kSPitch, 16, 24) == 0);
    }

    // --- The program cache: the bias's values are the draw's (pipelines of other values share the programs); wireframe, the bias being
    // on and depth clipping make programs of their own.
    const uint32_t cached = d.programs_cached();
    g::IPipeline* again = biased(7, 3, 0, 0);
    g::IPipeline* again2 = biased(9, -1, 0.5f, 24);
    CHECK(again && again2 && d.programs_cached() == cached);   // (line_bias has the same programs)
    nc.depth_bias.constant = 1;
    g::IPipeline* unclipped_bias = make(nc);
    CHECK(unclipped_bias && d.programs_cached() > cached);
    d.destroy_pipeline(unclipped_bias);
    d.destroy_pipeline(again);
    d.destroy_pipeline(again2);
    // Point fill (kFeature3PolygonModes) is refused.
    g::GraphicsPipelineDesc pf = base;
    pf.fill_mode = g::FillMode::Point;
    CHECK(d.create_graphics_pipeline(pf) == nullptr);
    for (g::IPipeline* p : {wire, solid, wire_back, wire_back_cw, wire_front_cw, plain, line_bias, wire_bias, wire_plain, unclipped, two, two_wire})
      d.destroy_pipeline(p);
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

// Instancing and the system values (11.5): per-instance buffers with step rates 1, 2 and 0 from a first instance, INSTANCEID from 0 and
// VERTEXID with the first vertex or the base vertex added, an indexed instanced draw, a kernel reading only VERTEXID declared before its
// attribute (element order), the identity buffer growing in the middle of a batch, and the refusals.
const char* kVertexInstanced =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3], INSTANCEID\nDCL IN[4], VERTEXID\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
    "DCL TEMP[0]\nIMM[0] FLT32 {0.25, 0.0625, 0.0, 1.0}\n"
    "ADD OUT[0], IN[0], IN[1]\nU2F TEMP[0].x, IN[3].xxxx\nU2F TEMP[0].y, IN[4].xxxx\nMUL OUT[1].xy, TEMP[0], IMM[0]\n"
    "MOV OUT[1].z, IN[2].xxxx\nMOV OUT[1].w, IMM[0].wwww\nEND\n";
const char* kVertexIdPoints =
    "VERT\nDCL IN[0], VERTEXID\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
    "U2F TEMP[0], IN[0].xxxx\nMAD OUT[0], TEMP[0], CONST[1], CONST[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* kVertexInstanceOnly =
    "VERT\nDCL IN[0]\nDCL IN[1], INSTANCEID\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0]\nIMM[0] FLT32 {0.5, 0.0, 0.0, 1.0}\n"
    "U2F TEMP[0].x, IN[1].xxxx\nMUL TEMP[0].x, TEMP[0], IMM[0]\nADD OUT[0], IN[0], TEMP[0].xyyy\nMOV OUT[1], IMM[0].wyyw\nEND\n";

void test_instancing() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    CHECK((d.info().features & g::kFeatureInstancing) != 0);
    g::IImage* c = color_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertexInstanced);
    g::IShaderModule* flat = module(d, g::ShaderStage::Fragment, kFragmentFlat);
    CHECK(vs && flat);
    // Slot 0: positions (per vertex, 16 bytes); slot 1: per-instance offsets (step rate 1) and, at offset 16, a blue value read with step
    // rate 2 by a second attribute of the same slot (a hardware buffer of its own); slot 2: one value every instance reads (step rate 0).
    g::GraphicsPipelineDesc pd;
    pd.vertex_shader = vs;
    pd.fragment_shader = flat;
    pd.vertex_stride = 16;
    pd.slot_strides[1] = 32;
    pd.slot_strides[2] = 16;
    pd.attributes[0] = {0, g::VertexFormat::Float4, 0};
    pd.attributes[1] = {1, g::VertexFormat::Float4, 0, true, 1, 1};
    pd.attributes[2] = {2, g::VertexFormat::Float1, 16, true, 1, 2};
    pd.attribute_count = 3;
    pd.varying_count = 1;
    pd.cull_mode = g::CullMode::None;
    g::IPipeline* p = d.create_graphics_pipeline(pd);
    if (!p) printf("  [%04x] instanced pipeline: %s\n", id, d.last_message());
    CHECK(p != nullptr);
    pd.attributes[2] = {2, g::VertexFormat::Float1, 0, true, 2, 0};
    g::IPipeline* constant = d.create_graphics_pipeline(pd);
    CHECK(constant != nullptr);
    if (!p || !constant) continue;
    // Six vertices: 0-2 junk, 3-5 a small triangle at the left (clip x -0.9 .. -0.7), drawn with first vertex 3.
    const float pos[6][4] = {{0, 0, 0.5f, 1}, {0, 0, 0.5f, 1}, {0, 0, 0.5f, 1}, {-0.9f, -0.2f, 0.5f, 1}, {-0.7f, -0.2f, 0.5f, 1}, {-0.8f, 0.2f, 0.5f, 1}};
    g::IBuffer* vb = d.create_buffer(sizeof(pos), g::kBufferVertex);
    memcpy(vb->map().data(), pos, sizeof(pos));
    // Instance elements 0..4: offset 0.5 * e in x, blue 0.2 * e (step rate 2 reads element first + n / 2).
    float inst[5][8] = {};
    for (uint32_t e = 0; e < 5; ++e) {
      inst[e][0] = 0.5f * float(e);
      inst[e][4] = 0.2f * float(e);
    }
    g::IBuffer* ib1 = d.create_buffer(sizeof(inst), g::kBufferVertex);
    memcpy(ib1->map().data(), inst, sizeof(inst));
    const float konst[2][4] = {{0.9f, 0, 0, 0}, {0.6f, 0, 0, 0}};
    g::IBuffer* ib2 = d.create_buffer(sizeof(konst), g::kBufferVertex);
    memcpy(ib2->map().data(), konst, sizeof(konst));
    g::ICommandBuffer* cb = d.create_command_buffer();
    // Window x of instance n's triangle centre: clip -0.8 + 0.5 * (first + n).
    auto centre = [&](uint32_t element) { return uint32_t(((-0.8f + 0.5f * float(element)) + 1) * kW / 2); };
    const uint32_t cy = uint32_t((0.0f + 1) * kH / 2);
    for (int indexed = 0; indexed < 2; ++indexed) {
      cb->begin();
      cb->begin_render_pass(pass(c, nullptr, {0, 0, 0, 1}));
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer_slot(0, vb);
      cb->bind_vertex_buffer_slot(1, ib1);
      cb->bind_vertex_buffer_slot(2, ib2);
      g::IBuffer* indices = nullptr;
      if (indexed) {
        // Indices 2, 0, 1 with base vertex 3: vertices 5, 3, 4 (the same triangle, the provoking first vertex is vertex 5).
        indices = d.create_buffer(6, g::kBufferIndex);
        const uint16_t idx[3] = {2, 0, 1};
        memcpy(indices->map().data(), idx, sizeof(idx));
        cb->bind_index_buffer(indices, g::IndexType::Uint16);
        cb->draw_indexed(3, 0, 3, 3, 1);
      } else {
        cb->draw(3, 3, 3, 1);
      }
      cb->end_render_pass();
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] instanced %d: %s at %s\n", id, indexed, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0);
      const std::vector<uint32_t> px = m.pixels(c);
      const float vid = indexed ? 5.0f : 3.0f;   // the first vertex's VERTEXID: the index plus the base vertex, or first + 0
      for (uint32_t n = 0; n < 3; ++n) {
        const uint32_t want = argb(0.25f * float(n), 0.0625f * vid, 0.2f * float(1 + n / 2), 1);
        const uint32_t got = px[cy * kW + centre(1 + n)];
        if (!close_pixel(got, want, 1)) printf("  [%04x] instance %u: %08x want %08x\n", id, n, got, want);
        CHECK(close_pixel(got, want, 1));
      }
      CHECK(px[cy * kW + centre(0)] == 0xFF000000u && px[cy * kW + centre(4)] == 0xFF000000u);   // elements 0 and 4 not drawn
      if (indices) d.destroy_buffer(indices);
    }
    // Step rate 0: every instance reads element first_instance (konst[1]: 0.6).
    cb->begin();
    cb->begin_render_pass(pass(c, nullptr, {0, 0, 0, 1}));
    cb->bind_pipeline(constant);
    cb->bind_vertex_buffer_slot(0, vb);
    cb->bind_vertex_buffer_slot(1, ib1);
    cb->bind_vertex_buffer_slot(2, ib2);
    cb->draw(3, 3, 2, 1);
    cb->end_render_pass();
    CHECK(d.submit(cb) && m.model_failures == 0);
    {
      const std::vector<uint32_t> px = m.pixels(c);
      CHECK(close_pixel(px[cy * kW + centre(1)], argb(0, 0.1875f, 0.6f, 1), 1) && close_pixel(px[cy * kW + centre(2)], argb(0.25f, 0.1875f, 0.6f, 1), 1));
    }
    // The 3DPRIMITIVE and buffers the device sent: instance count 2, start instance 0, the per-instance buffers stepping.
    {
      const std::vector<uint32_t>& b = m.last_batch;
      const GenIndex gen = gen_index(m.board.group);
      size_t last = b.size();
      for (size_t at : headers(b, gen))
        if ((b[at] & 0xFFFF0000u) == (cmd::Primitive3d::kHeader[gen_slot(gen)] & 0xFFFF0000u) && at + 6 <= b.size()) last = at;
      const bool found = last < b.size();
      if (found) {   // the draw's (the last: the clear's comes first)
        const ArrayView<const uint32_t> pr(&b[last], 6);
        CHECK(unpack(pr, gen, cmd::Primitive3d::kInstanceCount) == 2 && unpack(pr, gen, cmd::Primitive3d::kVertexCountPerInstance) == 3);
        if (gen != GenIndex::Gen4) CHECK(unpack(pr, gen, cmd::Primitive3d::kStartInstanceLocation) == 0);
      }
      CHECK(found);
    }
    // Refusals: a per-instance element past its buffer, VERTEXID past the identity buffer's limit, an index plus the base vertex below 0.
    auto refused = [&](GdFailure expect, auto&& record) {
      cb->begin();
      cb->begin_render_pass(pass(c, nullptr, {0, 0, 0, 1}));
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer_slot(0, vb);
      cb->bind_vertex_buffer_slot(1, ib1);
      cb->bind_vertex_buffer_slot(2, ib2);
      record();
      cb->end_render_pass();
      const uint32_t before = m.batches;
      const bool ok = d.submit(cb);
      CHECK(!ok && d.failure() == expect && m.batches == before);   // (nothing of the command buffer ran)
    };
    refused(GdFailure::BadDraw, [&] { cb->draw(3, 3, 5, 1); });          // instances 1..5 of a 5-element buffer
    refused(GdFailure::BadDraw, [&] { cb->draw(3, 3, 2, 4); });          // elements 4 and 5 (step rate 1) of 5
    refused(GdFailure::Unsupported, [&] { cb->draw(3, kGdMaxVertexIds, 1, 0); });
    g::IBuffer* negative = d.create_buffer(6, g::kBufferIndex);
    const uint16_t low[3] = {0, 1, 2};
    memcpy(negative->map().data(), low, sizeof(low));
    refused(GdFailure::BadDraw, [&] {
      cb->bind_index_buffer(negative, g::IndexType::Uint16);
      cb->draw_indexed(3, 0, -1);
    });
    d.destroy_buffer(negative);

    // A kernel that reads VERTEXID (declared first) and one attribute: points along a row, x from the vertex ID, drawn from first vertex
    // 5000 so that the identity buffer (4096 entries at first) grows in the middle of the batch, after a first draw from vertex 0.
    g::IShaderModule* pvs = module(d, g::ShaderStage::Vertex, kVertexIdPoints);
    g::IShaderModule* pfs = module(d, g::ShaderStage::Fragment, kFragment);
    g::GraphicsPipelineDesc qd;
    qd.vertex_shader = pvs;
    qd.fragment_shader = pfs;
    qd.vertex_stride = 16;
    qd.attributes[0] = {1, g::VertexFormat::Float4, 0};   // location 1 = IN[1], the kernel's element 0
    qd.attribute_count = 1;
    qd.varying_count = 1;
    g::IPipeline* points = d.create_graphics_pipeline(qd);
    if (!points) printf("  [%04x] points pipeline: %s\n", id, d.last_message());
    CHECK(points != nullptr);
    if (points) {
      std::vector<float> colours(5008 * 4, 0.0f);
      for (uint32_t k = 0; k < 4; ++k) {
        colours[k * 4 + 0] = 1;   // vertices 0..3 red
        colours[k * 4 + 3] = 1;
        colours[(5000 + k) * 4 + 1] = 1;   // vertices 5000..5003 green
        colours[(5000 + k) * 4 + 3] = 1;
      }
      g::IBuffer* cbuf = d.create_buffer(colours.size() * 4, g::kBufferVertex);
      memcpy(cbuf->map().data(), colours.data(), colours.size() * 4);
      // Row 10 for vertices 0..3 (x = -0.9 + 0.125 * id), row 40 for 5000..5003 (x = -0.9 + 0.125 * (id - 5000)).
      const float row0[8] = {-0.9f, (10.5f / kH) * 2 - 1, 0.5f, 1, 0.125f, 0, 0, 0};
      const float row1[8] = {-0.9f - 625.0f, (40.5f / kH) * 2 - 1, 0.5f, 1, 0.125f, 0, 0, 0};
      const uint32_t before = m.batches;
      cb->begin();
      cb->begin_render_pass(pass(c, nullptr, {0, 0, 0, 1}));
      cb->bind_pipeline(points);
      cb->bind_vertex_buffer(cbuf);
      cb->set_primitive_topology(g::PrimitiveTopology::PointList);
      cb->push_constants(row0, sizeof(row0));
      cb->draw(4, 0);
      cb->push_constants(row1, sizeof(row1));
      cb->draw(4, 5000);
      cb->end_render_pass();
      const bool ok = d.submit(cb);
      if (!ok) printf("  [%04x] vertex-id points: %s at %s\n", id, gd_failure_name(d.failure()), d.failed_step());
      CHECK(ok && m.model_failures == 0 && m.batches == before + 2);   // (the growth ran the first draw's batch)
      const std::vector<uint32_t> px = m.pixels(c);
      for (uint32_t k = 0; k < 4; ++k) {
        const uint32_t x = uint32_t((-0.9f + 0.125f * float(k) + 1) * kW / 2);
        CHECK(px[10 * kW + x] == 0xFFFF0000u && px[40 * kW + x] == 0xFF00FF00u);
      }
      d.destroy_buffer(cbuf);
      d.destroy_pipeline(points);
    }
    // INSTANCEID alone (the system buffer with pitch 0) and a second triangle per instance shifted by 0.5 * n.
    g::IShaderModule* ivs = module(d, g::ShaderStage::Vertex, kVertexInstanceOnly);
    g::GraphicsPipelineDesc id_only;
    id_only.vertex_shader = ivs;
    id_only.fragment_shader = flat;
    id_only.vertex_stride = 16;
    id_only.attributes[0] = {0, g::VertexFormat::Float4, 0};
    id_only.attribute_count = 1;
    id_only.varying_count = 1;
    id_only.cull_mode = g::CullMode::None;
    g::IPipeline* ip = d.create_graphics_pipeline(id_only);
    CHECK(ip != nullptr);
    if (ip) {
      cb->begin();
      cb->begin_render_pass(pass(c, nullptr, {0, 0, 0, 1}));
      cb->bind_pipeline(ip);
      cb->bind_vertex_buffer(vb);
      cb->draw(3, 3, 3);
      cb->end_render_pass();
      CHECK(d.submit(cb) && m.model_failures == 0);
      const std::vector<uint32_t> px = m.pixels(c);
      for (uint32_t n = 0; n < 3; ++n) CHECK(px[cy * kW + centre(n)] == 0xFFFF0000u);
      CHECK(px[cy * kW + centre(3)] == 0xFF000000u);
      d.destroy_pipeline(ip);
    }
    d.destroy_command_buffer(cb);
    d.destroy_buffer(vb);
    d.destroy_buffer(ib1);
    d.destroy_buffer(ib2);
    d.destroy_pipeline(p);
    d.destroy_pipeline(constant);
  }
}

// Queries (11.16): occlusion counts of nested and overlapping queries in and out of passes (a clear inside one does not count, depth-
// failed pixels do not), the predicate, the end without a slot, a batch spill inside a query, timestamps (G4X/Ironlake) with the upper
// dword's wrap carried, and the refusals.
void test_queries() {
  for (uint16_t id : kDevices) {
    Machine m(id);
    IntelGen4GraphicsDevice& d = *m.device;
    const bool timestamps = !is_gen4(m.board.group);
    CHECK((d.info().features & g::kFeatureOcclusionQueries) != 0);
    CHECK(((d.info().features & g::kFeatureTimestampQueries) != 0) == timestamps);
    g::IImage* c = color_image(d);
    g::IImage* z = depth_image(d);
    g::IShaderModule* vs = module(d, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(d, g::ShaderStage::Fragment, kFragment);
    g::IPipeline* p = d.create_graphics_pipeline(pipeline_desc(vs, fs));
    g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
    pd.depth_test = true;
    pd.depth_compare = g::CompareOp::Less;
    pd.depth_write = true;
    g::IPipeline* tested = d.create_graphics_pipeline(pd);
    CHECK(p && tested);
    // A full-screen pair of triangles (64 x 64 = 4096 pixels) at depth 0.5, and a left half (32 x 64 = 2048).
    const std::vector<Vertex> full = {{{-1, -1, 0.5f, 1}, {1, 0, 0, 1}}, {{1, -1, 0.5f, 1}, {1, 0, 0, 1}}, {{1, 1, 0.5f, 1}, {1, 0, 0, 1}},
                                      {{-1, -1, 0.5f, 1}, {1, 0, 0, 1}}, {{1, 1, 0.5f, 1}, {1, 0, 0, 1}}, {{-1, 1, 0.5f, 1}, {1, 0, 0, 1}}};
    const std::vector<Vertex> half = {{{-1, -1, 0.5f, 1}, {0, 1, 0, 1}}, {{0, -1, 0.5f, 1}, {0, 1, 0, 1}}, {{0, 1, 0.5f, 1}, {0, 1, 0, 1}},
                                      {{-1, -1, 0.5f, 1}, {0, 1, 0, 1}}, {{0, 1, 0.5f, 1}, {0, 1, 0, 1}}, {{-1, 1, 0.5f, 1}, {0, 1, 0, 1}}};
    g::IBuffer* fb = vertex_buffer(d, full);
    g::IBuffer* hb = vertex_buffer(d, half);
    g::ICommandBuffer* cb = d.create_command_buffer();
    m.depth_count = 1000;   // the counter is not reset: the results are differences
    cb->begin();
    cb->begin_query(0, g::QueryKind::Occlusion);   // outside a pass, around the clear and both draws
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(fb);
    cb->begin_query(1, g::QueryKind::Occlusion);
    cb->draw(6);
    cb->begin_query(2, g::QueryKind::OcclusionPredicate);
    cb->end_query(1);   // overlapping: 1 ends while 2 runs
    cb->bind_vertex_buffer(hb);
    cb->draw(6);
    cb->end_query(2);
    cb->begin_query(3, g::QueryKind::OcclusionPredicate);
    cb->end_occlusion_query();   // the last open one: 3, with nothing drawn
    cb->end_render_pass();
    cb->end_query(0);
    bool ok = d.submit(cb);
    if (!ok) printf("  [%04x] queries: %s at %s\n", id, gd_failure_name(d.failure()), d.failed_step());
    CHECK(ok && m.model_failures == 0);
    uint64_t v = 0;
    CHECK(cb->occlusion_result(0, &v) && v == 4096 + 2048);
    CHECK(cb->occlusion_result(1, &v) && v == 4096);
    CHECK(cb->query_value(2, 0, &v) && v == 1);
    CHECK(cb->query_value(3, 0, &v) && v == 0);
    CHECK(!cb->occlusion_result(4, &v));
    // With depth: the second full draw at the same depth fails Less everywhere; the pipeline's counting program is used.
    cb->begin();
    cb->begin_render_pass(pass(c, z, {0, 0, 0, 1}, 1.0f));
    cb->bind_pipeline(tested);
    cb->bind_vertex_buffer(fb);
    cb->begin_query(7, g::QueryKind::Occlusion);
    cb->draw(6);
    cb->draw(6);
    cb->end_query(7);
    cb->end_render_pass();
    ok = d.submit(cb);
    CHECK(ok && m.model_failures == 0);
    CHECK(cb->occlusion_result(7, &v) && v == 4096);
    // A batch spill inside a query: many draws, the count still covers all of them.
    {
      GdLimits small;
      small.batch_bytes = 4096;
      small.heap_bytes = 16384;
      Machine n(id, small);
      IntelGen4GraphicsDevice& e = *n.device;
      g::IImage* nc = color_image(e);
      g::IShaderModule* nvs = module(e, g::ShaderStage::Vertex, kVertex);
      g::IShaderModule* nfs = module(e, g::ShaderStage::Fragment, kFragment);
      g::IPipeline* np = e.create_graphics_pipeline(pipeline_desc(nvs, nfs));
      g::IBuffer* nb = vertex_buffer(e, half);
      g::ICommandBuffer* ncb = e.create_command_buffer();
      ncb->begin();
      ncb->begin_render_pass(pass(nc, nullptr));
      ncb->bind_pipeline(np);
      ncb->bind_vertex_buffer(nb);
      ncb->begin_query(5, g::QueryKind::Occlusion);
      for (uint32_t i = 0; i < 40; ++i) ncb->draw(6);
      ncb->end_query(5);
      ncb->end_render_pass();
      const uint32_t before = n.batches;
      CHECK(e.submit(ncb) && n.model_failures == 0 && n.batches > before + 1);
      CHECK(ncb->occlusion_result(5, &v) && v == 40u * 2048u);
      e.destroy_command_buffer(ncb);
    }
    // Timestamps: nanoseconds that go up, the frequency, no disjoint; on the 965 refused.
    cb->begin();
    cb->begin_query(10, g::QueryKind::TimestampDisjoint);
    cb->begin_query(11, g::QueryKind::TimestampFrequency);
    cb->begin_query(12, g::QueryKind::Timestamp);
    cb->end_query(12);
    cb->begin_query(13, g::QueryKind::Timestamp);
    cb->end_query(13);
    cb->end_query(11);
    cb->end_query(10);
    m.timestamp = (uint64_t{0xFFFFFFFAu} << 32);   // the upper dword wraps between the two (the model adds 3 at each)
    ok = d.submit(cb);
    if (timestamps) {
      CHECK(ok && m.model_failures == 0);
      const uint64_t tick = is_g4x(m.board.group) ? 1024 : 1000;
      uint64_t t0 = 0, t1 = 0, f = 0, dj = 1;
      CHECK(cb->query_value(12, 0, &t0) && cb->query_value(13, 0, &t1) && cb->query_value(11, 0, &f) && cb->query_value(10, 0, &dj));
      CHECK(t0 == 0xFFFFFFFDull * tick && t1 == 0x100000000ull * tick && f == 1000000000u && dj == 0);
      CHECK(t1 > t0);
    } else {
      CHECK(!ok && d.failure() == GdFailure::Unsupported);
    }
    // Refusals: a slot begun twice, an end of a slot not open, a query left open, an end with nothing open, a statistics query.
    auto refused = [&](GdFailure expect, auto&& record) {
      cb->begin();
      record();
      const bool r = d.submit(cb);
      if (r || d.failure() != expect) printf("  [%04x] query refusal: %s\n", id, r ? "accepted" : gd_failure_name(d.failure()));
      CHECK(!r && d.failure() == expect);
    };
    refused(GdFailure::BadQuery, [&] {
      cb->begin_query(0, g::QueryKind::Occlusion);
      cb->end_query(0);
      cb->begin_query(0, g::QueryKind::Occlusion);
      cb->end_query(0);
    });
    refused(GdFailure::BadQuery, [&] {
      cb->begin_query(0, g::QueryKind::Occlusion);
      cb->end_query(1);
    });
    refused(GdFailure::BadQuery, [&] { cb->begin_query(0, g::QueryKind::Occlusion); });
    refused(GdFailure::BadQuery, [&] { cb->end_occlusion_query(); });
    refused(GdFailure::Unsupported, [&] {
      cb->begin_query(0, g::QueryKind::PipelineStatistics);
      cb->end_query(0);
    });
    d.destroy_command_buffer(cb);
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
  pd.clip_distances = 1;
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.blend.custom = pd.blend.enable = true;
  pd.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.attribute_count = 1;   // IN[1] fed by nothing
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.attributes[1].format = static_cast<g::VertexFormat>(g::kVertexFormatCount);   // not a format
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.attributes[1].location = 0;   // two attributes for IN[0]
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd = pipeline_desc(vs, fs);
  pd.color_target_count = 9;
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  pd.color_target_count = 0;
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
  run("a statistics query", GdFailure::Unsupported, [&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->begin_query(0, g::QueryKind::VsInvocations);
    cb->end_query(0);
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
  test_logic_ops();
  test_srgb();
  test_wide_formats();
  test_compressed();
  test_stencil();
  test_multiple_targets();
  test_vertex_formats();
  test_vertex_formats_all();
  test_texture_kinds();
  test_scissor_viewport();
  test_batch_spill();
  test_lines_points();
  test_instancing();
  test_queries();
  test_program_cache();
  test_textures();
  test_unit_state();
  test_rasterizer_state();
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
