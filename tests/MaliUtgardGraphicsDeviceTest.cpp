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

// MaliUtgardGraphicsDevice end to end (docs/Hardware/Arm/MaliUtgard.md 18, checklist items 4-7): the device's jobs run on the board model with the
// job model of tests/FakeMaliUtgardRenderer.hpp, which executes the VS and PLBU lists with the GP shader model, bins the primitives, renders every
// tile with the PP shader model and writes the tiles back, so the images read back are what the command lists, the descriptors and the shaders
// the device made give. Covered: the PP clear job on every Mali-400 PP and through the Mali-450 broadcast unit and DLBU, the first triangle against a
// reference rasterization, interpolated varyings, culling, textures (tiled and linear, nearest and linear filters, address modes), blending with the
// blend constant, depth and stencil with the write-back and the reload of the next pass, passes split into parts (reload of colour and
// depth/stencil), push constants in both stages, indexed draws, points and lines, the section-16 errata DX920 716303 and 724627 (with the model's
// emulation of both, which shows the workaround is needed), 4x multisampling (per-sample coverage, depth and stencil, the per-sample write-back
// copies, the per-sample reload of colour and depth when a pass is split, alpha to coverage, and resolve_image into linear and tiled images, on
// Mali-400 and Mali-450), the Mali-450 clear through per-PP tile streams written through BCAST as well as through the DLBU, and the failure paths. Single-threaded (tests/KernelStubs.cpp).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeMaliUtgardBoard.hpp"
#include "FakeMaliUtgardRenderer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGraphicsDevice.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::FakeMaliUtgardBoard;
using drivertest::FakeMaliUtgardRenderer;
using Board = FakeMaliUtgardBoard;
namespace g = graphics;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
    "0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[1]\n2: END\n";
const char* kFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
const char* kTexFs =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
    "0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";
// Push constants in both stages: the vertex shader offsets x by CONST[0].x, the fragment shader outputs CONST[1].
const char* kConstVs =
    "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..1]\n0: ADD OUT[0], IN[0], CONST[0]\n1: END\n";
const char* kConstFs = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0..1]\n0: MOV OUT[0], CONST[1]\n1: END\n";

struct Vertex {
  float x, y, z, w;
  float r, g, b, a;
};

struct Rig {
  Board board;
  FakeMaliUtgardRenderer renderer;
  MaliUtgardDevice device;
  UniquePointer<MaliUtgardGraphicsDevice> gd;
  explicit Rig(Model model, uint32_t pp_mask = 0x3, const GdLimits& limits = {}, uint32_t gp_version = 0, uint32_t pp_version = 0, bool pmu = true)
      : board(model, pp_mask, pmu), renderer(board.arena) {
    if (gp_version) board.gpu.gp_version = gp_version;
    if (pp_version) board.gpu.pp_version = pp_version;
    board.gpu.executor = &renderer;
    // The model completes a job at its start, with no interrupt line raised: the device polls (14), as on a board without lines.
    board.interrupts.refuse_attach = true;
    ok = device.start(board.config()) == MaliUtgardDevice::StartError::None;
    gd = UniquePointer<MaliUtgardGraphicsDevice>::make(board.arena, board.arena, device, limits);
    ok = ok && gd && gd->initialize();
  }
  ~Rig() {
    gd = UniquePointer<MaliUtgardGraphicsDevice>();
    device.stop();
  }
  bool ok = false;
  bool clean() {
    for (const std::string& e : renderer.errors) printf("  model: %s\n", e.c_str());
    for (const std::string& v : board.gpu.violations()) printf("  violation: %s\n", v.c_str());
    return renderer.errors.empty() && board.gpu.violations().empty();
  }
};

bool ok_submit(MaliUtgardGraphicsDevice& gd, g::ICommandBuffer* cb) {
  if (gd.submit(cb)) return true;
  printf("  submit failed: %s (line %u; pipe %u, wait %u, failure %u)\n", gd_failure_name(gd.failure()), gd.last_submit_failure(),
         static_cast<uint32_t>(gd.last_job_pipe()), static_cast<uint32_t>(gd.last_wait()), static_cast<uint32_t>(gd.last_job_failure()));
  return false;
}

g::IShaderModule* shader(MaliUtgardGraphicsDevice& gd, g::ShaderStage stage, const char* text) {
  g::ShaderModuleDesc d;
  d.stage = stage;
  d.tgsi = text;
  g::IShaderModule* m = gd.create_shader_module(d);
  if (!m) printf("  shader refused: %s\n", gd.last_shader_message());
  return m;
}

g::GraphicsPipelineDesc colour_pipeline(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = sizeof(Vertex);
  p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  p.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
  p.attribute_count = 2;
  p.varying_count = 1;
  p.cull_mode = g::CullMode::None;
  return p;
}

g::IBuffer* vertices(MaliUtgardGraphicsDevice& gd, const std::vector<Vertex>& v) {
  g::IBuffer* b = gd.create_buffer(v.size() * sizeof(Vertex), g::kBufferVertex);
  if (!b) return nullptr;
  ByteView m = b->map();
  memcpy(m.data(), v.data(), v.size() * sizeof(Vertex));
  b->unmap();
  return b;
}

g::IImage* colour_image(MaliUtgardGraphicsDevice& gd, uint32_t w, uint32_t h, g::Format f = g::Format::B8G8R8A8Unorm,
                        uint32_t usage = g::kImageColorAttachment | g::kImagePresent) {
  g::ImageDesc d;
  d.extent = {w, h};
  d.format = f;
  d.usage = usage;
  return gd.create_image(d);
}

std::vector<uint32_t> pixels(g::IImage* image) {
  const g::Extent2D e = image->extent();
  std::vector<uint32_t> out(uint64_t{e.width} * e.height, 0xDEADBEEF);
  if (!image->read_pixels(ArrayView<uint32_t>(out.data(), out.size()))) out.clear();
  return out;
}

// The pixel centres inside the triangle (x, y in pixels, y down), with the same top-left rule as the model.
bool inside(const float* x, const float* y, float px, float py) {
  const float area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
  if (area == 0) return false;
  for (uint32_t e = 0; e < 3; ++e) {
    const uint32_t a = (e + 1) % 3, b = (e + 2) % 3;
    const float v = (x[b] - x[a]) * (py - y[a]) - (y[b] - y[a]) * (px - x[a]);
    const float dx = x[b] - x[a], dy = y[b] - y[a];
    const bool top_left = area > 0 ? (dy == 0 ? dx > 0 : dy < 0) : (dy == 0 ? dx < 0 : dy > 0);
    if (area > 0 ? !(v > 0 || (v == 0 && top_left)) : !(v < 0 || (v == 0 && top_left))) return false;
  }
  return true;
}

uint32_t argb(float r, float g, float b, float a) {
  auto c = [](float v) { return static_cast<uint32_t>(lrintf(fminf(fmaxf(v, 0.0f), 1.0f) * 255.0f)); };
  return c(a) << 24 | c(r) << 16 | c(g) << 8 | c(b);
}
bool near(uint32_t a, uint32_t b, uint32_t tolerance = 2) {
  for (uint32_t k = 0; k < 32; k += 8) {
    const int32_t d = static_cast<int32_t>(a >> k & 0xFF) - static_cast<int32_t>(b >> k & 0xFF);
    if (d > static_cast<int32_t>(tolerance) || d < -static_cast<int32_t>(tolerance)) return false;
  }
  return true;
}

// --- 18 item 4: the PP clear job.

