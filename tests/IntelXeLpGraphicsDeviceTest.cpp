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

// The Xe-LP 3D device (checklist I6) on the render-engine model of FakeIntelXeLp3d.hpp, through the real render queue, PPGTT, aux table and
// EU shader back end: a triangle into an uncompressed target, then into a CCS-compressed one (resolved before the CPU reads it), depth,
// culling, blending, push constants and indices, textures (what the sampler is pointed at), the encoders against the document's encodings,
// and the failure paths (refused descriptions, draws outside a pass, unsupported commands, a batch the GPU does not finish, memory running
// out at every allocation, with nothing left behind).
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelXeLp3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLp3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGraphicsDevice.hpp"

using namespace hardware::intel_xelp;
using drivertest::DmaArena;
using fake_intel_xelp_3d::Model;
using hardware::intel_mem::MemStatus;
namespace g = graphics;
namespace eu = hardware::intel_eu;

static int g_failed = 0;
static bool g_quiet = false;   // the out-of-memory walk expects failures
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

const char* const kColorVs = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* const kColorFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
const char* const kConstFs = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";
const char* const kTexFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";

XeLpIdentity tgl() {
  XeLpIdentity id;
  if (!identify(0x8086, 0x9a49, 0, &id)) fprintf(stderr, "unknown device\n");
  return id;
}
XeLpTopology topology() {
  XeLpTopology t;
  t.slice_mask = 1;
  t.dss_mask = 0x3f;
  t.eu_mask = 0xffff;
  t.eus_per_dss = 16;
  t.l3_bank_pairs = 0xf;
  return t;
}

// The whole stack on a fresh arena.
struct Rig {
  explicit Rig(DmaArena& a, bool init = true, uint32_t max_dwords = 16383)
      : arena(a), id(tgl()), vm(id, a), model(vm, *eu::platform_device_traits(eu::Platform::TigerLake)), queue(a, vm, model, id, features_of(id), topology()),
        device(a, queue) {
    vm_ok = vm.initialize() == MemStatus::Ok;
    model.max_dwords = max_dwords;
    if (init) status = device.initialize();
  }
  DmaArena& arena;
  XeLpIdentity id;
  XeLpPpgtt vm;
  Model model;
  XeLpRenderQueue queue;
  IntelXeLpGraphicsDevice device;
  bool vm_ok = false;
  MemStatus status = MemStatus::NotReady;
};

g::IImage* make_target(IntelXeLpGraphicsDevice& d, uint32_t w, uint32_t h, g::Format f = g::Format::B8G8R8A8Unorm, uint32_t usage = g::kImageColorAttachment) {
  g::ImageDesc desc;
  desc.extent = {w, h};
  desc.format = f;
  desc.usage = usage;
  return d.create_image(desc);
}

struct Vtx {
  float x, y, z, w, r, g, b, a;
};

g::IBuffer* make_vertices(IntelXeLpGraphicsDevice& d, const Vtx* v, uint32_t n) {
  g::IBuffer* b = d.create_buffer(sizeof(Vtx) * n, g::kBufferVertex);
  if (!b) return nullptr;
  ByteView m = b->map();
  if (!m.copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof(Vtx) * n))) return nullptr;
  b->unmap();
  return b;
}

g::IPipeline* color_pipeline(IntelXeLpGraphicsDevice& d, const char* fs_text = kColorFs, bool depth = false, g::CullMode cull = g::CullMode::None, bool blend = false,
                             uint32_t textures = 0) {
  g::ShaderModuleDesc vsd;
  vsd.stage = g::ShaderStage::Vertex;
  vsd.tgsi = kColorVs;
  g::ShaderModuleDesc fsd;
  fsd.stage = g::ShaderStage::Fragment;
  fsd.tgsi = fs_text;
  g::IShaderModule* vs = d.create_shader_module(vsd);
  g::IShaderModule* fs = d.create_shader_module(fsd);
  if (!vs || !fs) {
    if (!g_quiet) fprintf(stderr, "  shader: %s\n", d.last_message());
    return nullptr;
  }
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = sizeof(Vtx);
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  p.attributes[1] = {1, g::VertexFormat::Float4, 16};
  p.attribute_count = 2;
  p.varying_count = 1;
  p.cull_mode = cull;
  p.depth_test = depth;
  p.depth_write = depth;
  p.alpha_blend = blend;
  p.texture_count = textures;
  return d.create_graphics_pipeline(p);
}

