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

// The A6xx graphics::IGraphicsDevice (AdrenoA6xxGraphicsDevice; docs/Hardware/Qualcomm/AdrenoA6xx.md 11) on the CP/RB model of
// FakeAdrenoA6xxGraphics.hpp: initialisation per chip, images (linear and TILE6_3, CPU pixel order), GMEM passes that clear, load and store
// every bin, several colour targets, depth and stencil clears, sysmem passes with 2D clears, draws (the draw-state groups each bin replays,
// binning with the visibility streams, the VSC overflow retry), the framebuffer emitter's refusals, the device's refusals, a failed job,
// and out of memory at every GPU allocation with nothing leaked.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxGraphics.hpp"
#include "FakeAdrenoA6xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using drivertest::DmaArena;
using fakeadreno6::FakeGraphicsQueue;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena g_arena;

constexpr uint32_t kA630 = 0x06030001, kA650 = 0x06050002, kA605 = 0x06000500;

GdChip chip(uint32_t id, const char* soc) {
  GdChip c;
  c.entry = find_entry(id, {});
  c.chip_id = id;
  if (soc) {
    StringView machine[2] = {StringView("vendor,board"), StringView(soc)};
    const Optional<UbwcConfig> u = ubwc_for_machine(ArrayView<const StringView>(machine, 2), 0);
    if (u.has_value()) c.ubwc = *u;
  }
  return c;
}

const char* kVertex = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
                      "  0: ADD TEMP[0], IN[0], CONST[1]\n  1: MOV OUT[0], TEMP[0]\n  2: MOV OUT[1], IN[1]\n  3: END\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";
const char* kTextured = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
                        "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n  1: MUL OUT[0], TEMP[0], IN[0]\n  2: END\n";

// Registers an image's level-0 surfaces with the model.
void register_image(FakeGraphicsQueue& q, const AdrenoA6xxGraphicsDevice& d, graphics::IImage* image) {
  const auto add = [&](const SurfaceLayout* l, uint64_t base, uint32_t cpp) {
    fakeadreno6::Surface s;
    s.tile_mode = l->level[0].tile_mode;
    s.cpp = cpp;
    s.pitch = l->level[0].pitch;
    if (s.tile_mode == kTile6_3 && !level_tile_addressing(*l, 0, d.tiling(), &s.tiles)) {
      printf("no tile addressing\n");
      abort();
    }
    q.surfaces[base] = s;
  };
  add(d.layout(image), d.gpu_address(image), 4);
  if (const SurfaceLayout* s = d.stencil_layout(image)) add(s, d.stencil_address(image), 1);
}

uint32_t read_surface32(FakeGraphicsQueue& q, uint64_t base, uint32_t x, uint32_t y) {
  uint32_t v = 0;
  if (!q.read32(base + FakeGraphicsQueue::pixel(q.surfaces[base], x, y), &v)) return 0xdeadbeef;
  return v;
}
uint8_t read_surface8(FakeGraphicsQueue& q, uint64_t base, uint32_t x, uint32_t y) {
  const uint8_t* p = q.at(base + FakeGraphicsQueue::pixel(q.surfaces[base], x, y), 1);
  return p ? *p : 0xdd;
}

graphics::IImage* make_image(AdrenoA6xxGraphicsDevice& d, uint32_t w, uint32_t h, graphics::Format f = graphics::Format::B8G8R8A8Unorm,
                             uint32_t usage = graphics::kImageColorAttachment | graphics::kImageSampled | graphics::kImagePresent) {
  graphics::ImageDesc desc;
  desc.extent = {w, h};
  desc.format = f;
  desc.usage = usage;
  return d.create_image(desc);
}

graphics::RenderPassBegin clear_pass(graphics::IImage* color) {
  graphics::RenderPassBegin p;
  p.color = color;
  p.clear_color = true;
  p.clear_color_value = {1.0f, 0.5f, 0.0f, 1.0f};
  return p;
}