void test_clear(Model model, uint32_t pp_mask, bool pmu = true, bool dlbu = true) {
  // (A PlatformDevice holds eight interrupts, status file R1: three PPs of a Mali-400 fit without the PMU's line.)
  GdLimits limits;
  limits.dlbu = dlbu;
  Rig rig(model, pp_mask, limits, 0, 0, pmu);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  g::IImage* image = colour_image(gd, 70, 40);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(image && cb);
  g::RenderPassBegin pass;
  pass.color = image;
  pass.clear_color_value = {1.0f, 0.5f, 0.0f, 1.0f};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(ok_submit(gd, cb));
  const std::vector<uint32_t> px = pixels(image);
  bool all = !px.empty();
  for (uint32_t p : px) all &= p == argb(1, 0.5f, 0, 1);
  CHECK(all);
  CHECK(rig.clean());
  CHECK(gd.parts_run() == 1);
  // Every PP took tiles: Mali-400 through its own tile stream, Mali-450 through BCAST and the DLBU, or through BCAST with per-PP tile streams.
  uint32_t total = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (pp_mask >> i & 1u) CHECK(rig.renderer.pp_tiles[i] > 0);
    total += rig.renderer.pp_tiles[i];
  }
  CHECK(total == 5 * 3);   // 70 x 40 is 5 x 3 tiles
  if (model == Model::Mali450 && dlbu) CHECK(rig.board.gpu.dlbu(6) == pp_mask);
  if (!dlbu) {
    // Without the DLBU each PP's tile stream is the round-robin share of the tiles (10.7): 15 tiles over the PPs.
    uint32_t members = 0;
    for (uint32_t i = 0; i < 8; ++i) members += pp_mask >> i & 1u;
    for (uint32_t i = 0; i < 8; ++i)
      if (pp_mask >> i & 1u) CHECK(rig.renderer.pp_tiles[i] == 15 / members || rig.renderer.pp_tiles[i] == 15 / members + 1);
  }
  gd.destroy_command_buffer(cb);
  gd.destroy_image(image);
}

// --- 11.10: a pass that keeps the colour target reloads it unchanged.

void test_reload() {
  Rig rig(Model::Mali400, 0x3);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const uint32_t w = 40, h = 24;
  g::IImage* image = colour_image(gd, w, h);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!image || !cb) { CHECK(false); return; }
  std::vector<uint32_t> pattern(w * h);
  for (uint32_t i = 0; i < pattern.size(); ++i) pattern[i] = 0xFF000000u | (i % w) * 6 << 16 | (i / w) * 10 << 8 | (i * 7 & 0xFF);
  CHECK(image->write_pixels(ArrayView<const uint32_t>(pattern.data(), pattern.size())));
  g::RenderPassBegin pass;
  pass.color = image;
  pass.clear_color = false;
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(ok_submit(gd, cb));
  CHECK(rig.clean());
  const std::vector<uint32_t> px = pixels(image);
  uint32_t wrong = 0;
  for (uint32_t i = 0; i < px.size() && i < pattern.size(); ++i) {
    if (px[i] != pattern[i] && wrong < 4) printf("  reload pixel (%u, %u): %08x, want %08x\n", i % w, i / w, px[i], pattern[i]);
    wrong += px[i] != pattern[i];
  }
  CHECK(px.size() == pattern.size() && wrong == 0);
}

// --- 18 item 5: the first triangle against the reference image; interpolation; both formats; culling.

void test_triangle(g::Format format) {
  Rig rig(Model::Mali400, 0x3);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const uint32_t w = 48, h = 32;
  g::IImage* image = colour_image(gd, w, h, format);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kFs);
  CHECK(image && vs && fs);
  if (!image || !vs || !fs) return;
  const g::GraphicsPipelineDesc desc = colour_pipeline(vs, fs);
  g::IPipeline* pipe = gd.create_graphics_pipeline(desc);
  // One solid green triangle, and one with a colour per vertex.
  const std::vector<Vertex> v = {{-0.75f, -0.75f, 0.5f, 1, 0, 1, 0, 1}, {0.5f, -0.5f, 0.5f, 1, 0, 1, 0, 1}, {-0.25f, 0.875f, 0.5f, 1, 0, 1, 0, 1},
                                 {0.5f, 0.25f, 0, 1, 1, 0, 0, 1},       {1.0f, 0.25f, 0, 1, 0, 1, 0, 1},  {1.0f, 1.0f, 0, 1, 0, 0, 1, 1}};
  g::IBuffer* vb = vertices(gd, v);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(pipe && vb && cb);
  if (!pipe || !vb || !cb) {
    printf("  pipe %p vb %p cb %p: %s\n", static_cast<void*>(pipe), static_cast<void*>(vb), static_cast<void*>(cb), gd.last_shader_message());
    return;
  }
  g::RenderPassBegin pass;
  pass.color = image;
  pass.clear_color_value = {0, 0, 0, 1};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(6);
  cb->end_render_pass();
  CHECK(ok_submit(gd, cb));
  CHECK(rig.clean());
  const std::vector<uint32_t> px = pixels(image);
  CHECK(px.size() == w * h);
  if (px.size() != w * h) return;
  uint32_t wrong = 0, green = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      float tx[3], ty[3];
      for (uint32_t k = 0; k < 3; ++k) tx[k] = (v[k].x + 1) * w / 2, ty[k] = (v[k].y + 1) * h / 2;
      const bool in = inside(tx, ty, x + 0.5f, y + 0.5f);
      float sx[3], sy[3];
      for (uint32_t k = 0; k < 3; ++k) sx[k] = (v[3 + k].x + 1) * w / 2, sy[k] = (v[3 + k].y + 1) * h / 2;
      const bool in2 = inside(sx, sy, x + 0.5f, y + 0.5f);
      const uint32_t got = px[y * w + x];
      if (in2) continue;   // checked below
      const uint32_t want = in ? argb(0, 1, 0, 1) : argb(0, 0, 0, 1);
      wrong += got != want;
      green += in;
    }
  CHECK(wrong == 0);
  CHECK(green > 100);
  // The interpolated triangle: at its first vertex's corner the colour is mostly red, at the right edge's bottom mostly blue.
  const uint32_t a = px[(h * 5 / 8 + 1) * w + (w * 3 / 4 + 1)];
  CHECK((a >> 16 & 0xFF) > 0xA0 && (a & 0xFF) < 0x40);
  const uint32_t b = px[(h - 2) * w + (w - 2)];
  CHECK((b & 0xFF) > 0xA0 && (b >> 16 & 0xFF) < 0x40);

  // Culling: the first triangle is clockwise on screen (y down); with front = counter-clockwise and back culling it stays, with front culling it goes.
  g::GraphicsPipelineDesc cull = desc;
  cull.cull_mode = g::CullMode::Back;
  cull.front_face = g::FrontFace::Clockwise;
  g::IPipeline* keep = gd.create_graphics_pipeline(cull);
  cull.cull_mode = g::CullMode::Front;
  g::IPipeline* drop = gd.create_graphics_pipeline(cull);
  CHECK(keep && drop);
  for (uint32_t k = 0; k < 2 && keep && drop; ++k) {
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(k == 0 ? keep : drop);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(ok_submit(gd, cb));
    const std::vector<uint32_t> q = pixels(image);
    CHECK(!q.empty() && q[(h / 2) * w + w / 3] == (k == 0 ? argb(0, 1, 0, 1) : argb(0, 0, 0, 1)));
  }
  CHECK(rig.clean());
}

// --- 18 item 6: textures.