g::RenderPassBegin pass_of(g::IImage* color, g::IImage* depth = nullptr) {
  g::RenderPassBegin p;
  p.color = color;
  p.depth = depth;
  p.clear_color_value = {1.0f, 0.0f, 0.0f, 1.0f};   // red
  p.clear_depth_value = 1.0f;
  p.clear_depth = depth != nullptr;
  return p;
}

uint32_t pixel(const std::vector<uint32_t>& px, uint32_t w, uint32_t x, uint32_t y) { return px[uint64_t{y} * w + x]; }
bool near_rgb(uint32_t a, uint32_t b, int tol = 2) {
  for (uint32_t s = 0; s < 32; s += 8) {
    const int d = int((a >> s) & 0xFF) - int((b >> s) & 0xFF);
    if (d > tol || d < -tol) return false;
  }
  return true;
}

// A green triangle over the lower-left half of a 64x64 target (clip space +Y down: (-1,-1) is the top left).
const Vtx kTriangle[3] = {{-1, -1, 0.5f, 1, 0, 1, 0, 1}, {-1, 1, 0.5f, 1, 0, 1, 0, 1}, {1, 1, 0.5f, 1, 0, 1, 0, 1}};

bool draw_triangle(Rig& r, g::IImage* target, const Vtx* v, uint32_t n, g::IPipeline* p, g::IImage* depth = nullptr) {
  g::IBuffer* vb = make_vertices(r.device, v, n);
  g::ICommandBuffer* c = r.device.create_command_buffer();
  if (!vb || !c) return false;
  c->begin();
  c->begin_render_pass(pass_of(target, depth));
  c->bind_pipeline(p);
  c->bind_vertex_buffer(vb);
  c->draw(n);
  c->end_render_pass();
  c->end();
  const bool ok = r.device.submit(c);
  if (!ok && !g_quiet)
    fprintf(stderr, "  submit: %s (line %u, model: %s)\n", gd_failure_name(r.device.failure()), r.device.last_submit_failure(), r.model.error ? r.model.error : "-");
  r.device.destroy_command_buffer(c);
  r.device.destroy_buffer(vb);
  return ok;
}