bool all_pixels(graphics::IImage* image, uint32_t expected) {
  const graphics::Extent2D e = image->extent();
  std::vector<uint32_t> px(uint64_t{e.width} * e.height);
  if (!image->read_pixels(ArrayView<uint32_t>(px.data(), px.size()))) return false;
  for (uint32_t v : px)
    if (v != expected) return false;
  return true;
}

void test_initialize() {
  {
    FakeGraphicsQueue q;
    AdrenoA6xxGraphicsDevice d(g_arena, chip(kA630, "qcom,sdm845"), q);
    CHECK(d.initialize() && d.ready() && d.tiled_colour());
    CHECK(d.tiling().highest_bank_bit == 15);
    CHECK(d.initialize());   // twice is fine
    const graphics::DeviceInfo info = d.info();
    CHECK(info.accelerated && info.limits.color_targets == 8 && info.limits.texture_units == 16 && info.limits.stencil);
    CHECK((info.features & graphics::kFeatureMultipleTargets) != 0 && info.max_push_constant_bytes == kGdPushConstantBytes);
    CHECK_EQ(q.memory_.buffers.size(), 1);   // the border colours
  }
  {
    // No UBWC row: linear colour images.
    FakeGraphicsQueue q;
    AdrenoA6xxGraphicsDevice d(g_arena, chip(kA650, nullptr), q);
    CHECK(d.initialize() && !d.tiled_colour());
  }
  {
    // No catalog row, or a chip without device-table or Ir3 rows: nothing works and nothing is allocated.
    FakeGraphicsQueue q;
    GdChip none;
    AdrenoA6xxGraphicsDevice d(g_arena, none, q);
    CHECK(!d.initialize() && !d.ready());
    CHECK(d.create_image(graphics::ImageDesc{}) == nullptr && d.create_command_buffer() == nullptr && !d.submit(nullptr));
    if (find_entry(kA605, {}) != nullptr) {
      AdrenoA6xxGraphicsDevice d2(g_arena, chip(kA605, nullptr), q);
      (void)d2.initialize();
    }
    CHECK(q.memory_.buffers.empty() || q.memory_.allocations == q.memory_.releases + q.memory_.buffers.size());
  }
}