void test_texture(bool tiled, bool linear_filter) {
  Rig rig(Model::Mali400, 0x1);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const uint32_t tw = 8, th = 4, w = 32, h = 16;
  g::IImage* texture = colour_image(gd, tw, th, g::Format::R8G8B8A8Unorm, tiled ? g::kImageSampled : (g::kImageSampled | g::kImageColorAttachment));
  CHECK(texture && gd.image_tiled(texture) == tiled);
  std::vector<uint32_t> texels(tw * th);
  for (uint32_t i = 0; i < texels.size(); ++i) texels[i] = 0xFF000000u | (i * 29u & 0xFF) << 16 | (i * 61u & 0xFF) << 8 | (255 - i * 7u);
  CHECK(texture->write_pixels(ArrayView<const uint32_t>(texels.data(), texels.size())));
  g::IImage* image = colour_image(gd, w, h);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kTexFs);
  CHECK(image && vs && fs);
  if (!image || !vs || !fs || !texture) return;
  g::GraphicsPipelineDesc desc = colour_pipeline(vs, fs);
  desc.texture_count = 1;
  g::IPipeline* pipe = gd.create_graphics_pipeline(desc);
  // A full-screen quad whose texture coordinates run 0..1 (the second attribute is the coordinate).
  const std::vector<Vertex> v = {{-1, -1, 0, 1, 0, 0, 0, 0}, {1, -1, 0, 1, 1, 0, 0, 0}, {1, 1, 0, 1, 1, 1, 0, 0},
                                 {-1, -1, 0, 1, 0, 0, 0, 0}, {1, 1, 0, 1, 1, 1, 0, 0},  {-1, 1, 0, 1, 0, 1, 0, 0}};
  g::IBuffer* vb = vertices(gd, v);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(pipe && vb && cb);
  if (!pipe || !vb || !cb) {
    printf("  pipe %p vb %p cb %p: %s\n", static_cast<void*>(pipe), static_cast<void*>(vb), static_cast<void*>(cb), gd.last_shader_message());
    return;
  }
  g::SamplerDesc sampler;
  sampler.filter = linear_filter ? g::Filter::Linear : g::Filter::Nearest;
  sampler.address_u = g::AddressMode::ClampToEdge;
  sampler.address_v = g::AddressMode::ClampToEdge;
  g::RenderPassBegin pass;
  pass.color = image;
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->bind_texture(0, texture, sampler);
  cb->draw(6);
  cb->end_render_pass();
  CHECK(ok_submit(gd, cb));
  CHECK(rig.clean());
  const std::vector<uint32_t> px = pixels(image);
  CHECK(px.size() == w * h);
  if (px.size() != w * h) return;
  uint32_t wrong = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      // Each texel covers 4 x 4 pixels; nearest gives it exactly; linear gives it at the centre 2 x 2 of the block.
      const uint32_t texel = texels[(y / 4) * tw + x / 4];
      const bool centre = (x % 4 == 1 || x % 4 == 2) && (y % 4 == 1 || y % 4 == 2);
      if (!linear_filter) wrong += px[y * w + x] != texel;
      else if (centre && (x / 4 == 0 || x / 4 == tw - 1 || true)) wrong += !near(px[y * w + x], texel, 0x50);
    }
  CHECK(wrong == 0);
  CHECK(rig.renderer.texture_samples >= w * h);
  if (linear_filter) {
    // Between two texels the filter mixes them: at the boundary x = 4 the pixel is neither texel.
    const uint32_t a = texels[0], b = texels[1], m = px[1 * w + 4];
    CHECK(m != a && m != b);
  }

  // Address modes: coordinates 0..2 repeat the texture twice with Repeat, and clamp to the last column with ClampToEdge.
  if (!linear_filter) {
    std::vector<Vertex> twice = v;
    for (Vertex& q : twice) q.r *= 2, q.g *= 2;
    g::IBuffer* vb2 = vertices(gd, twice);
    for (uint32_t mode = 0; mode < 2 && vb2; ++mode) {
      sampler.address_u = sampler.address_v = mode == 0 ? g::AddressMode::Repeat : g::AddressMode::ClampToEdge;
      cb->begin();
      cb->begin_render_pass(pass);
      cb->bind_pipeline(pipe);
      cb->bind_vertex_buffer(vb2);
      cb->bind_texture(0, texture, sampler);
      cb->draw(6);
      cb->end_render_pass();
      CHECK(ok_submit(gd, cb));
      const std::vector<uint32_t> q = pixels(image);
      CHECK(q.size() == w * h);
      if (q.size() != w * h) continue;
      uint32_t bad = 0;
      for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
          const uint32_t tx = mode == 0 ? (x / 2) % tw : (x / 2 < tw ? x / 2 : tw - 1);
          const uint32_t ty = mode == 0 ? (y / 2) % th : (y / 2 < th ? y / 2 : th - 1);
          bad += q[y * w + x] != texels[ty * tw + tx];
        }
      CHECK(bad == 0);
    }
  }
  CHECK(rig.clean());
}

// --- 18 item 6: blending with the blend constant; the colour mask.

void test_blend() {
  Rig rig(Model::Mali400, 0x3);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const uint32_t w = 16, h = 16;
  g::IImage* image = colour_image(gd, w, h);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kFs);
  if (!image || !vs || !fs) { CHECK(false); return; }
  g::GraphicsPipelineDesc desc = colour_pipeline(vs, fs);
  // src x ConstantAlpha + dst x (1 - ConstantAlpha), constant alpha 0.25; alpha: src x 1 + dst x 0. Blue not written.
  desc.blend.custom = true;
  desc.blend.enable = true;
  desc.blend.src_color = g::BlendFactor::ConstantAlpha;
  desc.blend.dst_color = g::BlendFactor::InvConstantAlpha;
  desc.blend.constant[3] = 0.25f;
  desc.blend.write_mask = 0xB;   // R, G, A
  g::IPipeline* pipe = gd.create_graphics_pipeline(desc);
  const std::vector<Vertex> v = {{-1, -1, 0, 1, 1, 1, 1, 1}, {3, -1, 0, 1, 1, 1, 1, 1}, {-1, 3, 0, 1, 1, 1, 1, 1}};
  g::IBuffer* vb = vertices(gd, v);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!pipe || !vb || !cb) { CHECK(false); return; }
  g::RenderPassBegin pass;
  pass.color = image;
  pass.clear_color_value = {0.0f, 0.4f, 0.2f, 1.0f};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(ok_submit(gd, cb));
  CHECK(rig.clean());
  const std::vector<uint32_t> px = pixels(image);
  // R = 0.25, G = 0.25 + 0.75 x 0.4 = 0.55, B kept at 0.2, A = 1.
  bool all = !px.empty();
  for (uint32_t p : px) all &= near(p, argb(0.25f, 0.55f, 0.2f, 1.0f));
  CHECK(all);
  // A pipeline that needs dual-source blending is refused.
  desc.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(gd.create_graphics_pipeline(desc) == nullptr);
}

// --- 18 item 6: depth and stencil, their write-back and the reload of the next pass; push constants.