void test_triangle(bool compressed) {
  DmaArena arena(256ull << 20);
  Rig r(arena);
  CHECK(r.vm_ok && r.status == MemStatus::Ok);
  r.device.set_compression(compressed);
  g::IImage* rt = make_target(r.device, 64, 64);
  CHECK(rt != nullptr);
  if (!rt) return;
  IntelXeLpGdImage* img = static_cast<IntelXeLpGdImage*>(rt);
  CHECK(img->compressed() == compressed);
  g::IPipeline* p = color_pipeline(r.device);
  CHECK(p != nullptr);
  if (!p) return;
  CHECK(draw_triangle(r, rt, kTriangle, 3, p));
  CHECK(r.model.error == nullptr);
  CHECK(r.model.draws == 2);   // the clear rectangle and the triangle
  CHECK(r.model.last_rt_address == img->gpu());
  CHECK(r.model.last_rt_aux_mode == (compressed ? 5u : 0u));
  CHECK(img->needs_resolve() == compressed);
  if (compressed) {
    // The pixels in memory are in the compressed form and the CCS says so, until a resolve.
    CHECK(r.model.compressed_blocks_written > 0);
    CHECK(r.model.ccs_code(img->gpu()) != 0);
    CHECK(r.model.aux_invalidations > 0);
  }
  std::vector<uint32_t> px(64 * 64);
  const uint64_t resolves = r.device.resolves();
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(r.device.resolves() == resolves + (compressed ? 1 : 0));
  CHECK(!img->needs_resolve());
  if (compressed) {
    CHECK(r.model.resolves == 1);
    bool clean = true;
    for (uint64_t off = 0; off < img->pitch() * 64ull; off += 128) clean = clean && r.model.ccs_code(img->gpu() + off) == 0;
    CHECK(clean);
  }
  // Below the diagonal green, above it the red clear.
  CHECK(pixel(px, 64, 2, 60) == 0xFF00FF00u);
  CHECK(pixel(px, 64, 30, 40) == 0xFF00FF00u);
  CHECK(pixel(px, 64, 60, 2) == 0xFFFF0000u);
  CHECK(pixel(px, 64, 40, 30) == 0xFFFF0000u);
  uint32_t green = 0, red = 0;
  for (uint32_t v : px) green += v == 0xFF00FF00u, red += v == 0xFFFF0000u;
  CHECK(green + red == 64 * 64);
  CHECK(green >= 64 * 63 / 2 && green <= 64 * 65 / 2);
  // write_pixels then read_pixels gives the same pixels back (a compressed image is resolved first and stays readable).
  for (uint32_t i = 0; i < px.size(); ++i) px[i] = 0xFF000000u | i * 2654435761u >> 8;
  CHECK(rt->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  std::vector<uint32_t> back(64 * 64);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  CHECK(back == px);
  CHECK(r.model.error == nullptr);
}

// Interpolated colours: a gradient triangle; perspective-correct interpolation with W 1 is linear.
void test_gradient_rgba() {
  DmaArena arena(256ull << 20);
  Rig r(arena);
  r.device.set_compression(false);
  g::IImage* rt = make_target(r.device, 32, 32, g::Format::R8G8B8A8Unorm);
  g::IPipeline* p = color_pipeline(r.device);
  CHECK(rt && p);
  if (!rt || !p) return;
  const Vtx v[3] = {{-1, -1, 0, 1, 1, 0, 0, 1}, {-1, 3, 0, 1, 0, 1, 0, 1}, {3, -1, 0, 1, 0, 0, 1, 1}};   // covers the target
  CHECK(draw_triangle(r, rt, v, 3, p));
  std::vector<uint32_t> px(32 * 32);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  // Pixel (x, y): centre in NDC (x+0.5)/16-1, the barycentrics of v1 (y) and v2 (x) are (ndc+1)/4.
  for (uint32_t y = 0; y < 32; y += 7) {
    for (uint32_t x = 0; x < 32; x += 5) {
      const float b2 = (float(x) + 0.5f) / 64.0f, b1 = (float(y) + 0.5f) / 64.0f, b0 = 1 - b1 - b2;
      const uint32_t want = 0xFF000000u | uint32_t(lrintf(b0 * 255)) << 16 | uint32_t(lrintf(b1 * 255)) << 8 | uint32_t(lrintf(b2 * 255));
      CHECK(near_rgb(pixel(px, 32, x, y), want));
    }
  }
}

void test_depth_cull_blend() {
  DmaArena arena(256ull << 20);
  Rig r(arena);
  r.device.set_compression(false);
  g::IImage* rt = make_target(r.device, 32, 32);
  g::ImageDesc dd;
  dd.extent = {32, 32};
  dd.format = g::Format::D32Float;
  dd.usage = g::kImageDepthAttachment;
  g::IImage* depth = r.device.create_image(dd);
  CHECK(rt && depth);
  g::IPipeline* pd = color_pipeline(r.device, kColorFs, true);
  CHECK(pd != nullptr);
  if (!rt || !depth || !pd) return;
  // A far blue full-screen pair drawn after a near green one: the green stays.
  const Vtx v[6] = {{-1, -1, 0.25f, 1, 0, 1, 0, 1}, {-1, 3, 0.25f, 1, 0, 1, 0, 1}, {3, -1, 0.25f, 1, 0, 1, 0, 1},
                    {-1, -1, 0.75f, 1, 0, 0, 1, 1}, {-1, 3, 0.75f, 1, 0, 0, 1, 1}, {3, -1, 0.75f, 1, 0, 0, 1, 1}};
  CHECK(draw_triangle(r, rt, v, 6, pd, depth));
  std::vector<uint32_t> px(32 * 32);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 32, 10, 10) == 0xFF00FF00u && pixel(px, 32, 31, 31) == 0xFF00FF00u);
  CHECK(r.model.depth_rejected >= 32 * 32);
  // The other order: the near one replaces the far one.
  const Vtx w[6] = {v[3], v[4], v[5], v[0], v[1], v[2]};
  CHECK(draw_triangle(r, rt, w, 6, pd, depth));
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 32, 10, 10) == 0xFF00FF00u);
  CHECK(!depth->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));   // depth images are not read as colour

  // Culling: (-1,-1) (1,1) (-1,1) is counter-clockwise on screen (Y down); back-face culling with CCW front keeps it, the reverse is culled.
  g::IPipeline* pc = color_pipeline(r.device, kColorFs, false, g::CullMode::Back);
  CHECK(pc != nullptr);
  const Vtx ccw[3] = {{-1, -1, 0, 1, 0, 0, 1, 1}, {-1, 1, 0, 1, 0, 0, 1, 1}, {1, 1, 0, 1, 0, 0, 1, 1}};
  const Vtx cw[3] = {ccw[0], ccw[2], ccw[1]};
  const uint32_t culled = r.model.culled;
  CHECK(draw_triangle(r, rt, cw, 3, pc));
  CHECK(r.model.culled == culled + 1);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 32, 2, 29) == 0xFFFF0000u);
  CHECK(draw_triangle(r, rt, ccw, 3, pc));
  CHECK(r.model.culled == culled + 1);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 32, 2, 29) == 0xFF0000FFu);

  // Source over: half-transparent green over the red clear.
  g::IPipeline* pb = color_pipeline(r.device, kColorFs, false, g::CullMode::None, true);
  CHECK(pb != nullptr);
  const Vtx half[3] = {{-1, -1, 0, 1, 0, 1, 0, 0.5f}, {-1, 3, 0, 1, 0, 1, 0, 0.5f}, {3, -1, 0, 1, 0, 1, 0, 0.5f}};
  CHECK(draw_triangle(r, rt, half, 3, pb));
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  // colour = s * 0.5 + d * 0.5; alpha = 0.5 + 1 * 0.5 = 1.
  CHECK(near_rgb(pixel(px, 32, 16, 16), 0xFF808000u, 1));
  CHECK(r.model.error == nullptr);
}