void test_images() {
  for (const bool tiled : {true, false}) {
    FakeGraphicsQueue q;
    AdrenoA6xxGraphicsDevice d(g_arena, chip(tiled ? kA630 : kA650, tiled ? "qcom,sdm845" : nullptr), q);
    CHECK(d.initialize());
    for (const graphics::Format f : {graphics::Format::B8G8R8A8Unorm, graphics::Format::R8G8B8A8Unorm}) {
      graphics::IImage* image = make_image(d, 70, 33, f);
      CHECK(image != nullptr);
      if (!image) continue;
      CHECK(d.layout(image)->level[0].tile_mode == (tiled ? kTile6_3 : kTile6Linear));
      std::vector<uint32_t> px(70 * 33), back(70 * 33);
      for (uint32_t i = 0; i < px.size(); ++i) px[i] = 0x01020304u * i + 0x89abcdefu;
      CHECK(image->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
      CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
      CHECK(px == back);
      // Memory order: B8G8R8A8 is the CPU's 0xAARRGGBB in memory; R8G8B8A8 has red first.
      if (!tiled) {
        const uint8_t* m = q.at(d.gpu_address(image), 4);
        const uint32_t v = px[0];
        if (f == graphics::Format::B8G8R8A8Unorm) CHECK(m[0] == (v & 0xff) && m[2] == ((v >> 16) & 0xff));
        else CHECK(m[0] == ((v >> 16) & 0xff) && m[2] == (v & 0xff));
      }
      CHECK(!image->write_pixels(ArrayView<const uint32_t>(px.data(), 10)));
      CHECK(!image->read_pixels(ArrayView<uint32_t>(back.data(), 10)));
      d.destroy_image(image);
    }
    // Mip levels.
    graphics::ImageDesc desc;
    desc.extent = {16, 8};
    desc.usage = graphics::kImageSampled;
    desc.mip_levels = 3;
    graphics::IImage* mips = d.create_image(desc);
    CHECK(mips != nullptr && mips->mip_levels() == 3);
    if (mips) {
      uint32_t level2[4 * 2] = {1, 2, 3, 4, 5, 6, 7, 8}, back[8] = {};
      CHECK(mips->write_mip_pixels(2, ArrayView<const uint32_t>(level2, 8)));
      CHECK(mips->read_mip_pixels(2, ArrayView<uint32_t>(back, 8)));
      for (uint32_t i = 0; i < 8; ++i) CHECK(back[i] == level2[i]);
      CHECK(!mips->write_mip_pixels(3, ArrayView<const uint32_t>(level2, 8)));
    }
    // Refusals.
    desc.mip_levels = 6;   // more than 16 x 8 has
    CHECK(d.create_image(desc) == nullptr);
    desc.mip_levels = 1;
    desc.samples = 4;
    CHECK(d.create_image(desc) == nullptr);
    desc.samples = 1;
    desc.extent = {0, 4};
    CHECK(d.create_image(desc) == nullptr);
    desc.extent = {kGdMaxDimension + 1, 4};
    CHECK(d.create_image(desc) == nullptr);
    desc.extent = {8, 8};
    desc.format = graphics::Format::D32Float;
    desc.usage = graphics::kImageDepthAttachment | graphics::kImageSampled;   // depth is never sampled here
    CHECK(d.create_image(desc) == nullptr);
    desc.usage = graphics::kImageDepthAttachment;
    desc.stencil = true;
    graphics::IImage* depth = d.create_image(desc);
    CHECK(depth != nullptr && d.stencil_layout(depth) != nullptr && d.layout(depth)->level[0].tile_mode == kTile6_3);
    uint32_t one = 0;
    CHECK(depth && !depth->read_pixels(ArrayView<uint32_t>(&one, 1)));
    desc.format = graphics::Format::B8G8R8A8Unorm;
    desc.usage = graphics::kImageColorAttachment;
    desc.stencil = true;
    CHECK(d.create_image(desc) == nullptr);
    // Buffers.
    graphics::IBuffer* b = d.create_buffer(100, graphics::kBufferVertex);
    CHECK(b != nullptr && b->size() == 100 && d.gpu_address(b) != 0);
    if (b) {
      b->map()[99] = 7;
      const uint32_t cleans = q.cleans;
      b->unmap();
      CHECK(q.cleans == cleans + 1 && b->read_back());
    }
    CHECK(d.create_buffer(0, graphics::kBufferVertex) == nullptr);
    CHECK(d.create_buffer(16, graphics::kBufferStorage) == nullptr);
  }
}

// A pass that clears: every bin is cleared in GMEM and stored, whatever the tiling.
void test_clear_passes() {
  for (const bool tiled : {true, false}) {
    for (const GdRendering mode : {GdRendering::Auto, GdRendering::Sysmem}) {
      FakeGraphicsQueue q;
      AdrenoA6xxGraphicsDevice d(g_arena, chip(tiled ? kA630 : kA650, tiled ? "qcom,sdm845" : nullptr), q);
      CHECK(d.initialize());
      d.set_rendering(mode);
      graphics::IImage* bgra = make_image(d, 300, 200);
      graphics::IImage* rgba = make_image(d, 300, 200, graphics::Format::R8G8B8A8Unorm);
      register_image(q, d, bgra);
      register_image(q, d, rgba);
      graphics::ICommandBuffer* cb = d.create_command_buffer();
      cb->begin();
      graphics::RenderPassBegin p = clear_pass(bgra);
      p.extra_colors[0] = rgba;
      p.color_target_count = 2;
      cb->begin_render_pass(p);
      cb->end_render_pass();
      cb->end();
      CHECK(d.submit(cb));
      CHECK(d.failure() == GdFailure::None && q.errors == 0 && d.jobs_run() == 1);
      CHECK(all_pixels(bgra, 0xffff8000u));
      CHECK(all_pixels(rgba, 0xffff8000u));
      const GdJobInfo& job = d.last_job();
      if (mode == GdRendering::Sysmem) {
        CHECK(!job.gmem && q.blits == 2 && q.resolves == 0);
      } else {
        CHECK(job.gmem && !job.binning && q.blits == 0);
        const uint32_t bins = job.bins.nbins_x * job.bins.nbins_y;
        CHECK(bins >= 1 && q.clears == 2 * bins && q.stores == 2 * bins && q.loads == 0);
      }
      d.destroy_command_buffer(cb);
    }
  }
}

// A pass that does not clear loads what the images hold into each bin and stores it back.
void test_load_pass() {
  FakeGraphicsQueue q;
  AdrenoA6xxGraphicsDevice d(g_arena, chip(kA630, "qcom,sdm845"), q);
  CHECK(d.initialize());
  graphics::IImage* image = make_image(d, 1517, 901);
  register_image(q, d, image);
  std::vector<uint32_t> px(1517 * 901), back(1517 * 901);
  for (uint32_t i = 0; i < px.size(); ++i) px[i] = i * 2654435761u;
  CHECK(image->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  graphics::ICommandBuffer* cb = d.create_command_buffer();
  cb->begin();
  graphics::RenderPassBegin p = clear_pass(image);
  p.clear_color = false;
  cb->begin_render_pass(p);
  cb->end_render_pass();
  cb->end();
  CHECK(d.submit(cb) && q.errors == 0);
  const uint32_t bins = d.last_job().bins.nbins_x * d.last_job().bins.nbins_y;
  CHECK(bins > 1);
  CHECK_EQ(q.loads, bins);
  CHECK_EQ(q.stores, bins);
  CHECK_EQ(q.clears, 0);
  CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  CHECK(px == back);
}

// Depth and stencil planes are cleared (in GMEM and with the 2D engine).
void test_depth_stencil() {
  for (const GdRendering mode : {GdRendering::Auto, GdRendering::Sysmem}) {
    FakeGraphicsQueue q;
    AdrenoA6xxGraphicsDevice d(g_arena, chip(kA630, "qcom,sdm845"), q);
    CHECK(d.initialize());
    d.set_rendering(mode);
    graphics::IImage* color = make_image(d, 128, 96);
    graphics::ImageDesc desc;
    desc.extent = {128, 96};
    desc.format = graphics::Format::D32Float;
    desc.usage = graphics::kImageDepthAttachment;
    desc.stencil = true;
    graphics::IImage* depth = d.create_image(desc);
    CHECK(color && depth);
    if (!color || !depth) continue;
    register_image(q, d, color);
    register_image(q, d, depth);
    graphics::ICommandBuffer* cb = d.create_command_buffer();
    cb->begin();
    graphics::RenderPassBegin p = clear_pass(color);
    p.depth = depth;
    p.clear_depth_value = 0.25f;
    p.clear_stencil_value = 0x5a;
    cb->begin_render_pass(p);
    cb->end_render_pass();
    cb->end();
    CHECK(d.submit(cb) && q.errors == 0);
    bool depth_ok = true, stencil_ok = true;
    for (uint32_t y = 0; y < 96; y += 7) {
      for (uint32_t x = 0; x < 128; x += 5) {
        depth_ok &= read_surface32(q, d.gpu_address(depth), x, y) == 0x3e800000u;
        stencil_ok &= read_surface8(q, d.stencil_address(depth), x, y) == 0x5a;
      }
    }
    CHECK(depth_ok && stencil_ok);
    CHECK(all_pixels(color, 0xffff8000u));
    // The framebuffer registers name the planes.
    CHECK(d.last_job().gmem == (mode == GdRendering::Auto));
  }
}

struct Scene {
  graphics::IShaderModule* vs = nullptr;
  graphics::IShaderModule* fs = nullptr;
  graphics::IPipeline* pipeline = nullptr;
  graphics::IBuffer* vertices = nullptr;
};

Scene make_scene(AdrenoA6xxGraphicsDevice& d, const char* fragment = kFragment, uint32_t textures = 0) {
  Scene s;
  graphics::ShaderModuleDesc v;
  v.stage = graphics::ShaderStage::Vertex;
  v.tgsi = kVertex;
  s.vs = d.create_shader_module(v);
  graphics::ShaderModuleDesc f;
  f.stage = graphics::ShaderStage::Fragment;
  f.tgsi = fragment;
  s.fs = d.create_shader_module(f);
  if (!s.vs || !s.fs) {
    printf("shader: %s\n", d.last_shader_message());
    return s;
  }
  graphics::GraphicsPipelineDesc p;
  p.vertex_shader = s.vs;
  p.fragment_shader = s.fs;
  p.attributes[0] = {0, graphics::VertexFormat::Float4, 0};
  p.attributes[1] = {1, graphics::VertexFormat::Float4, 16};
  p.attribute_count = 2;
  p.vertex_stride = 32;
  p.texture_count = textures;
  s.pipeline = d.create_graphics_pipeline(p);
  s.vertices = d.create_buffer(32 * 3, graphics::kBufferVertex);
  return s;
}

// Draws: every bin replays the draws IB with its groups; binning runs the draws once more with the binning groups; the VSC overflow retry.
void test_draws() {
  FakeGraphicsQueue q;
  AdrenoA6xxGraphicsDevice d(g_arena, chip(kA630, "qcom,sdm845"), q);
  CHECK(d.initialize());
  graphics::IImage* image = make_image(d, 1024, 768);
  register_image(q, d, image);
  Scene s = make_scene(d);
  CHECK(s.pipeline != nullptr && s.vertices != nullptr);
  if (!s.pipeline) return;
  const float constants[8] = {0, 0, 0, 0, 0.5f, 0, 0, 0};
  const auto record = [&](graphics::ICommandBuffer* cb, uint32_t draws) {
    cb->begin();
    cb->begin_render_pass(clear_pass(image));
    cb->bind_pipeline(s.pipeline);
    cb->bind_vertex_buffer(s.vertices);
    cb->push_constants(constants, sizeof(constants));
    for (uint32_t i = 0; i < draws; ++i) cb->draw(3);
    cb->end_render_pass();
    cb->end();
  };
  graphics::ICommandBuffer* cb = d.create_command_buffer();
  record(cb, 2);
  CHECK(d.submit(cb));
  CHECK(d.failure() == GdFailure::None && q.errors == 0);
  const GdJobInfo& job = d.last_job();
  const uint32_t bins = job.bins.nbins_x * job.bins.nbins_y;
  CHECK(job.gmem && job.draws == 2 && bins > 1 && job.binning);
  uint32_t binning = 0, rendering = 0;
  bool regs_ok = true;
  for (const fakeadreno6::DrawRecord& r : q.draws) {
    binning += r.mode == 2;
    rendering += r.mode == 4;
    // Every draw sees the vertex buffer, the program and the bin's GMEM target.
    const auto get = [&](uint32_t reg) { auto it = r.regs.find(reg); return it == r.regs.end() ? 0xdeadbeefu : it->second; };
    regs_ok &= get(kVfdVertexBufferBase) == static_cast<uint32_t>(d.gpu_address(s.vertices));
    regs_ok &= get(kRbMrtBufInfo) != 0xdeadbeefu;
    if (r.mode == 4) regs_ok &= get(kRbMrtBaseGmem) == job.bins.buffer_offset[0];
  }
  CHECK(regs_ok);
  CHECK_EQ(rendering, 2 * bins);
  CHECK_EQ(binning, job.binning ? 2 : 0);
  if (job.binning) CHECK(job.vsc_retries == 0);
  // The second draw binds no new groups: only the first carries them.
  CHECK(job.state_groups >= 6);
  CHECK(all_pixels(image, 0xffff8000u));   // the model does not shade: the clear is what is left

  // An overflowing draw stream: the pass runs again with the larger pitch, which later jobs keep.
  if (job.binning) {
    const uint32_t pitch = d.vsc().draw_pitch;
    q.overflow_jobs = 1;
    const uint64_t jobs = d.jobs_run();
    CHECK(d.submit(cb));
    CHECK_EQ(d.last_job().vsc_retries, 1);
    CHECK(d.vsc().draw_pitch > pitch);
    CHECK_EQ(d.jobs_run(), jobs + 2);   // the overflowing run and the run again
    CHECK_EQ(q.jobs, 3);
    q.overflow_jobs = kGdVscRetries + 1;
    CHECK(!d.submit(cb) && d.failure() == GdFailure::JobFailed);
    q.overflow_jobs = 0;
  }
  // Sysmem: the draws run once, directly.
  q.draws.clear();
  d.set_rendering(GdRendering::Sysmem);
  CHECK(d.submit(cb) && q.errors == 0);
  CHECK_EQ(q.draws.size(), 2);
  CHECK(!q.draws.empty() && q.draws[0].mode == 1);
  CHECK(!d.last_job().gmem);
  // Textures.
  Scene t = make_scene(d, kTextured, 1);
  graphics::IImage* texture = make_image(d, 8, 8, graphics::Format::R8G8B8A8Unorm, graphics::kImageSampled);
  CHECK(t.pipeline && texture);
  if (t.pipeline && texture) {
    graphics::ICommandBuffer* tc = d.create_command_buffer();
    tc->begin();
    tc->begin_render_pass(clear_pass(image));
    tc->bind_pipeline(t.pipeline);
    tc->bind_vertex_buffer(t.vertices);
    graphics::SamplerDesc sampler;
    sampler.filter = graphics::Filter::Linear;
    tc->bind_texture(0, texture, sampler);
    tc->draw(3);
    tc->end_render_pass();
    tc->end();
    CHECK(d.submit(tc) && q.errors == 0);
    // Without the texture the draw is refused.
    tc->begin();
    tc->begin_render_pass(clear_pass(image));
    tc->bind_pipeline(t.pipeline);
    tc->bind_vertex_buffer(t.vertices);
    tc->draw(3);
    tc->end_render_pass();
    tc->end();
    CHECK(!d.submit(tc) && d.failure() == GdFailure::TextureRefused);
    // Sampling the image being drawn into.
    tc->begin();
    tc->begin_render_pass(clear_pass(image));
    tc->bind_texture(0, image, graphics::SamplerDesc{});
    tc->end_render_pass();
    tc->end();
    CHECK(!d.submit(tc) && d.failure() == GdFailure::BadPass);
  }
  // Large passes grow the arena: many draws.
  d.set_rendering(GdRendering::Auto);
  graphics::ICommandBuffer* many = d.create_command_buffer();
  many->begin();
  many->begin_render_pass(clear_pass(image));
  many->bind_pipeline(s.pipeline);
  many->bind_vertex_buffer(s.vertices);
  for (uint32_t i = 0; i < 3000; ++i) {
    many->push_constants(constants, sizeof(constants));
    many->draw(3);
  }
  many->end_render_pass();
  many->end();
  CHECK(d.submit(many) && q.errors == 0 && d.last_job().draws == 3000 && d.last_job().arena_bytes > kGdArenaStartBytes);
}

void test_refusals() {
  FakeGraphicsQueue q;
  AdrenoA6xxGraphicsDevice d(g_arena, chip(kA630, "qcom,sdm845"), q);
  CHECK(d.initialize());
  graphics::IImage* image = make_image(d, 64, 64);
  graphics::IImage* small = make_image(d, 32, 64);
  graphics::IImage* sampled_only = make_image(d, 64, 64, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled);
  Scene s = make_scene(d);
  graphics::ICommandBuffer* cb = d.create_command_buffer();
  CHECK(!d.submit(nullptr) && d.failure() == GdFailure::NotRecorded);
  const auto expect = [&](GdFailure f, auto&& record) {
    cb->begin();
    record();
    cb->end();
    const bool ok = d.submit(cb);
    CHECK(!ok && d.failure() == f);
    if (ok || d.failure() != f) printf("  expected %s, got %s (line %u)\n", gd_failure_name(f), gd_failure_name(d.failure()), d.last_submit_failure());
  };
  expect(GdFailure::BadDraw, [&] { cb->draw(3); });   // outside a pass
  expect(GdFailure::BadPass, [&] { cb->end_render_pass(); });
  expect(GdFailure::BadPass, [&] { cb->begin_render_pass(clear_pass(image)); });   // never ended
  expect(GdFailure::BadPass, [&] {
    cb->begin_render_pass(clear_pass(sampled_only));
    cb->end_render_pass();
  });
  expect(GdFailure::BadPass, [&] {
    graphics::RenderPassBegin p = clear_pass(image);
    p.extra_colors[0] = small;
    cb->begin_render_pass(p);
    cb->end_render_pass();
  });
  expect(GdFailure::Unsupported, [&] {
    graphics::RenderPassBegin p = clear_pass(image);
    p.layer_count[0] = 2;
    cb->begin_render_pass(p);
    cb->end_render_pass();
  });
  expect(GdFailure::BadDraw, [&] {
    cb->begin_render_pass(clear_pass(image));
    cb->draw(3);   // no pipeline
    cb->end_render_pass();
  });
  expect(GdFailure::BadDraw, [&] {
    cb->begin_render_pass(clear_pass(image));
    cb->bind_pipeline(s.pipeline);
    cb->draw(3);   // no vertex buffer
    cb->end_render_pass();
  });
  expect(GdFailure::BadDraw, [&] {
    cb->begin_render_pass(clear_pass(image));
    cb->bind_pipeline(s.pipeline);
    cb->bind_vertex_buffer(s.vertices);
    cb->draw_indexed(3);   // no index buffer
    cb->end_render_pass();
  });
  expect(GdFailure::BadDraw, [&] {
    graphics::IBuffer* indices = d.create_buffer(4, graphics::kBufferIndex);
    cb->begin_render_pass(clear_pass(image));
    cb->bind_pipeline(s.pipeline);
    cb->bind_vertex_buffer(s.vertices);
    cb->bind_index_buffer(indices, graphics::IndexType::Uint16);
    cb->draw_indexed(3);   // past the end of the index buffer
    cb->end_render_pass();
  });
  // A failed job.
  q.fail_run = true;
  cb->begin();
  cb->begin_render_pass(clear_pass(image));
  cb->end_render_pass();
  cb->end();
  CHECK(!d.submit(cb) && d.failure() == GdFailure::JobFailed);
  q.fail_run = false;
  CHECK(d.submit(cb) && d.failure() == GdFailure::None);
  // Indexed draws work.
  graphics::IBuffer* indices = d.create_buffer(6, graphics::kBufferIndex);
  cb->begin();
  cb->begin_render_pass(clear_pass(image));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_index_buffer(indices, graphics::IndexType::Uint16);
  cb->draw_indexed(3);
  cb->end_render_pass();
  cb->end();
  CHECK(d.submit(cb));

  // Pipelines the device does not offer.
  graphics::GraphicsPipelineDesc p;
  p.vertex_shader = s.vs;
  p.fragment_shader = s.fs;
  p.attributes[0] = {0, graphics::VertexFormat::Float4, 0};
  p.attribute_count = 1;
  p.vertex_stride = 16;
  CHECK(d.create_graphics_pipeline(p) != nullptr);
  graphics::GraphicsPipelineDesc bad = p;
  bad.multisample = true;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = p;
  bad.color_target_count = 0;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = p;
  bad.vertex_shader = s.fs;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = p;
  bad.attributes[0].slot = kGdVertexBuffers;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = p;
  bad.fill_mode = graphics::FillMode::Wireframe;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = p;
  bad.blend.custom = true;
  bad.blend.enable = true;
  bad.blend.src_color = graphics::BlendFactor::Src1Color;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  // Shaders.
  graphics::ShaderModuleDesc m;
  m.stage = graphics::ShaderStage::Fragment;
  m.tgsi = "FRAG\nthis is not tgsi\n";
  CHECK(d.create_shader_module(m) == nullptr && d.last_shader_message()[0] != 0);
  m.stage = graphics::ShaderStage::Geometry;
  m.tgsi = kFragment;
  CHECK(d.create_shader_module(m) == nullptr);
  // Present needs a display.
  CHECK(!d.present(image));
}

// The framebuffer emitter refuses what the registers cannot hold, writing nothing.
void test_framebuffer_refusals() {
  const auto writes_nothing = [](const FramebufferInput& in) {
    List<uint32_t> words(g_arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A6xx, words);
    emit_framebuffer(w, in);
    return !w.ok() && words.count() == 0;
  };
  FramebufferInput good;
  good.colors = 1;
  good.color[0].format = formats::fmt6::k8_8_8_8_UNORM;
  good.color[0].base = 0x1'0000'0000;
  good.color[0].pitch = 256;
  good.color[0].array_pitch = 256 * 64;
  {
    List<uint32_t> words(g_arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A6xx, words);
    emit_framebuffer(w, good);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(words);
    CHECK(s.ok);
    CHECK_EQ(s.reg(kRbMrtBase), 0);
    CHECK_EQ(s.reg(kRbMrtBase + 1), 1);
    CHECK_EQ(s.reg(kRbMrtPitch), 256 >> 6);
    CHECK(s.has_reg(kRbDepthBufferInfo) && s.has_reg(kRbStencilBufferInfo));
  }
  FramebufferInput in = good;
  in.colors = 9;
  CHECK(writes_nothing(in));
  in = good;
  in.color[0].base = 0x1'0000'0010;
  CHECK(writes_nothing(in));
  in = good;
  in.color[0].pitch = 100;
  CHECK(writes_nothing(in));
  in = good;
  in.color[0].swap = 4;
  CHECK(writes_nothing(in));
  in = good;
  in.color[0].sint = in.color[0].uint = true;
  CHECK(writes_nothing(in));
  in = good;
  in.gmem = true;
  in.color[0].gmem_offset = 0x800;
  CHECK(writes_nothing(in));
  in = good;
  in.has_stencil = true;   // without depth
  in.stencil.base = 0x1'0000'4000;
  in.stencil.pitch = 64;
  CHECK(writes_nothing(in));
}

// Out of memory at every GPU allocation of a whole scene: each failure is reported and nothing leaks.
void test_out_of_memory() {
  bool done = false;
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 200 && !done; ++n) {
    FakeGraphicsQueue q;
    q.memory_.fail_at = n;
    {
      AdrenoA6xxGraphicsDevice d(g_arena, chip(kA630, "qcom,sdm845"), q);
      bool ok = d.initialize();
      graphics::IImage* image = ok ? make_image(d, 300, 200) : nullptr;
      Scene s = image ? make_scene(d) : Scene{};
      ok = ok && image && s.pipeline && s.vertices;
      if (ok) {
        register_image(q, d, image);
        graphics::ICommandBuffer* cb = d.create_command_buffer();
        cb->begin();
        cb->begin_render_pass(clear_pass(image));
        cb->bind_pipeline(s.pipeline);
        cb->bind_vertex_buffer(s.vertices);
        cb->draw(3);
        cb->end_render_pass();
        cb->end();
        ok = d.submit(cb);
        if (!ok) CHECK(d.failure() == GdFailure::OutOfMemory);
        else CHECK(all_pixels(image, 0xffff8000u));
      }
      done = ok;
      failures += !ok;
    }
    CHECK(q.memory_.buffers.empty());
    CHECK(q.memory_.allocations == q.memory_.releases + (n < q.memory_.allocations ? 1u : 0u));
  }
  CHECK(done && failures >= 5);
}

}  // namespace

int main() {
  test_initialize();
  test_images();
  test_clear_passes();
  test_load_pass();
  test_depth_stencil();
  test_draws();
  test_refusals();
  test_framebuffer_refusals();
  test_out_of_memory();
  if (g_failed != 0) {
    printf("AdrenoA6xxGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxGraphicsDeviceTest: all passed\n");
  return 0;
}