void test_depth_stencil() {
  Rig rig(Model::Mali400, 0x3);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const uint32_t w = 32, h = 32;
  g::IImage* image = colour_image(gd, w, h);
  g::ImageDesc dd;
  dd.extent = {w, h};
  dd.format = g::Format::D32Float;
  dd.usage = g::kImageDepthAttachment;
  dd.stencil = true;
  g::IImage* depth = gd.create_image(dd);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kFs);
  if (!image || !depth || !vs || !fs) { CHECK(false); return; }
  // Pass 1: a triangle over the left half at z = 0.25, writing depth and stencil 5.
  g::GraphicsPipelineDesc first = colour_pipeline(vs, fs);
  first.depth_test = true;
  first.depth_write = true;
  first.depth_compare = g::CompareOp::Less;
  first.stencil.enable = true;
  first.stencil.pass_op = g::StencilOp::Replace;
  first.stencil.reference = 5;
  g::IPipeline* p1 = gd.create_graphics_pipeline(first);
  // Pass 2 (loads both): a full-screen triangle at z = 0.5 with depth LESS: drawn only where pass 1 left the cleared depth.
  g::GraphicsPipelineDesc second = colour_pipeline(vs, fs);
  second.depth_test = true;
  second.depth_compare = g::CompareOp::Less;
  g::IPipeline* p2 = gd.create_graphics_pipeline(second);
  // Pass 3 (loads both): a full-screen triangle without depth test, stencil EQUAL 5: drawn only where pass 1 wrote the stencil.
  g::GraphicsPipelineDesc third = colour_pipeline(vs, fs);
  third.stencil.enable = true;
  third.stencil.compare = g::CompareOp::Equal;
  third.stencil.reference = 5;
  g::IPipeline* p3 = gd.create_graphics_pipeline(third);
  const std::vector<Vertex> v = {{-1, -1, 0.25f, 1, 1, 0, 0, 1}, {0, -1, 0.25f, 1, 1, 0, 0, 1}, {-1, 1, 0.25f, 1, 1, 0, 0, 1},
                                 {-1, -1, 0.5f, 1, 0, 1, 0, 1},  {3, -1, 0.5f, 1, 0, 1, 0, 1},  {-1, 3, 0.5f, 1, 0, 1, 0, 1},
                                 {-1, -1, 0.75f, 1, 0, 0, 1, 1}, {3, -1, 0.75f, 1, 0, 0, 1, 1}, {-1, 3, 0.75f, 1, 0, 0, 1, 1}};
  g::IBuffer* vb = vertices(gd, v);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!p1 || !p2 || !p3 || !vb || !cb) { CHECK(false); return; }
  auto run = [&](g::IPipeline* pipe, uint32_t first_vertex, bool clear) {
    g::RenderPassBegin pass;
    pass.color = image;
    pass.depth = depth;
    pass.clear_color = clear;
    pass.clear_depth = clear;
    pass.clear_stencil = clear;
    pass.clear_color_value = {0, 0, 0, 1};
    pass.clear_depth_value = 1.0f;
    pass.clear_stencil_value = 0;
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipe);
    cb->bind_vertex_buffer(vb);
    cb->draw(3, first_vertex);
    cb->end_render_pass();
    return ok_submit(gd, cb);
  };
  CHECK(run(p1, 0, true));
  std::vector<uint32_t> after1 = pixels(image);
  CHECK(run(p2, 3, false));
  std::vector<uint32_t> after2 = pixels(image);
  CHECK(run(p3, 6, false));
  std::vector<uint32_t> after3 = pixels(image);
  CHECK(rig.clean());
  if (after1.size() != w * h || after2.size() != w * h || after3.size() != w * h) { CHECK(false); return; }
  float tx[3], ty[3];
  for (uint32_t k = 0; k < 3; ++k) tx[k] = (v[k].x + 1) * w / 2, ty[k] = (v[k].y + 1) * h / 2;
  uint32_t wrong = 0, red = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const bool in = inside(tx, ty, x + 0.5f, y + 0.5f);
      red += in;
      const uint32_t want[3] = {in ? argb(1, 0, 0, 1) : argb(0, 0, 0, 1), in ? argb(1, 0, 0, 1) : argb(0, 1, 0, 1), in ? argb(0, 0, 1, 1) : argb(0, 1, 0, 1)};
      const uint32_t got[3] = {after1[y * w + x], after2[y * w + x], after3[y * w + x]};
      for (uint32_t k = 0; k < 3; ++k) {
        if (got[k] != want[k] && wrong < 6) printf("  pass %u pixel (%u, %u): %08x, want %08x\n", k + 1, x, y, got[k], want[k]);
        wrong += got[k] != want[k];
      }
    }
  CHECK(red > 50);
  CHECK(wrong == 0);
  if (wrong) {
    for (uint32_t y = 0; y < h; y += 4) {
      printf("  ");
      for (uint32_t x = 0; x < w; ++x) printf("%c%c", "0123456789abcdef"[after1[y * w + x] >> 16 & 0xF], "0123456789abcdef"[after2[y * w + x] >> 16 & 0xF]);
      printf("\n");
    }
  }
  // The depth/stencil image holds Z24S8: depth 0.25 and stencil 5 inside the triangle, the clear values outside.
  uint32_t word_in = 0, word_out = 0;
  const uint32_t dva = gd.gpu_address(depth);
  CHECK(rig.renderer.read_gpu(rig.renderer.last_pp_dte, dva + (h / 2) * w * 4 + 2 * 4, &word_in, 4));
  CHECK(rig.renderer.read_gpu(rig.renderer.last_pp_dte, dva + (h / 2) * w * 4 + (w - 2) * 4, &word_out, 4));
  if (word_in != 0x05400000u || word_out != 0x00FFFFFFu) printf("  depth words %08x %08x\n", word_in, word_out);
  CHECK(word_in >> 24 == 5 && (word_in & 0xFFFFFF) == 0x400000);
  CHECK(word_out == 0x00FFFFFFu);
}

// --- parts: a pass larger than one part reloads; push constants of both stages.

void test_parts_and_constants() {
  GdLimits limits;
  limits.max_draws = 1;
  Rig rig(Model::Mali450, 0x3, limits);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const uint32_t w = 32, h = 16;
  g::IImage* image = colour_image(gd, w, h);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kConstVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kConstFs);
  if (!image || !vs || !fs) { CHECK(false); return; }
  g::GraphicsPipelineDesc desc;
  desc.vertex_shader = vs;
  desc.fragment_shader = fs;
  desc.vertex_stride = sizeof(Vertex);
  desc.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  desc.attribute_count = 1;
  desc.cull_mode = g::CullMode::None;
  g::IPipeline* pipe = gd.create_graphics_pipeline(desc);
  // A quad over the left quarter; the constants move it right by 0.5 or 1.5 (NDC) and colour it.
  const std::vector<Vertex> v = {{-1, -1, 0, 1, 0, 0, 0, 0}, {-0.5f, -1, 0, 1, 0, 0, 0, 0}, {-0.5f, 1, 0, 1, 0, 0, 0, 0},
                                 {-1, -1, 0, 1, 0, 0, 0, 0}, {-0.5f, 1, 0, 1, 0, 0, 0, 0},  {-1, 1, 0, 1, 0, 0, 0, 0}};
  g::IBuffer* vb = vertices(gd, v);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!pipe || !vb || !cb) { CHECK(false); return; }
  const float c1[8] = {0.0f, 0, 0, 0, 1, 0, 0, 1};
  const float c2[8] = {1.0f, 0, 0, 0, 0, 0, 1, 1};
  g::RenderPassBegin pass;
  pass.color = image;
  pass.clear_color_value = {0, 1, 0, 1};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(c1, sizeof(c1));
  cb->draw(6);
  cb->push_constants(c2, sizeof(c2));
  cb->draw(6);
  cb->end_render_pass();
  CHECK(ok_submit(gd, cb));
  CHECK(rig.clean());
  CHECK(gd.parts_run() == 2);   // one draw per part: the second part reloaded the first one's pixels
  const std::vector<uint32_t> px = pixels(image);
  if (px.size() != w * h) { CHECK(false); return; }
  uint32_t wrong = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t want = x < w / 4 ? argb(1, 0, 0, 1) : (x >= w / 2 && x < 3 * w / 4) ? argb(0, 0, 1, 1) : argb(0, 1, 0, 1);
      if (px[y * w + x] != want && wrong < 4) printf("  pixel (%u, %u): %08x, want %08x\n", x, y, px[y * w + x], want);
      wrong += px[y * w + x] != want;
    }
  CHECK(wrong == 0);
}