void test_constants_indices_scissor() {
  DmaArena arena(256ull << 20);
  Rig r(arena);
  g::IImage* rt = make_target(r.device, 32, 32);
  g::IPipeline* p = color_pipeline(r.device, kConstFs);
  CHECK(rt && p);
  if (!rt || !p) return;
  CHECK(p->constant_bytes() == 16);
  const Vtx quad[4] = {{-1, -1, 0, 1, 0, 0, 0, 1}, {1, -1, 0, 1, 0, 0, 0, 1}, {-1, 1, 0, 1, 0, 0, 0, 1}, {1, 1, 0, 1, 0, 0, 0, 1}};
  g::IBuffer* vb = make_vertices(r.device, quad, 4);
  g::IBuffer* ib = r.device.create_buffer(12, g::kBufferIndex);
  CHECK(vb && ib);
  if (!vb || !ib) return;
  const uint16_t idx[6] = {0, 1, 2, 2, 1, 3};
  CHECK(ib->map().copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(idx), sizeof(idx))));
  ib->unmap();
  const float color[4] = {0.0f, 0.0f, 1.0f, 1.0f};
  g::ICommandBuffer* c = r.device.create_command_buffer();
  c->begin();
  c->begin_render_pass(pass_of(rt));
  c->bind_pipeline(p);
  c->bind_vertex_buffer(vb);
  c->bind_index_buffer(ib, g::IndexType::Uint16);
  c->push_constants(color, sizeof(color));
  c->set_scissor(g::Rect2D{8, 4, 8, 20});
  c->draw_indexed(6);
  c->end_render_pass();
  c->end();
  CHECK(r.device.submit(c));
  CHECK(r.model.error == nullptr);
  std::vector<uint32_t> px(32 * 32);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 32, 8, 4) == 0xFF0000FFu && pixel(px, 32, 15, 23) == 0xFF0000FFu);
  CHECK(pixel(px, 32, 7, 4) == 0xFFFF0000u && pixel(px, 32, 16, 10) == 0xFFFF0000u && pixel(px, 32, 10, 24) == 0xFFFF0000u);
  uint32_t blue = 0;
  for (uint32_t v : px) blue += v == 0xFF0000FFu;
  CHECK(blue == 8 * 20);
  r.device.destroy_command_buffer(c);
}

void test_texture() {
  DmaArena arena(256ull << 20);
  Rig r(arena);
  g::IImage* rt = make_target(r.device, 16, 16);
  g::IImage* tex = make_target(r.device, 16, 16, g::Format::R8G8B8A8Unorm, g::kImageSampled | g::kImageColorAttachment);
  g::IPipeline* p = color_pipeline(r.device, kTexFs, false, g::CullMode::None, false, 1);
  CHECK(rt && tex && p);
  if (!rt || !tex || !p) return;
  const Vtx v[3] = {{-1, -1, 0, 1, 0.25f, 0.5f, 0, 1}, {-1, 3, 0, 1, 0.25f, 0.5f, 0, 1}, {3, -1, 0, 1, 0.25f, 0.5f, 0, 1}};
  g::IBuffer* vb = make_vertices(r.device, v, 3);
  g::SamplerDesc s;
  s.filter = g::Filter::Linear;
  s.address_u = g::AddressMode::ClampToEdge;
  g::ICommandBuffer* c = r.device.create_command_buffer();
  c->begin();
  c->begin_render_pass(pass_of(rt));
  c->bind_pipeline(p);
  c->bind_vertex_buffer(vb);
  c->bind_texture(0, tex, s);
  c->draw(3);
  c->end_render_pass();
  c->end();
  CHECK(r.device.submit(c));
  CHECK(r.model.error == nullptr);
  CHECK(!r.model.samples.empty());
  IntelXeLpGdImage* t = static_cast<IntelXeLpGdImage*>(tex);
  if (!r.model.samples.empty()) {
    const fake_intel_xelp_3d::SampleRecord& rec = r.model.samples[0];
    CHECK(rec.bti == 8 && rec.sampler == 0);
    CHECK(rec.address == t->gpu() && rec.format == pkt::surface_format::kR8G8B8A8UNORM && rec.width == 16 && rec.height == 16);
    CHECK(rec.surface_type == 1 && rec.tile_mode == 3 && rec.pitch == t->pitch());
    CHECK(rec.aux_mode == (t->compressed() ? 5u : 0u) && rec.ccs_mapped == t->compressed());
    CHECK(rec.min_filter == 1 && rec.mag_filter == 1);
    CHECK(rec.address_x == 2 /* CLAMP */ && rec.address_y == 0 /* WRAP */);
  }
  // The model's sampler answers the coordinates: the target shows (u, v, 0, 0) of the vertices
  std::vector<uint32_t> px(16 * 16);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  // (its third and fourth parameters are 0 for a 2D sample: alpha 0).
  CHECK(near_rgb(pixel(px, 16, 3, 3), 0x00408000u));
  // An unbound texture unit is refused.
  g::ICommandBuffer* c2 = r.device.create_command_buffer();
  c2->begin();
  c2->begin_render_pass(pass_of(rt));
  c2->bind_pipeline(p);
  c2->bind_vertex_buffer(vb);
  c2->draw(3);
  c2->end_render_pass();
  c2->end();
  CHECK(!r.device.submit(c2) && r.device.failure() == GdFailure::TextureRefused);
  // Sampling the target being drawn is refused too.
  g::ICommandBuffer* c3 = r.device.create_command_buffer();
  c3->begin();
  c3->begin_render_pass(pass_of(tex));
  c3->bind_pipeline(p);
  c3->bind_vertex_buffer(vb);
  c3->bind_texture(0, tex, s);
  c3->draw(3);
  c3->end_render_pass();
  c3->end();
  CHECK(!r.device.submit(c3) && r.device.failure() == GdFailure::TextureRefused);
}