// --- indexed draws, lines and points.

void test_indexed_points_lines() {
  Rig rig(Model::Mali400, 0x3);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const uint32_t w = 32, h = 32;
  g::IImage* image = colour_image(gd, w, h);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kFs);
  if (!image || !vs || !fs) { CHECK(false); return; }
  g::GraphicsPipelineDesc desc = colour_pipeline(vs, fs);
  desc.points.size = 4.0f;
  g::IPipeline* pipe = gd.create_graphics_pipeline(desc);
  // Vertices 10..13 of the buffer form a quad drawn with 16-bit indices and a base vertex of 8.
  std::vector<Vertex> v(16, Vertex{0, 0, 0, 1, 0, 0, 0, 1});
  v[10] = {-1, -1, 0, 1, 1, 1, 0, 1}, v[11] = {0, -1, 0, 1, 1, 1, 0, 1}, v[12] = {0, 0, 0, 1, 1, 1, 0, 1}, v[13] = {-1, 0, 0, 1, 1, 1, 0, 1};
  v[0] = {0.5f, 0.5f, 0, 1, 0, 1, 1, 1};   // a point at pixel (24, 24)
  v[1] = {0.25f, -0.75f, 0, 1, 1, 0, 1, 1}, v[2] = {0.875f, -0.75f, 0, 1, 1, 0, 1, 1};   // a horizontal line along y = 4
  g::IBuffer* vb = vertices(gd, v);
  const uint16_t indices[6] = {2, 3, 4, 2, 4, 5};
  g::IBuffer* ib = gd.create_buffer(sizeof(indices), g::kBufferIndex);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!pipe || !vb || !ib || !cb) { CHECK(false); return; }
  memcpy(ib->map().data(), indices, sizeof(indices));
  ib->unmap();
  g::RenderPassBegin pass;
  pass.color = image;
  pass.clear_color_value = {0, 0, 0, 1};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->bind_index_buffer(ib, g::IndexType::Uint16);
  cb->draw_indexed(6, 0, 8);
  cb->set_primitive_topology(g::PrimitiveTopology::PointList);
  cb->draw(1, 0);
  cb->set_primitive_topology(g::PrimitiveTopology::LineList);
  cb->draw(2, 1);
  cb->end_render_pass();
  CHECK(ok_submit(gd, cb));
  CHECK(rig.clean());
  const std::vector<uint32_t> px = pixels(image);
  if (px.size() != w * h) { CHECK(false); return; }
  uint32_t yellow = 0, cyan = 0, magenta = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t p = px[y * w + x];
      if (x < 16 && y < 16) CHECK(p == argb(1, 1, 0, 1));
      yellow += p == argb(1, 1, 0, 1);
      cyan += p == argb(0, 1, 1, 1);
      magenta += p == argb(1, 0, 1, 1);
    }
  CHECK(yellow == 256);
  CHECK(cyan == 16);   // a 4 x 4 point
  CHECK(px[24 * w + 24] == argb(0, 1, 1, 1) && px[22 * w + 22] == argb(0, 1, 1, 1) && px[21 * w + 21] != argb(0, 1, 1, 1));
  CHECK(magenta == 10 && px[4 * w + 20] == argb(1, 0, 1, 1));   // the line from x = 20 to 30
}

// --- section 16: DX920 716303 and 724627 on Mali-400 r0p0 / r0p1.

void test_errata(bool affected) {
  Rig rig(Model::Mali400, 0x1, GdLimits{}, affected ? 0x0B070001u : 0x0B070101u, affected ? 0xCD070001u : 0xCD070101u);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  CHECK(gd.erratum_716303() == affected && gd.erratum_724627() == affected);
  // The model has both errata whatever the version: with the workarounds the picture is right; without them (an unaffected part, where the
  // workarounds are not used) the model shows what the errata would do.
  rig.renderer.erratum_716303 = true;
  rig.renderer.erratum_724627 = true;
  const uint32_t w = 32, h = 32;
  g::IImage* image = colour_image(gd, w, h);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kFs);
  if (!image || !vs || !fs) { CHECK(false); return; }
  // The colour (the last stream) as Float3 at a 12-byte stride: elements 1, 2 cross 16-byte boundaries.
  g::GraphicsPipelineDesc desc;
  desc.vertex_shader = vs;
  desc.fragment_shader = fs;
  desc.vertex_stride = 12;
  desc.slot_strides[1] = 12;
  desc.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float3, 0, false, 0};
  desc.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float3, 0, false, 1};
  desc.attribute_count = 2;
  desc.cull_mode = g::CullMode::None;
  desc.points.size = 2.0f;
  g::IPipeline* pipe = gd.create_graphics_pipeline(desc);
  // A degenerate triangle (zero area), then a real one, a degenerate one again, and two points.
  const float positions[] = {0, 0, 0, 0.5f, 0.5f, 0, 1, 1, 0,          -1, -1, 0, 0, -1, 0, -1, 0, 0,
                             0.2f, 0.2f, 0, 0.2f, 0.2f, 0, 0.4f, 0.4f, 0, 0.5f, 0.5f, 0, 0.75f, -0.5f, 0};
  const float colours[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 1, 0};
  g::IBuffer* pb = gd.create_buffer(sizeof(positions), g::kBufferVertex);
  g::IBuffer* cbuf = gd.create_buffer(sizeof(colours), g::kBufferVertex);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!pipe || !pb || !cbuf || !cb) { CHECK(false); return; }
  memcpy(pb->map().data(), positions, sizeof(positions));
  pb->unmap();
  memcpy(cbuf->map().data(), colours, sizeof(colours));
  cbuf->unmap();
  g::RenderPassBegin pass;
  pass.color = image;
  pass.clear_color_value = {0, 0, 0, 1};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer_slot(0, pb);
  cb->bind_vertex_buffer_slot(1, cbuf);
  cb->draw(9);   // degenerate, blue, degenerate
  cb->set_primitive_topology(g::PrimitiveTopology::PointList);
  cb->draw(2, 9);
  cb->end_render_pass();
  CHECK(ok_submit(gd, cb));
  CHECK(rig.clean());
  const std::vector<uint32_t> px = pixels(image);
  if (px.size() != w * h) { CHECK(false); return; }
  const bool red_point = px[24 * w + 24] == argb(1, 0, 0, 1), green_point = px[8 * w + 28] == argb(0, 1, 0, 1);
  uint32_t blue = 0;
  for (uint32_t p : px) blue += p == argb(0, 0, 1, 1);
  if (affected) {
    CHECK(gd.guard_draws() == 1 && gd.stream_copies() >= 2);
    CHECK(rig.renderer.points_lost == 0 && rig.renderer.corrupted_attributes == 0);
    CHECK(red_point && green_point);
    CHECK(blue > 50);
  } else {
    CHECK(gd.guard_draws() == 0 && gd.stream_copies() == 0);
    CHECK(rig.renderer.points_lost == 2 && rig.renderer.corrupted_attributes > 0);
    CHECK(!red_point && !green_point);
  }
}

// --- failures.

// --- 18 item 7: MSAA (4x).