void test_refusals() {
  DmaArena arena(256ull << 20);
  Rig r(arena);
  CHECK(r.status == MemStatus::Ok);
  const g::DeviceInfo info = r.device.info();
  CHECK(info.kind == g::DeviceKind::Gpu && info.accelerated && info.features == 0 && info.max_push_constant_bytes == 128);
  CHECK(info.limits.texture_units == 16 && info.limits.vertex_buffers == 1);
  // Images the device does not make.
  CHECK(make_target(r.device, 0, 4) == nullptr);
  CHECK(make_target(r.device, 16385, 4) == nullptr);
  CHECK(make_target(r.device, 4, 4, g::Format::R32G32B32A32Float) == nullptr);
  g::ImageDesc d;
  d.extent = {8, 8};
  d.mip_levels = 2;
  CHECK(r.device.create_image(d) == nullptr);
  d.mip_levels = 1;
  d.samples = 4;
  CHECK(r.device.create_image(d) == nullptr);
  d.samples = 1;
  d.format = g::Format::D32Float;
  d.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(r.device.create_image(d) == nullptr);
  d.usage = g::kImageDepthAttachment;
  d.stencil = true;
  CHECK(r.device.create_image(d) == nullptr);
  CHECK(r.device.create_buffer(0, g::kBufferVertex) == nullptr);
  // Shaders that do not compile, pipelines the device cannot build.
  g::ShaderModuleDesc bad;
  bad.stage = g::ShaderStage::Vertex;
  bad.tgsi = "VERT\nBOGUS\nEND\n";
  CHECK(r.device.create_shader_module(bad) == nullptr);
  bad.tgsi = nullptr;
  CHECK(r.device.create_shader_module(bad) == nullptr);
  g::GraphicsPipelineDesc pd;
  CHECK(r.device.create_graphics_pipeline(pd) == nullptr);
  g::ShaderModuleDesc vsd;
  vsd.stage = g::ShaderStage::Vertex;
  vsd.tgsi = kColorVs;
  g::ShaderModuleDesc fsd;
  fsd.stage = g::ShaderStage::Fragment;
  fsd.tgsi = kTexFs;
  pd.vertex_shader = r.device.create_shader_module(vsd);
  pd.fragment_shader = r.device.create_shader_module(fsd);
  pd.vertex_stride = 32;
  pd.attributes[0] = {0, g::VertexFormat::Float4, 0};
  pd.attribute_count = 1;
  pd.texture_count = 0;   // samples unit 0 that the pipeline does not declare
  CHECK(r.device.create_graphics_pipeline(pd) == nullptr);
  pd.texture_count = 1;
  pd.attributes[0].per_instance = true;
  CHECK(r.device.create_graphics_pipeline(pd) == nullptr);
  pd.attributes[0].per_instance = false;
  pd.attributes[0].slot = 1;
  CHECK(r.device.create_graphics_pipeline(pd) == nullptr);
  pd.attributes[0].slot = 0;
  pd.attributes[0].offset = 20;   // past the stride
  CHECK(r.device.create_graphics_pipeline(pd) == nullptr);
  pd.attributes[0].offset = 0;
  g::IPipeline* ok = r.device.create_graphics_pipeline(pd);
  CHECK(ok != nullptr);
  pd.vertex_shader = pd.fragment_shader;   // a fragment module as the vertex stage
  CHECK(r.device.create_graphics_pipeline(pd) == nullptr);

  // Commands: draws outside a pass, a pass without targets, lines, compute, a second vertex buffer slot.
  g::IImage* rt = make_target(r.device, 16, 16);
  g::IPipeline* p = color_pipeline(r.device);
  CHECK(rt && p);
  if (!rt || !p) return;
  g::IBuffer* vb = make_vertices(r.device, kTriangle, 3);
  const auto run = [&](auto&& record) {
    g::ICommandBuffer* c = r.device.create_command_buffer();
    c->begin();
    record(c);
    c->end();
    const bool ok2 = r.device.submit(c);
    r.device.destroy_command_buffer(c);
    return ok2;
  };
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->bind_pipeline(p);
    c->draw(3);
  }) && r.device.failure() == GdFailure::BadPass);
  CHECK(!run([&](g::ICommandBuffer* c) {
    g::RenderPassBegin e;
    c->begin_render_pass(e);
    c->end_render_pass();
  }) && r.device.failure() == GdFailure::BadPass);
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->begin_render_pass(pass_of(rt));
    c->bind_pipeline(p);
    c->bind_vertex_buffer(vb);
    c->set_primitive_topology(g::PrimitiveTopology::LineList);
    c->draw(2);
    c->end_render_pass();
  }) && r.device.failure() == GdFailure::Unsupported);
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->begin_render_pass(pass_of(rt));
    c->draw(3);
    c->end_render_pass();
  }) && r.device.failure() == GdFailure::BadDraw);
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->begin_render_pass(pass_of(rt));
    c->bind_pipeline(p);
    c->draw(3);   // no vertex buffer
    c->end_render_pass();
  }) && r.device.failure() == GdFailure::BadDraw);
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->begin_render_pass(pass_of(rt));
    c->end_render_pass();
    c->dispatch(1, 1, 1);
  }) && r.device.failure() == GdFailure::Unsupported);
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->begin_render_pass(pass_of(rt));
    // a pass that never ends
  }) && r.device.failure() == GdFailure::BadPass);
  CHECK(!r.device.submit(nullptr) && r.device.failure() == GdFailure::NotRecorded);
  CHECK(!r.device.present(rt));
  // The GPU not finishing a batch: reported, and the device keeps working.
  r.model.fail_batch = static_cast<int>(r.model.batches);
  CHECK(!draw_triangle(r, rt, kTriangle, 3, p));
  CHECK(r.device.failure() == GdFailure::BatchFailed && r.device.last_status() == MemStatus::Timeout);
  CHECK(draw_triangle(r, rt, kTriangle, 3, p));
  CHECK(r.model.error == nullptr);
}