// Direct3D's standard 4x positions, which the model uses (the document gives none; status file, open gaps).
constexpr float kSampleX[4] = {0.375f, 0.875f, 0.125f, 0.625f};
constexpr float kSampleY[4] = {0.125f, 0.375f, 0.625f, 0.875f};

g::IImage* msaa_image(MaliUtgardGraphicsDevice& gd, uint32_t w, uint32_t h, bool depth = false) {
  g::ImageDesc d;
  d.extent = {w, h};
  d.format = depth ? g::Format::D32Float : g::Format::B8G8R8A8Unorm;
  d.usage = depth ? g::kImageDepthAttachment : g::kImageColorAttachment;
  d.stencil = depth;
  d.samples = 4;
  return gd.create_image(d);
}

void to_pixels(const std::vector<Vertex>& v, uint32_t first, uint32_t w, uint32_t h, float* x, float* y) {
  for (uint32_t k = 0; k < 3; ++k) x[k] = (v[first + k].x + 1) * w / 2, y[k] = (v[first + k].y + 1) * h / 2;
}

// A white triangle with edges at odd angles on a 4x image: every sample is the triangle's or the clear colour by its own position, and the resolve
// is their average, into a linear (presentable) and a tiled (sampled-only) image.
void test_msaa(Model model) {
  Rig rig(model, 0x3);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  CHECK((gd.info().features & g::kFeatureMultisample) != 0 && gd.info().sample_counts == (1u << 1 | 1u << 4));
  const uint32_t w = 40, h = 24;
  g::IImage* ms = msaa_image(gd, w, h);
  g::IImage* linear = colour_image(gd, w, h);
  g::IImage* tiled = colour_image(gd, w, h, g::Format::B8G8R8A8Unorm, g::kImageSampled);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kFs);
  if (!ms || !linear || !tiled || !vs || !fs) { CHECK(false); return; }
  CHECK(gd.image_tiled(tiled) && !gd.image_tiled(ms));
  g::GraphicsPipelineDesc desc = colour_pipeline(vs, fs);
  desc.multisample = true;
  g::IPipeline* pipe = gd.create_graphics_pipeline(desc);
  const std::vector<Vertex> v = {{-0.9f, -0.8f, 0.5f, 1, 1, 1, 1, 1}, {0.85f, -0.3f, 0.5f, 1, 1, 1, 1, 1}, {-0.2f, 0.95f, 0.5f, 1, 1, 1, 1, 1}};
  g::IBuffer* vb = vertices(gd, v);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!pipe || !vb || !cb) { CHECK(false); return; }
  g::RenderPassBegin pass;
  pass.color = ms;
  pass.clear_color_value = {0, 0, 0, 1};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  cb->resolve_image(linear, ms);
  cb->resolve_image(tiled, ms);
  CHECK(ok_submit(gd, cb));
  CHECK(rig.clean());
  CHECK(gd.resolves_run() == 2);
  CHECK(rig.renderer.msaa_primitives > 0 && rig.renderer.mrt_write_backs > 0);
  float tx[3], ty[3];
  to_pixels(v, 0, w, h, tx, ty);
  const std::vector<uint32_t> a = pixels(linear), b = pixels(tiled);
  CHECK(a.size() == w * h && b.size() == w * h);
  if (a.size() != w * h || b.size() != w * h) return;
  uint32_t wrong_samples = 0, wrong_resolve = 0, partial = 0, full = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      uint32_t covered = 0;
      for (uint32_t sm = 0; sm < 4; ++sm) {
        const bool in = inside(tx, ty, x + kSampleX[sm], y + kSampleY[sm]);
        covered += in;
        uint32_t word = 0;
        CHECK(gd.sample_word(ms, x, y, sm, &word));
        wrong_samples += word != (in ? argb(1, 1, 1, 1) : argb(0, 0, 0, 1));
      }
      partial += covered > 0 && covered < 4;
      full += covered == 4;
      const float level = covered / 4.0f;
      const uint32_t want = argb(level, level, level, 1);
      if (!near(a[y * w + x], want, 1) && wrong_resolve < 4) printf("  resolve (%u, %u): %08x, want %08x\n", x, y, a[y * w + x], want);
      wrong_resolve += !near(a[y * w + x], want, 1);
      wrong_resolve += b[y * w + x] != a[y * w + x];
    }
  CHECK(wrong_samples == 0);
  CHECK(wrong_resolve == 0);
  CHECK(partial > 20 && full > 100);
  uint32_t word;
  CHECK(!gd.sample_word(ms, w, 0, 0, &word) && !gd.sample_word(ms, 0, 0, 4, &word));
}

// A 4x pass split into parts (one draw each): the second part reloads colour and depth/stencil one sample at a time, so each sample keeps its own
// depth and the full-screen triangle behind fills exactly the samples the first triangle did not cover.
void test_msaa_depth_parts() {
  GdLimits limits;
  limits.max_draws = 1;
  Rig rig(Model::Mali400, 0x3, limits);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const uint32_t w = 32, h = 32;
  g::IImage* ms = msaa_image(gd, w, h);
  g::IImage* depth = msaa_image(gd, w, h, true);
  g::IImage* out = colour_image(gd, w, h);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kFs);
  if (!ms || !depth || !out || !vs || !fs) { CHECK(false); return; }
  g::GraphicsPipelineDesc desc = colour_pipeline(vs, fs);
  desc.multisample = true;
  desc.depth_test = true;
  desc.depth_write = true;
  desc.depth_compare = g::CompareOp::Less;
  desc.stencil.enable = true;
  desc.stencil.pass_op = g::StencilOp::IncrementClamp;
  g::IPipeline* pipe = gd.create_graphics_pipeline(desc);
  const std::vector<Vertex> v = {{-0.7f, -0.9f, 0.25f, 1, 1, 0, 0, 1}, {0.9f, 0.1f, 0.25f, 1, 1, 0, 0, 1}, {-0.4f, 0.8f, 0.25f, 1, 1, 0, 0, 1},
                                 {-1, -1, 0.5f, 1, 0, 1, 0, 1},         {3, -1, 0.5f, 1, 0, 1, 0, 1},        {-1, 3, 0.5f, 1, 0, 1, 0, 1}};
  g::IBuffer* vb = vertices(gd, v);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!pipe || !vb || !cb) { CHECK(false); return; }
  g::RenderPassBegin pass;
  pass.color = ms;
  pass.depth = depth;
  pass.clear_color_value = {0, 0, 1, 1};
  pass.clear_depth_value = 1.0f;
  pass.clear_stencil_value = 0;
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->draw(3, 3);
  cb->end_render_pass();
  cb->resolve_image(out, ms);
  CHECK(ok_submit(gd, cb));
  CHECK(rig.clean());
  CHECK(gd.parts_run() == 3);   // two parts and the resolve
  float tx[3], ty[3];
  to_pixels(v, 0, w, h, tx, ty);
  const uint32_t z25 = static_cast<uint32_t>(lrintf(0.25f * 16777215.0f)), z50 = static_cast<uint32_t>(lrintf(0.5f * 16777215.0f));
  const std::vector<uint32_t> px = pixels(out);
  CHECK(px.size() == w * h);
  if (px.size() != w * h) return;
  uint32_t wrong_colour = 0, wrong_depth = 0, wrong_resolve = 0, partial = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      uint32_t red = 0;
      for (uint32_t sm = 0; sm < 4; ++sm) {
        const bool in = inside(tx, ty, x + kSampleX[sm], y + kSampleY[sm]);
        red += in;
        uint32_t c = 0, d = 0;
        CHECK(gd.sample_word(ms, x, y, sm, &c) && gd.sample_word(depth, x, y, sm, &d));
        wrong_colour += c != (in ? argb(1, 0, 0, 1) : argb(0, 1, 0, 1));
        // Each sample's stencil counts the triangles that passed there: one either way.
        // (Depth at a sample position is interpolated in binary32 by the model: within one Z24 step of the plane's value.)
        const uint32_t want_z = in ? z25 : z50, got_z = d & 0xFFFFFF;
        const bool depth_ok = (d >> 24) == 1 && (got_z == want_z || got_z + 1 == want_z || got_z == want_z + 1);
        if (!depth_ok && wrong_depth < 4) printf("  depth (%u, %u) sample %u: %08x, want %08x\n", x, y, sm, d, want_z | 1u << 24);
        wrong_depth += !depth_ok;
      }
      partial += red > 0 && red < 4;
      const uint32_t want = argb(red / 4.0f, (4 - red) / 4.0f, 0, 1);
      wrong_resolve += !near(px[y * w + x], want, 1);
    }
  CHECK(wrong_colour == 0);
  CHECK(wrong_depth == 0);
  CHECK(wrong_resolve == 0);
  CHECK(partial > 10);
}

// Alpha to coverage: a full-screen triangle with alpha 0.5 reaches the first two of the four samples; the resolve averages in the clear colour.
void test_alpha_to_coverage() {
  Rig rig(Model::Mali400, 0x3);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const uint32_t w = 16, h = 16;
  g::IImage* ms = msaa_image(gd, w, h);
  g::IImage* out = colour_image(gd, w, h);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kFs);
  if (!ms || !out || !vs || !fs) { CHECK(false); return; }
  g::GraphicsPipelineDesc desc = colour_pipeline(vs, fs);
  desc.multisample = true;
  desc.alpha_to_coverage = true;
  g::IPipeline* pipe = gd.create_graphics_pipeline(desc);
  const std::vector<Vertex> v = {{-1, -1, 0, 1, 1, 1, 1, 0.5f}, {3, -1, 0, 1, 1, 1, 1, 0.5f}, {-1, 3, 0, 1, 1, 1, 1, 0.5f}};
  g::IBuffer* vb = vertices(gd, v);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!pipe || !vb || !cb) { CHECK(false); return; }
  g::RenderPassBegin pass;
  pass.color = ms;
  pass.clear_color_value = {0, 0, 0, 0};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  cb->resolve_image(out, ms);
  CHECK(ok_submit(gd, cb));
  CHECK(rig.clean());
  uint32_t wrong = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x)
      for (uint32_t sm = 0; sm < 4; ++sm) {
        uint32_t c = 0;
        CHECK(gd.sample_word(ms, x, y, sm, &c));
        wrong += c != (sm < 2 ? argb(1, 1, 1, 0.5f) : 0u);
      }
  CHECK(wrong == 0);
  const std::vector<uint32_t> px = pixels(out);
  CHECK(!px.empty() && near(px[5 * w + 7], argb(0.5f, 0.5f, 0.5f, 0.25f), 1));
}

// What a 4x image, pass and resolve refuse.
void test_msaa_failures() {
  Rig rig(Model::Mali400, 0x3);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const uint32_t w = 16, h = 16;
  g::ImageDesc d;
  d.extent = {w, h};
  d.format = g::Format::B8G8R8A8Unorm;
  d.samples = 4;
  d.usage = g::kImageColorAttachment | g::kImageSampled;
  CHECK(gd.create_image(d) == nullptr);   // never sampled
  d.usage = g::kImageColorAttachment | g::kImagePresent;
  CHECK(gd.create_image(d) == nullptr);   // never presented
  d.usage = g::kImageColorAttachment;
  d.samples = 2;
  CHECK(gd.create_image(d) == nullptr);   // 4x only
  g::IImage* ms = msaa_image(gd, w, h);
  g::IImage* ms_depth = msaa_image(gd, w, h, true);
  g::IImage* single = colour_image(gd, w, h);
  g::IImage* other = colour_image(gd, w, h, g::Format::R8G8B8A8Unorm);
  g::IImage* small = colour_image(gd, w / 2, h);
  g::ImageDesc dd;
  dd.extent = {w, h};
  dd.format = g::Format::D32Float;
  dd.usage = g::kImageDepthAttachment;
  g::IImage* depth = gd.create_image(dd);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kFs);
  if (!ms || !ms_depth || !single || !other || !small || !depth || !vs || !fs) { CHECK(false); return; }
  std::vector<uint32_t> buffer(w * h);
  CHECK(!ms->read_pixels(ArrayView<uint32_t>(buffer.data(), buffer.size())));
  CHECK(!ms->write_pixels(ArrayView<const uint32_t>(buffer.data(), buffer.size())));
  g::GraphicsPipelineDesc desc = colour_pipeline(vs, fs);
  g::IPipeline* plain = gd.create_graphics_pipeline(desc);   // multisample off
  const std::vector<Vertex> v = {{-1, -1, 0, 1, 1, 1, 1, 1}, {3, -1, 0, 1, 1, 1, 1, 1}, {-1, 3, 0, 1, 1, 1, 1, 1}};
  g::IBuffer* vb = vertices(gd, v);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!plain || !vb || !cb) { CHECK(false); return; }
  auto run = [&](auto record) {
    cb->begin();
    record();
    return gd.submit(cb);
  };
  g::RenderPassBegin pass;
  pass.color = ms;
  // A triangle of a pipeline without multisample on a 4x pass.
  CHECK(!run([&] {
    cb->begin_render_pass(pass);
    cb->bind_pipeline(plain);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    cb->end_render_pass();
  }));
  CHECK(gd.failure() == GdFailure::Unsupported);
  // Its points are drawn (they cover every sample of their pixel).
  CHECK(run([&] {
    cb->begin_render_pass(pass);
    cb->bind_pipeline(plain);
    cb->bind_vertex_buffer(vb);
    cb->set_primitive_topology(g::PrimitiveTopology::PointList);
    cb->draw(1);
    cb->end_render_pass();
  }));
  // Attachments of different sample counts.
  g::RenderPassBegin mixed;
  mixed.color = ms;
  mixed.depth = depth;
  CHECK(!run([&] {
    cb->begin_render_pass(mixed);
    cb->end_render_pass();
  }));
  CHECK(gd.failure() == GdFailure::BadPass);
  mixed.color = single;
  mixed.depth = ms_depth;
  CHECK(!run([&] {
    cb->begin_render_pass(mixed);
    cb->end_render_pass();
  }));
  CHECK(gd.failure() == GdFailure::BadPass);
  // Resolves: a single-sample source, a 4x destination, another format or size, inside a pass, another mode, a depth image.
  CHECK(!run([&] { cb->resolve_image(single, single); }) && gd.failure() == GdFailure::BadPass);
  CHECK(!run([&] { cb->resolve_image(ms, ms); }) && gd.failure() == GdFailure::BadPass);
  CHECK(!run([&] { cb->resolve_image(other, ms); }) && gd.failure() == GdFailure::BadPass);
  CHECK(!run([&] { cb->resolve_image(small, ms); }) && gd.failure() == GdFailure::BadPass);
  CHECK(!run([&] { cb->resolve_image(single, ms, g::ResolveMode::Max); }) && gd.failure() == GdFailure::Unsupported);
  CHECK(!run([&] { cb->resolve_image(depth, ms_depth); }) && gd.failure() == GdFailure::Unsupported);
  CHECK(!run([&] { cb->resolve_layer(single, ms, 1); }) && gd.failure() == GdFailure::Unsupported);
  CHECK(!run([&] {
    cb->begin_render_pass(pass);
    cb->resolve_image(single, ms);
    cb->end_render_pass();
  }) && gd.failure() == GdFailure::BadPass);
  CHECK(run([&] { cb->resolve_image(single, ms); }));
  CHECK(rig.clean());
}