// Many draws: more than one batch (a small runner limit), each started with the context start-up again.
void test_batch_split() {
  DmaArena arena(256ull << 20);
  Rig r(arena, true, 2000);
  CHECK(r.status == MemStatus::Ok);
  g::IImage* rt = make_target(r.device, 16, 16);
  g::IPipeline* p = color_pipeline(r.device);
  g::IBuffer* vb = make_vertices(r.device, kTriangle, 3);
  CHECK(rt && p && vb);
  if (!rt || !p || !vb) return;
  g::ICommandBuffer* c = r.device.create_command_buffer();
  c->begin();
  c->begin_render_pass(pass_of(rt));
  c->bind_pipeline(p);
  c->bind_vertex_buffer(vb);
  for (uint32_t i = 0; i < 20; ++i) c->draw(3);
  c->end_render_pass();
  c->end();
  const uint64_t before = r.device.batches_submitted();
  CHECK(r.device.submit(c));
  CHECK(r.model.error == nullptr);
  if (r.device.batches_submitted() - before < 3) fprintf(stderr, "  batches %llu\n", static_cast<unsigned long long>(r.device.batches_submitted() - before));
  CHECK(r.device.batches_submitted() - before >= 3);
  CHECK(r.model.draws == 21);
  std::vector<uint32_t> px(16 * 16);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 16, 1, 14) == 0xFF00FF00u && pixel(px, 16, 14, 1) == 0xFFFF0000u);
}

// Memory running out at every allocation, from initialize() through a compressed draw: refused cleanly, and nothing left behind.
void test_out_of_memory() {
  uint32_t completed_at = 0;
  g_quiet = true;
  for (uint32_t n = 0; n < 400; ++n) {
    DmaArena arena(256ull << 20);
    bool all = false;
    {
      Rig r(arena, false);
      if (!r.vm_ok) continue;
      arena.fail_after(n);
      const MemStatus st = r.device.initialize();
      bool ok = st == MemStatus::Ok;
      g::IImage* rt = ok ? make_target(r.device, 64, 64) : nullptr;
      g::IPipeline* p = rt ? color_pipeline(r.device) : nullptr;
      ok = ok && rt && p && draw_triangle(r, rt, kTriangle, 3, p);
      std::vector<uint32_t> px(64 * 64);
      ok = ok && rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size()));
      arena.clear_failures();
      if (ok) {
        CHECK(pixel(px, 64, 2, 60) == 0xFF00FF00u);
        all = true;
      }
      CHECK(r.model.error == nullptr);
    }
    CHECK(arena.live_device_allocations() == 0);
    CHECK(arena.live_heap_allocations() == 0);
    if (all) {
      completed_at = n;
      break;
    }
  }
  g_quiet = false;
  CHECK(completed_at > 10);
}

void test_encoders() {
  // Y tiling (11.4): 16-byte columns of 32 rows, then the next column; 8 columns a tile.
  CHECK(y_tiled_offset(0, 0, 512) == 0 && y_tiled_offset(16, 0, 512) == 512 && y_tiled_offset(0, 1, 512) == 16 && y_tiled_offset(128, 0, 512) == 4096);
  CHECK(y_tiled_offset(0, 32, 512) == 4 * 4096 && y_tiled_offset(5, 3, 512) == 53);
  for (uint32_t y = 0; y < 70; y += 3)
    for (uint32_t x = 0; x < 600; x += 7) CHECK(y_tiled_offset(x, y, 640) == fake_intel_xelp_3d::y_tiled(x, y, 640));
  // Scissor: exclusive ends to the inclusive fields; empty as min > max.
  uint32_t sc[2] = {};
  CHECK(encode_scissor(8, 4, 16, 24, ArrayView<uint32_t>(sc, 2)) && sc[0] == (4u << 16 | 8u) && sc[1] == (23u << 16 | 15u));
  CHECK(encode_scissor(5, 5, 5, 9, ArrayView<uint32_t>(sc, 2)) && (sc[0] & 0xFFFF) > (sc[1] & 0xFFFF));
  // Samplers: border colours are refused; nearest/linear, the address modes.
  uint32_t s[4] = {};
  g::SamplerDesc sd;
  sd.address_u = g::AddressMode::ClampToBorder;
  CHECK(!encode_sampler(sd, ArrayView<uint32_t>(s, 4)));
  sd.address_u = g::AddressMode::MirrorRepeat;
  sd.filter = g::Filter::Linear;
  CHECK(encode_sampler(sd, ArrayView<uint32_t>(s, 4)));
  CHECK(get_field(ArrayView<const uint32_t>(s, 4), pkt::sampler_state::kMinModeFilter) == 1 &&
        get_field(ArrayView<const uint32_t>(s, 4), pkt::sampler_state::kTCXAddressControlMode) == 1);
  // Vertex formats: the four float widths, nothing else.
  uint32_t fmt = 0, comps = 0;
  CHECK(vertex_float_format(g::VertexFormat::Float3, &fmt, &comps) && fmt == pkt::surface_format::kR32G32B32FLOAT && comps == 3);
  CHECK(!vertex_float_format(g::VertexFormat::Unorm8x4, &fmt, &comps));
  // Surface state: refused without touching the state.
  uint32_t st[16];
  for (uint32_t& v : st) v = 0xDEADBEEF;
  XeLpSurface2d surf;
  surf.address = 0x10000;
  surf.format = pkt::surface_format::kB8G8R8A8UNORM;
  surf.width = 16;
  surf.height = 16;
  surf.pitch = 100;   // not a multiple of 128 for Y tiling
  surf.mocs = 2;
  CHECK(encode_surface_2d(surf, ArrayView<uint32_t>(st, 16)) == MemStatus::BadArgument && st[0] == 0xDEADBEEF);
  surf.pitch = 128;
  CHECK(encode_surface_2d(surf, ArrayView<uint32_t>(st, 16)) == MemStatus::Ok);
  ArrayView<const uint32_t> sv(st, 16);
  CHECK(get_field(sv, pkt::render_surface_state::kWidth) == 15 && get_field(sv, pkt::render_surface_state::kSurfacePitch) == 127 &&
        get_field(sv, pkt::render_surface_state::kTileMode) == 3 && get_field(sv, pkt::render_surface_state::kSurfaceBaseAddress) == 0x10000);
  surf.address = 0x10800;   // Y tiles need 4 KiB alignment
  CHECK(encode_surface_2d(surf, ArrayView<uint32_t>(st, 16)) == MemStatus::BadArgument);
  // Packets: the length rule (DWord Length = dwords - 2), and too many dwords fail.
  XeLpDwords d = XeLpDwords::packet(pkt::state3d_ps::kHeader, pkt::state3d_ps::kDwords);
  CHECK(d.ok() && d.count() == pkt::state3d_ps::kDwords && (d.view()[0] & 0xFF) == pkt::state3d_ps::kDwords - 2);
  d.set(pkt::state3d_ps::kSamplerCount, 8);   // 3 bits
  CHECK(!d.ok());
}

}  // namespace

int main() {
  test_encoders();
  test_triangle(false);
  test_triangle(true);
  test_gradient_rgba();
  test_depth_cull_blend();
  test_constants_indices_scissor();
  test_texture();
  test_refusals();
  test_batch_split();
  test_out_of_memory();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpGraphicsDeviceTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelXeLpGraphicsDeviceTest: all passed\n");
  return 0;
}