void test_failures() {
  Rig rig(Model::Mali400, 0x3);
  CHECK(rig.ok);
  if (!rig.ok) return;
  MaliUtgardGraphicsDevice& gd = *rig.gd;
  const g::DeviceInfo info = gd.info();
  CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu);
  CHECK(info.features == (g::kFeatureBlendState | g::kFeatureLines | g::kFeatureAddressModes | g::kFeatureMultisample));
  CHECK(info.limits.color_targets == 1 && info.limits.texture_units == 16 && info.limits.stencil && info.blend_constant);
  CHECK(info.features2 == 0 && info.features3 == 0 && info.sample_counts == (1u << 1 | 1u << 4));
  // Images the device does not make.
  g::ImageDesc bad;
  bad.extent = {16, 16};
  bad.samples = 8;
  CHECK(gd.create_image(bad) == nullptr);
  bad.samples = 1;
  bad.mip_levels = 2;
  bad.usage = g::kImageSampled;
  CHECK(gd.create_image(bad) == nullptr);
  bad.mip_levels = 1;
  bad.extent = {4097, 16};
  CHECK(gd.create_image(bad) == nullptr);
  CHECK(gd.create_buffer(64, g::kBufferStorage) == nullptr);
  // Shaders: a geometry stage, and a TGSI program the compilers refuse.
  g::ShaderModuleDesc sd;
  sd.stage = g::ShaderStage::Geometry;
  sd.tgsi = kVs;
  CHECK(gd.create_shader_module(sd) == nullptr);
  CHECK(shader(gd, g::ShaderStage::Fragment, "FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n") == nullptr);
  g::IShaderModule* vs = shader(gd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(gd, g::ShaderStage::Fragment, kFs);
  g::IShaderModule* const_fs = shader(gd, g::ShaderStage::Fragment, kConstFs);
  if (!vs || !fs || !const_fs) { CHECK(false); return; }
  g::GraphicsPipelineDesc desc = colour_pipeline(vs, fs);
  g::GraphicsPipelineDesc d = desc;
  d.logic_op_enable = true;
  CHECK(gd.create_graphics_pipeline(d) == nullptr);
  d = desc;
  d.attributes[1].per_instance = true;
  CHECK(gd.create_graphics_pipeline(d) == nullptr);
  d = desc;
  d.attribute_count = 1;   // IN[1] fed by nothing
  CHECK(gd.create_graphics_pipeline(d) == nullptr);
  d = desc;
  d.attributes[1].format = g::VertexFormat::Unorm8x4;
  CHECK(gd.create_graphics_pipeline(d) == nullptr);
  d = desc;
  d.logic_op_enable = true;
  CHECK(gd.create_graphics_pipeline(d) == nullptr);
  d = desc;
  d.fragment_shader = vs;
  CHECK(gd.create_graphics_pipeline(d) == nullptr);
  // A fragment shader reading a varying the vertex shader does not write.
  const char* vs_only_position = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n";
  g::IShaderModule* vs2 = shader(gd, g::ShaderStage::Vertex, vs_only_position);
  d = desc;
  d.vertex_shader = vs2;
  CHECK(vs2 && gd.create_graphics_pipeline(d) == nullptr);

  g::IPipeline* pipe = gd.create_graphics_pipeline(desc);
  g::IImage* image = colour_image(gd, 16, 16);
  std::vector<Vertex> v(3, Vertex{0, 0, 0, 1, 1, 1, 1, 1});
  g::IBuffer* vb = vertices(gd, v);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  if (!pipe || !image || !vb || !cb) { CHECK(false); return; }
  g::RenderPassBegin pass;
  pass.color = image;
  // Instancing is not offered.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3, 0, 2);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::Unsupported);
  // A draw reading past its vertex buffer.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3, 1);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  // An index range of more than 65535 vertices (10.3).
  std::vector<Vertex> many(70000, Vertex{0, 0, 0, 1, 1, 1, 1, 1});
  g::IBuffer* big = vertices(gd, many);
  const uint32_t indices[3] = {0, 1, 69999};
  g::IBuffer* ib = gd.create_buffer(sizeof(indices), g::kBufferIndex);
  CHECK(big && ib);
  if (big && ib) {
    memcpy(ib->map().data(), indices, sizeof(indices));
    ib->unmap();
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipe);
    cb->bind_vertex_buffer(big);
    cb->bind_index_buffer(ib, g::IndexType::Uint32);
    cb->draw_indexed(3);
    cb->end_render_pass();
    CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  }
  // A draw outside a pass, a pass without targets, a recording that ends in a pass.
  cb->begin();
  cb->bind_pipeline(pipe);
  cb->draw(3);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  cb->begin();
  cb->begin_render_pass(g::RenderPassBegin());
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  cb->begin();
  cb->begin_render_pass(pass);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  // A texture unit the pipeline samples but nothing is bound to.
  g::IShaderModule* tfs = shader(gd, g::ShaderStage::Fragment, kTexFs);
  g::GraphicsPipelineDesc td = colour_pipeline(vs, tfs);
  td.texture_count = 1;
  g::IPipeline* tpipe = tfs ? gd.create_graphics_pipeline(td) : nullptr;
  CHECK(tpipe != nullptr);
  td.texture_count = 0;   // the shader samples unit 0, which the pipeline does not declare
  CHECK(tfs && gd.create_graphics_pipeline(td) == nullptr);
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(tpipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::TextureRefused);
  // A job that fails: the device resets the GPU and the submit reports it; the next one works.
  rig.renderer.fail_next_gp = true;
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::JobFailed);
  CHECK(ok_submit(gd, cb));
  // Queries and compute are not offered.
  cb->begin();
  cb->dispatch(1, 1, 1);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::Unsupported);
  // present() needs a display.
  CHECK(!gd.present(image));
  // Objects of another device are not taken.
  CHECK(!gd.submit(nullptr) && gd.failure() == GdFailure::NotRecorded);
}

// The graphics device needs the GPU running.
void test_not_started() {
  Board board(Model::Mali400, 0x1, true);
  MaliUtgardDevice device;
  MaliUtgardGraphicsDevice gd(board.arena, device);
  CHECK(!gd.initialize() && !gd.ready());
  CHECK(gd.create_buffer(16, g::kBufferVertex) == nullptr && gd.create_command_buffer() == nullptr);
}

}  // namespace

int main() {
  test_not_started();
  test_clear(Model::Mali400, 0x3);
  test_clear(Model::Mali400, 0x7, false);
  test_clear(Model::Mali450, 0x3);
  test_clear(Model::Mali450, 0x3, true, false);
  test_reload();
  test_triangle(g::Format::B8G8R8A8Unorm);
  test_triangle(g::Format::R8G8B8A8Unorm);
  test_texture(true, false);
  test_texture(false, false);
  test_texture(true, true);
  test_blend();
  test_depth_stencil();
  test_parts_and_constants();
  test_indexed_points_lines();
  test_errata(true);
  test_errata(false);
  test_msaa(Model::Mali400);
  test_msaa(Model::Mali450);
  test_msaa_depth_parts();
  test_alpha_to_coverage();
  test_msaa_failures();
  test_failures();
  if (g_failed) {
    printf("MaliUtgardGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardGraphicsDeviceTest: all passed\n");
  return 0;
}
