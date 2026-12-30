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

// The Xe2/Xe3 3D device (checklist G6) on the render-engine model of FakeIntelXe2Render3d.hpp, through the real render queue, xe backend,
// submission and EU shader back end: a triangle (Lunar Lake and Panther Lake, whose shader states carry the register blocks), the
// gradient of interpolated colours, depth, culling, blending, push constants with indices and the scissor, textures (what the sampler
// is pointed at), SIMD32 pixel kernels, a command buffer split over several batches, the URB split, and the failure paths (refused
// descriptions, draws outside a pass, unsupported commands, a batch the GPU does not finish, memory running out at every allocation
// with nothing left behind), and IntelXe2Graphics, the instance's owner of the queue and the device (made together, refused for a
// part without a render engine, nothing left after a failure at any allocation, a triangle drawn through it, everything given back).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

static int g_failed = 0;
static bool g_quiet = false;   // the out-of-memory walk expects failures
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

#include "FakeIntelXe2Render3d.hpp"
#include "FakeIntelXe2XeRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Graphics.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2ShaderBackend.hpp"

using namespace xe2rig;
using fake_intel_xe2_3d::Model;
namespace g = graphics;
namespace eu = hardware::intel_eu;

namespace {

const char* const kColorVs = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* const kColorFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
const char* const kConstFs = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";
const char* const kTexFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";

Part lunar_lake() { return Part(); }
Part panther_lake() {
  Part p;
  p.device = 0xB080;
  p.graphics = 3000;
  p.media = 3000;
  return p;
}

Xe2RenderQueueConfig queue_config(uint32_t batch_dwords = 16384) {
  Xe2RenderQueueConfig c;
  c.pat_index = 4;   // 9.5: the write-back index of version 20
  c.batch_dwords = batch_dwords;
  c.poll_backend = true;
  return c;
}

// The whole stack: the xe backend's rig, the render queue, the model behind the render engine and the device.
struct Stack {
  explicit Stack(const Part& part = Part(), bool init = true, uint32_t batch_dwords = 16384, uint32_t fragment_simd = 0)
      : rig(part, 2000), queue(rig.arena, *rig.be, rig.time, queue_config(batch_dwords)) {
    queue_ok = queue.initialize() == Xe2RenderStatus::Ok;
    traits = *hardware::intel_xe2::eu_device_traits(rig.identity);
    model.emplace(rig.arena, queue_ok ? rig.root(queue.vm_token()) : 0, traits);
    model->attach(rig.primary.engine);
    Xe2GdConfig config;
    config.fragment_simd = fragment_simd;
    device.emplace(rig.arena, queue, rig.identity, config);
    if (init) status = device->initialize();
  }
  ~Stack() {
    device.reset();
    Model::detach(rig.primary.engine);
  }
  Rig rig;
  IntelXe2RenderQueue queue;
  eu::DeviceTraits traits;
  Optional<Model> model;
  Optional<IntelXe2GraphicsDevice> device;
  bool queue_ok = false;
  Xe2RenderStatus status = Xe2RenderStatus::NotReady;
  IntelXe2GraphicsDevice& d() { return *device; }
  Model& m() { return *model; }
};

g::IImage* make_target(IntelXe2GraphicsDevice& d, uint32_t w, uint32_t h, g::Format f = g::Format::B8G8R8A8Unorm, uint32_t usage = g::kImageColorAttachment) {
  g::ImageDesc desc;
  desc.extent = {w, h};
  desc.format = f;
  desc.usage = usage;
  return d.create_image(desc);
}

struct Vtx {
  float x, y, z, w, r, g, b, a;
};

g::IBuffer* make_vertices(IntelXe2GraphicsDevice& d, const Vtx* v, uint32_t n) {
  g::IBuffer* b = d.create_buffer(sizeof(Vtx) * n, g::kBufferVertex);
  if (!b) return nullptr;
  ByteView m = b->map();
  if (!m.copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof(Vtx) * n))) return nullptr;
  b->unmap();
  return b;
}

g::IPipeline* color_pipeline(IntelXe2GraphicsDevice& d, const char* fs_text = kColorFs, bool depth = false, g::CullMode cull = g::CullMode::None,
                             bool blend = false, uint32_t textures = 0) {
  g::ShaderModuleDesc vsd;
  vsd.stage = g::ShaderStage::Vertex;
  vsd.tgsi = kColorVs;
  g::ShaderModuleDesc fsd;
  fsd.stage = g::ShaderStage::Fragment;
  fsd.tgsi = fs_text;
  g::IShaderModule* vs = d.create_shader_module(vsd);
  g::IShaderModule* fs = d.create_shader_module(fsd);
  if (!vs || !fs) {
    if (!g_quiet) printf("  shader: %s\n", d.last_message() ? d.last_message() : "-");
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

// A green triangle over the lower-left half of the target (clip space +Y down: (-1,-1) is the top left).
const Vtx kTriangle[3] = {{-1, -1, 0.5f, 1, 0, 1, 0, 1}, {-1, 1, 0.5f, 1, 0, 1, 0, 1}, {1, 1, 0.5f, 1, 0, 1, 0, 1}};

bool draw_triangle(Stack& s, g::IImage* target, const Vtx* v, uint32_t n, g::IPipeline* p, g::IImage* depth = nullptr) {
  g::IBuffer* vb = make_vertices(s.d(), v, n);
  g::ICommandBuffer* c = s.d().create_command_buffer();
  if (!vb || !c) {
    if (vb) s.d().destroy_buffer(vb);
    if (c) s.d().destroy_command_buffer(c);
    return false;
  }
  c->begin();
  c->begin_render_pass(pass_of(target, depth));
  c->bind_pipeline(p);
  c->bind_vertex_buffer(vb);
  c->draw(n);
  c->end_render_pass();
  c->end();
  const bool ok = s.d().submit(c);
  if (!ok && !g_quiet)
    printf("  submit: %s (line %u, status %s, model: %s)\n", xe2_gd_failure_name(s.d().failure()), s.d().last_submit_failure(),
           xe2_render_status_name(s.d().last_status()), s.m().error ? s.m().error : "-");
  s.d().destroy_command_buffer(c);
  s.d().destroy_buffer(vb);
  return ok;
}

void triangle_on(const Part& part, bool xe3) {
  Stack s(part);
  CHECK(s.queue_ok && s.status == Xe2RenderStatus::Ok);
  if (s.status != Xe2RenderStatus::Ok) return;
  CHECK(s.d().generation() == (xe3 ? RenderGeneration::Xe3 : RenderGeneration::Xe2));
  g::IImage* rt = make_target(s.d(), 64, 64);
  g::IPipeline* p = color_pipeline(s.d());
  CHECK(rt && p);
  if (!rt || !p) return;
  IntelXe2GdImage* img = static_cast<IntelXe2GdImage*>(rt);
  CHECK(draw_triangle(s, rt, kTriangle, 3, p));
  CHECK(s.m().error == nullptr);
  if (s.m().error) printf("  model: %s at dword %u\n", s.m().error, s.m().error_dword);
  CHECK(s.m().draws == 2);   // the clear rectangle and the triangle
  CHECK(s.m().last_rt_address == img->gpu());
  CHECK(s.m().ps_simd == 16 && s.m().vs_threads == 2);
  if (xe3) CHECK(s.m().vs_register_blocks != 0 && s.m().ps_register_blocks != 0);
  std::vector<uint32_t> px(64 * 64);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  // Below the diagonal green, above it the red clear.
  CHECK(pixel(px, 64, 2, 60) == 0xFF00FF00u);
  CHECK(pixel(px, 64, 30, 40) == 0xFF00FF00u);
  CHECK(pixel(px, 64, 60, 2) == 0xFFFF0000u);
  CHECK(pixel(px, 64, 40, 30) == 0xFFFF0000u);
  uint32_t green = 0, red = 0;
  for (uint32_t v : px) green += v == 0xFF00FF00u, red += v == 0xFFFF0000u;
  CHECK(green + red == 64 * 64);
  CHECK(green >= 64 * 63 / 2 && green <= 64 * 65 / 2);
  // The pixels are where the model's Tile4 order (11.1) puts them: the device's layout and the document agree.
  uint64_t at = 0;
  CHECK(img->pixel_offset(37, 45, &at) && at == fake_intel_xe2_3d::tile4(4 * 37, 45, img->layout().row_pitch));
  // write_pixels then read_pixels gives the same pixels back.
  for (uint32_t i = 0; i < px.size(); ++i) px[i] = 0xFF000000u | i * 2654435761u >> 8;
  CHECK(rt->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  std::vector<uint32_t> back(64 * 64);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  CHECK(back == px);
  CHECK(s.m().error == nullptr);
}

void test_triangle() {
  triangle_on(lunar_lake(), false);
  triangle_on(panther_lake(), true);
}

// Interpolated colours: a gradient triangle; perspective-correct interpolation with W 1 is linear. Also with SIMD32 pixel kernels.
void gradient(uint32_t simd) {
  Stack s(lunar_lake(), true, 16384, simd);
  CHECK(s.status == Xe2RenderStatus::Ok);
  g::IImage* rt = make_target(s.d(), 32, 32, g::Format::R8G8B8A8Unorm);
  g::IPipeline* p = color_pipeline(s.d());
  CHECK(rt && p);
  if (!rt || !p) return;
  const Vtx v[3] = {{-1, -1, 0, 1, 1, 0, 0, 1}, {-1, 3, 0, 1, 0, 1, 0, 1}, {3, -1, 0, 1, 0, 0, 1, 1}};   // covers the target
  CHECK(draw_triangle(s, rt, v, 3, p));
  CHECK(s.m().error == nullptr && s.m().ps_simd == simd);
  std::vector<uint32_t> px(32 * 32);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  for (uint32_t y = 0; y < 32; y += 7) {
    for (uint32_t x = 0; x < 32; x += 5) {
      const float b2 = (float(x) + 0.5f) / 64.0f, b1 = (float(y) + 0.5f) / 64.0f, b0 = 1 - b1 - b2;
      const uint32_t want = 0xFF000000u | uint32_t(lrintf(b0 * 255)) << 16 | uint32_t(lrintf(b1 * 255)) << 8 | uint32_t(lrintf(b2 * 255));
      CHECK(near_rgb(pixel(px, 32, x, y), want));
    }
  }
}

void test_gradient() {
  gradient(16);
  gradient(32);
}

void test_depth_cull_blend() {
  Stack s;
  g::IImage* rt = make_target(s.d(), 32, 32);
  g::ImageDesc dd;
  dd.extent = {32, 32};
  dd.format = g::Format::D32Float;
  dd.usage = g::kImageDepthAttachment;
  g::IImage* depth = s.d().create_image(dd);
  g::IPipeline* pd = color_pipeline(s.d(), kColorFs, true);
  CHECK(rt && depth && pd);
  if (!rt || !depth || !pd) return;
  // A far blue full-screen triangle drawn after a near green one: the green stays.
  const Vtx v[6] = {{-1, -1, 0.25f, 1, 0, 1, 0, 1}, {-1, 3, 0.25f, 1, 0, 1, 0, 1}, {3, -1, 0.25f, 1, 0, 1, 0, 1},
                    {-1, -1, 0.75f, 1, 0, 0, 1, 1}, {-1, 3, 0.75f, 1, 0, 0, 1, 1}, {3, -1, 0.75f, 1, 0, 0, 1, 1}};
  CHECK(draw_triangle(s, rt, v, 6, pd, depth));
  std::vector<uint32_t> px(32 * 32);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 32, 10, 10) == 0xFF00FF00u && pixel(px, 32, 31, 31) == 0xFF00FF00u);
  CHECK(s.m().depth_rejected >= 32 * 32);
  // The other order: the near one replaces the far one.
  const Vtx w[6] = {v[3], v[4], v[5], v[0], v[1], v[2]};
  CHECK(draw_triangle(s, rt, w, 6, pd, depth));
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 32, 10, 10) == 0xFF00FF00u);
  CHECK(!depth->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));   // depth images are not read as colour

  // Culling: (-1,-1) (-1,1) (1,1) is counter-clockwise on screen (Y down); back-face culling keeps it, the reverse is culled.
  g::IPipeline* pc = color_pipeline(s.d(), kColorFs, false, g::CullMode::Back);
  CHECK(pc != nullptr);
  const Vtx ccw[3] = {{-1, -1, 0, 1, 0, 0, 1, 1}, {-1, 1, 0, 1, 0, 0, 1, 1}, {1, 1, 0, 1, 0, 0, 1, 1}};
  const Vtx cw[3] = {ccw[0], ccw[2], ccw[1]};
  const uint32_t culled = s.m().culled;
  CHECK(draw_triangle(s, rt, cw, 3, pc));
  CHECK(s.m().culled == culled + 1);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 32, 2, 29) == 0xFFFF0000u);
  CHECK(draw_triangle(s, rt, ccw, 3, pc));
  CHECK(s.m().culled == culled + 1);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 32, 2, 29) == 0xFF0000FFu);

  // Source over: half-transparent green over the red clear.
  g::IPipeline* pb = color_pipeline(s.d(), kColorFs, false, g::CullMode::None, true);
  CHECK(pb != nullptr);
  const Vtx half[3] = {{-1, -1, 0, 1, 0, 1, 0, 0.5f}, {-1, 3, 0, 1, 0, 1, 0, 0.5f}, {3, -1, 0, 1, 0, 1, 0, 0.5f}};
  CHECK(draw_triangle(s, rt, half, 3, pb));
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(near_rgb(pixel(px, 32, 16, 16), 0xFF808000u, 1));   // colour s * 0.5 + d * 0.5; alpha 0.5 + 1 * 0.5
  CHECK(s.m().error == nullptr);
}

void test_constants_indices_scissor() {
  Stack s;
  g::IImage* rt = make_target(s.d(), 32, 32);
  g::IPipeline* p = color_pipeline(s.d(), kConstFs);
  CHECK(rt && p);
  if (!rt || !p) return;
  CHECK(p->constant_bytes() == 16);
  const Vtx quad[4] = {{-1, -1, 0, 1, 0, 0, 0, 1}, {1, -1, 0, 1, 0, 0, 0, 1}, {-1, 1, 0, 1, 0, 0, 0, 1}, {1, 1, 0, 1, 0, 0, 0, 1}};
  g::IBuffer* vb = make_vertices(s.d(), quad, 4);
  g::IBuffer* ib = s.d().create_buffer(12, g::kBufferIndex);
  CHECK(vb && ib);
  if (!vb || !ib) return;
  const uint16_t idx[6] = {0, 1, 2, 2, 1, 3};
  CHECK(ib->map().copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(idx), sizeof(idx))));
  ib->unmap();
  const float color[4] = {0.0f, 0.0f, 1.0f, 1.0f};
  g::ICommandBuffer* c = s.d().create_command_buffer();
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
  CHECK(s.d().submit(c));
  CHECK(s.m().error == nullptr);
  std::vector<uint32_t> px(32 * 32);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 32, 8, 4) == 0xFF0000FFu && pixel(px, 32, 15, 23) == 0xFF0000FFu);
  CHECK(pixel(px, 32, 7, 4) == 0xFFFF0000u && pixel(px, 32, 16, 10) == 0xFFFF0000u && pixel(px, 32, 10, 24) == 0xFFFF0000u);
  uint32_t blue = 0;
  for (uint32_t v : px) blue += v == 0xFF0000FFu;
  CHECK(blue == 8 * 20);
  s.d().destroy_command_buffer(c);
  // 32-bit indices with a base vertex: the same quad from indices 1 to 4 less one.
  g::IBuffer* ib32 = s.d().create_buffer(24, g::kBufferIndex);
  CHECK(ib32 != nullptr);
  if (!ib32) return;
  const uint32_t idx32[6] = {1, 2, 3, 3, 2, 4};
  CHECK(ib32->map().copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(idx32), sizeof(idx32))));
  ib32->unmap();
  const float green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
  c = s.d().create_command_buffer();
  c->begin();
  c->begin_render_pass(pass_of(rt));
  c->bind_pipeline(p);
  c->bind_vertex_buffer(vb);
  c->bind_index_buffer(ib32, g::IndexType::Uint32);
  c->push_constants(green, sizeof(green));
  c->draw_indexed(6, 0, -1);
  c->end_render_pass();
  c->end();
  CHECK(s.d().submit(c));
  CHECK(s.m().error == nullptr);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  uint32_t greens = 0;
  for (uint32_t v : px) greens += v == 0xFF00FF00u;
  CHECK(greens == 32 * 32);
  s.d().destroy_command_buffer(c);
}

void test_texture() {
  Stack s;
  g::IImage* rt = make_target(s.d(), 16, 16);
  g::IImage* tex = make_target(s.d(), 16, 16, g::Format::R8G8B8A8Unorm, g::kImageSampled | g::kImageColorAttachment);
  g::IPipeline* p = color_pipeline(s.d(), kTexFs, false, g::CullMode::None, false, 1);
  CHECK(rt && tex && p);
  if (!rt || !tex || !p) return;
  const Vtx v[3] = {{-1, -1, 0, 1, 0.25f, 0.5f, 0, 1}, {-1, 3, 0, 1, 0.25f, 0.5f, 0, 1}, {3, -1, 0, 1, 0.25f, 0.5f, 0, 1}};
  g::IBuffer* vb = make_vertices(s.d(), v, 3);
  g::SamplerDesc sd;
  sd.filter = g::Filter::Linear;
  sd.address_u = g::AddressMode::ClampToEdge;
  sd.address_v = g::AddressMode::MirrorRepeat;
  const auto record = [&](g::IImage* target, bool bind) {
    g::ICommandBuffer* c = s.d().create_command_buffer();
    c->begin();
    c->begin_render_pass(pass_of(target));
    c->bind_pipeline(p);
    c->bind_vertex_buffer(vb);
    if (bind) c->bind_texture(0, tex, sd);
    c->draw(3);
    c->end_render_pass();
    c->end();
    const bool ok = s.d().submit(c);
    s.d().destroy_command_buffer(c);
    return ok;
  };
  CHECK(record(rt, true));
  CHECK(s.m().error == nullptr);
  CHECK(!s.m().samples.empty());
  IntelXe2GdImage* t = static_cast<IntelXe2GdImage*>(tex);
  if (!s.m().samples.empty()) {
    const fake_intel_xe2_3d::SampleRecord& rec = s.m().samples[0];
    CHECK(rec.bti == 8 && rec.sampler == 0);
    CHECK(rec.address == t->gpu() && rec.format == fake_intel_xe2_3d::kFmtR8G8B8A8Unorm && rec.width == 16 && rec.height == 16);
    CHECK(rec.surface_type == 1 && rec.tile_mode == 3 && rec.pitch == t->layout().row_pitch);
    CHECK(rec.min_filter == 1 && rec.mag_filter == 1 && rec.mip_filter == 0);
    CHECK(rec.address_x == 2 /* CLAMP */ && rec.address_y == 1 /* MIRROR */);
  }
  // The model's sampler answers the coordinates: the target shows (u, v, 0, 0) of the vertices (alpha 0 for a 2D sample).
  std::vector<uint32_t> px(16 * 16);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(near_rgb(pixel(px, 16, 3, 3), 0x00408000u));
  // An unbound texture unit is refused; so is sampling the target being drawn.
  CHECK(!record(rt, false) && s.d().failure() == Xe2GdFailure::TextureRefused);
  CHECK(!record(tex, true) && s.d().failure() == Xe2GdFailure::TextureRefused);
  // A border colour is refused when the draw is written.
  sd.address_u = g::AddressMode::ClampToBorder;
  CHECK(!record(rt, true) && s.d().failure() == Xe2GdFailure::TextureRefused);
  sd.address_u = g::AddressMode::Repeat;
  CHECK(record(rt, true));
}

void test_refusals() {
  Stack s;
  CHECK(s.status == Xe2RenderStatus::Ok);
  const g::DeviceInfo info = s.d().info();
  CHECK(info.kind == g::DeviceKind::Gpu && info.accelerated && info.features == 0 && info.max_push_constant_bytes == 128);
  CHECK(info.limits.texture_units == 16 && info.limits.vertex_buffers == 1);
  // Images the device does not make.
  CHECK(make_target(s.d(), 0, 4) == nullptr);
  CHECK(make_target(s.d(), 16385, 4) == nullptr);
  CHECK(make_target(s.d(), 4, 4, g::Format::R32G32B32A32Float) == nullptr);
  g::ImageDesc d;
  d.extent = {8, 8};
  d.mip_levels = 2;
  CHECK(s.d().create_image(d) == nullptr);
  d.mip_levels = 1;
  d.samples = 4;
  CHECK(s.d().create_image(d) == nullptr);
  d.samples = 1;
  d.format = g::Format::D32Float;
  d.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(s.d().create_image(d) == nullptr);
  d.usage = g::kImageDepthAttachment;
  d.stencil = true;
  CHECK(s.d().create_image(d) == nullptr);
  CHECK(s.d().create_buffer(0, g::kBufferVertex) == nullptr);
  // Shaders that do not compile, pipelines the device cannot build.
  g::ShaderModuleDesc bad;
  bad.stage = g::ShaderStage::Vertex;
  bad.tgsi = "VERT\nBOGUS\nEND\n";
  CHECK(s.d().create_shader_module(bad) == nullptr);
  bad.tgsi = nullptr;
  CHECK(s.d().create_shader_module(bad) == nullptr);
  bad.stage = g::ShaderStage::Compute;
  bad.tgsi = "COMP\nEND\n";
  CHECK(s.d().create_shader_module(bad) == nullptr);
  g::GraphicsPipelineDesc pd;
  CHECK(s.d().create_graphics_pipeline(pd) == nullptr);
  g::ShaderModuleDesc vsd;
  vsd.stage = g::ShaderStage::Vertex;
  vsd.tgsi = kColorVs;
  g::ShaderModuleDesc fsd;
  fsd.stage = g::ShaderStage::Fragment;
  fsd.tgsi = kTexFs;
  pd.vertex_shader = s.d().create_shader_module(vsd);
  pd.fragment_shader = s.d().create_shader_module(fsd);
  pd.vertex_stride = 32;
  pd.attributes[0] = {0, g::VertexFormat::Float4, 0};
  pd.attribute_count = 1;
  pd.texture_count = 0;   // samples unit 0 that the pipeline does not declare
  CHECK(s.d().create_graphics_pipeline(pd) == nullptr);
  pd.texture_count = 1;
  pd.attributes[0].per_instance = true;
  CHECK(s.d().create_graphics_pipeline(pd) == nullptr);
  pd.attributes[0].per_instance = false;
  pd.attributes[0].slot = 1;
  CHECK(s.d().create_graphics_pipeline(pd) == nullptr);
  pd.attributes[0].slot = 0;
  pd.attributes[0].offset = 20;   // past the stride
  CHECK(s.d().create_graphics_pipeline(pd) == nullptr);
  pd.attributes[0].offset = 0;
  pd.attributes[0].format = g::VertexFormat::Unorm8x4;   // not a float format
  CHECK(s.d().create_graphics_pipeline(pd) == nullptr);
  pd.attributes[0].format = g::VertexFormat::Float4;
  pd.stream_output_count = 1;
  CHECK(s.d().create_graphics_pipeline(pd) == nullptr);
  pd.stream_output_count = 0;
  g::IPipeline* ok = s.d().create_graphics_pipeline(pd);
  CHECK(ok != nullptr);
  pd.vertex_shader = pd.fragment_shader;   // a fragment module as the vertex stage
  CHECK(s.d().create_graphics_pipeline(pd) == nullptr);

  // Commands: draws outside a pass, a pass without targets, lines, compute, a pass that never ends.
  g::IImage* rt = make_target(s.d(), 16, 16);
  g::IPipeline* p = color_pipeline(s.d());
  CHECK(rt && p);
  if (!rt || !p) return;
  g::IBuffer* vb = make_vertices(s.d(), kTriangle, 3);
  const auto run = [&](auto&& record) {
    g::ICommandBuffer* c = s.d().create_command_buffer();
    c->begin();
    record(c);
    c->end();
    const bool ok2 = s.d().submit(c);
    s.d().destroy_command_buffer(c);
    return ok2;
  };
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->bind_pipeline(p);
    c->draw(3);
  }) && s.d().failure() == Xe2GdFailure::BadPass);
  CHECK(!run([&](g::ICommandBuffer* c) {
    g::RenderPassBegin e;
    c->begin_render_pass(e);
    c->end_render_pass();
  }) && s.d().failure() == Xe2GdFailure::BadPass);
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->begin_render_pass(pass_of(rt));
    c->bind_pipeline(p);
    c->bind_vertex_buffer(vb);
    c->set_primitive_topology(g::PrimitiveTopology::LineList);
    c->draw(2);
    c->end_render_pass();
  }) && s.d().failure() == Xe2GdFailure::Unsupported);
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->begin_render_pass(pass_of(rt));
    c->draw(3);
    c->end_render_pass();
  }) && s.d().failure() == Xe2GdFailure::BadDraw);
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->begin_render_pass(pass_of(rt));
    c->bind_pipeline(p);
    c->draw(3);   // no vertex buffer
    c->end_render_pass();
  }) && s.d().failure() == Xe2GdFailure::BadDraw);
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->begin_render_pass(pass_of(rt));
    c->end_render_pass();
    c->dispatch(1, 1, 1);
  }) && s.d().failure() == Xe2GdFailure::Unsupported);
  CHECK(!run([&](g::ICommandBuffer* c) {
    c->begin_render_pass(pass_of(rt));
    // a pass that never ends
  }) && s.d().failure() == Xe2GdFailure::BadPass);
  CHECK(!s.d().submit(nullptr) && s.d().failure() == Xe2GdFailure::NotRecorded);
  CHECK(!s.d().present(rt));
  CHECK(s.m().error == nullptr);
  // The GPU not finishing a batch: reported, the queue is replaced, and the device keeps working.
  s.m().fail_batch = static_cast<int>(s.m().batches);
  g_quiet = true;
  CHECK(!draw_triangle(s, rt, kTriangle, 3, p));
  g_quiet = false;
  CHECK(s.d().failure() == Xe2GdFailure::BatchFailed && s.d().last_status() != Xe2RenderStatus::Ok);
  CHECK(draw_triangle(s, rt, kTriangle, 3, p));
  CHECK(s.queue.queues_replaced() >= 1);
  std::vector<uint32_t> px(16 * 16);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())) && pixel(px, 16, 1, 14) == 0xFF00FF00u);
  CHECK(s.m().error == nullptr);
}

// Many draws in a small batch: more than one batch, each starting with its own state.
void test_batch_split() {
  Stack s(lunar_lake(), true, 2048);
  CHECK(s.status == Xe2RenderStatus::Ok);
  g::IImage* rt = make_target(s.d(), 16, 16);
  g::IPipeline* p = color_pipeline(s.d());
  g::IBuffer* vb = make_vertices(s.d(), kTriangle, 3);
  CHECK(rt && p && vb);
  if (!rt || !p || !vb) return;
  g::ICommandBuffer* c = s.d().create_command_buffer();
  c->begin();
  c->begin_render_pass(pass_of(rt));
  c->bind_pipeline(p);
  c->bind_vertex_buffer(vb);
  for (uint32_t i = 0; i < 20; ++i) c->draw(3);
  c->end_render_pass();
  c->end();
  const uint64_t before = s.d().batches_submitted();
  CHECK(s.d().submit(c));
  CHECK(s.m().error == nullptr);
  CHECK(s.d().batches_submitted() - before >= 3);
  CHECK(s.m().draws == 21 && s.m().longest_batch <= 2049);
  std::vector<uint32_t> px(16 * 16);
  CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(pixel(px, 16, 1, 14) == 0xFF00FF00u && pixel(px, 16, 14, 1) == 0xFFFF0000u);
  s.d().destroy_command_buffer(c);
}

// One device's life: initialize, a target, a pipeline, a triangle drawn and read back, then destroyed. True when every step worked.
bool device_life(Stack& s, bool fail, uint32_t n) {
  IntelXe2GraphicsDevice d(s.rig.arena, s.queue, s.rig.identity, Xe2GdConfig());
  if (fail) s.rig.arena.fail_after(n);
  bool ok = d.initialize() == Xe2RenderStatus::Ok;
  g::IImage* rt = ok ? make_target(d, 64, 64) : nullptr;
  g::IPipeline* p = rt ? color_pipeline(d) : nullptr;
  g::IBuffer* vb = p ? make_vertices(d, kTriangle, 3) : nullptr;
  g::ICommandBuffer* c = vb ? d.create_command_buffer() : nullptr;
  if (c) {
    c->begin();
    c->begin_render_pass(pass_of(rt));
    c->bind_pipeline(p);
    c->bind_vertex_buffer(vb);
    c->draw(3);
    c->end_render_pass();
    c->end();
  }
  ok = ok && c && d.submit(c);
  std::vector<uint32_t> px(64 * 64);
  ok = ok && rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size()));
  s.rig.arena.clear_failures();
  if (ok) CHECK(pixel(px, 64, 2, 60) == 0xFF00FF00u);
  return ok;
}

// Memory running out at every allocation from initialize() through a draw and its read-back: refused cleanly, nothing left behind.
// The backend's containers keep the capacity they grew to, so one device's life without failures comes first, then the count.
void test_out_of_memory() {
  uint32_t completed_at = 0;
  g_quiet = true;
  for (uint32_t n = 0; n < 600; ++n) {
    Stack s(lunar_lake(), false);
    if (!s.queue_ok) continue;
    CHECK(device_life(s, false, 0));
    s.rig.settle();
    const uint64_t device_before = s.rig.arena.live_device_allocations(), heap_before = s.rig.arena.live_heap_allocations();
    const bool all = device_life(s, true, n);
    CHECK(s.m().error == nullptr);
    s.rig.settle();
    CHECK(s.rig.arena.live_device_allocations() == device_before);
    CHECK(s.rig.arena.live_heap_allocations() == heap_before);
    if (s.rig.arena.live_heap_allocations() != heap_before || s.rig.arena.live_device_allocations() != device_before)
      printf("  n %u: heap %llu -> %llu, device %llu -> %llu\n", n, (unsigned long long)heap_before, (unsigned long long)s.rig.arena.live_heap_allocations(),
             (unsigned long long)device_before, (unsigned long long)s.rig.arena.live_device_allocations());
    if (all) {
      completed_at = n;
      break;
    }
  }
  g_quiet = false;
  CHECK(completed_at > 10);
}

// The URB split (11.5): the vertex entries after the 32 KiB of push constants, a multiple of 8, within the stage's limits.
void test_urb() {
  const Optional<Xe2GdUrb> a = xe2_gd_urb(RenderGeneration::Xe2, 768, 18);
  CHECK(a.has_value());
  if (a) {
    CHECK(a->vs_start == 4 && a->vs_entry_size == 4 && a->vs_entries % 8 == 0 && a->vs_entries > 0);
    CHECK(uint64_t{a->vs_entries} * (a->vs_entry_size + 1) * 64 <= (768 - 32) * 1024ull);
    CHECK(a->vs_entries <= urb_limits(RenderGeneration::Xe2, UrbStage::Vertex).max_entries);
  }
  const Optional<Xe2GdUrb> b = xe2_gd_urb(RenderGeneration::Xe3, 600, 18);
  CHECK(b.has_value() && b->vs_start == 4);
  CHECK(!xe2_gd_urb(RenderGeneration::Xe2, 32, 18).has_value());   // nothing left after the push constants
  CHECK(!xe2_gd_urb(RenderGeneration::Xe2, 768, 0).has_value());
  CHECK(!xe2_gd_urb(RenderGeneration::Xe2, 33, 18).has_value());   // fewer entries than the stage's minimum
  Stack s;
  CHECK(s.status == Xe2RenderStatus::Ok && s.d().urb().vs_entries == a->vs_entries);
  // A device over a queue that is not ready refuses to start.
  Rig r(lunar_lake(), 2000);
  IntelXe2RenderQueue q(r.arena, *r.be, r.time, queue_config());
  IntelXe2GraphicsDevice d(r.arena, q, r.identity, Xe2GdConfig());
  CHECK(d.initialize() == Xe2RenderStatus::NotReady && !d.ready());
  CHECK(d.create_image(g::ImageDesc()) == nullptr && d.create_command_buffer() == nullptr);
}

// IntelXe2Graphics: the queue and the device over the backend, as the instance makes them for graphics_device().
void test_graphics_owner() {
  {
    // Twice: the second life must give back everything it took (the backend's containers keep the capacity the first grew).
    Rig rig(lunar_lake(), 2000);
    auto life = [&rig] {
      IntelXe2Graphics owner;
      CHECK(owner.device() == nullptr && owner.queue() == nullptr);
      Xe2GraphicsOptions o;
      o.poll_backend = true;
      CHECK(owner.attach(rig.arena, *rig.be, rig.time, rig.identity, o) == Xe2RenderStatus::Ok);
      CHECK(owner.device() != nullptr && owner.queue() != nullptr && owner.device()->ready() && owner.queue()->ready());
      CHECK(owner.attach(rig.arena, *rig.be, rig.time, rig.identity, o) == Xe2RenderStatus::Ok);   // again: the same device
      // The batch object is mapped in the queue's VM (seen through the page walker).
      if (owner.queue()) {
        const Xe2Walk w = rig.walk(owner.queue()->vm_token(), owner.queue()->batch_address());
        CHECK(w.kind == Xe2Walk::Page);
      }
      if (owner.device() && owner.queue()) {
        eu::DeviceTraits traits = *hardware::intel_xe2::eu_device_traits(rig.identity);
        Model model(rig.arena, rig.root(owner.queue()->vm_token()), traits);
        model.attach(rig.primary.engine);
        IntelXe2GraphicsDevice& d = *owner.device();
        g::IImage* rt = make_target(d, 64, 64);
        g::IPipeline* p = rt ? color_pipeline(d) : nullptr;
        g::IBuffer* vb = p ? make_vertices(d, kTriangle, 3) : nullptr;
        g::ICommandBuffer* c = vb ? d.create_command_buffer() : nullptr;
        CHECK(c != nullptr);
        if (c) {
          c->begin();
          c->begin_render_pass(pass_of(rt));
          c->bind_pipeline(p);
          c->bind_vertex_buffer(vb);
          c->draw(3);
          c->end_render_pass();
          c->end();
          CHECK(d.submit(c) && model.error == nullptr);
          std::vector<uint32_t> px(64 * 64);
          CHECK(rt->read_pixels(ArrayView<uint32_t>(px.data(), px.size())) && pixel(px, 64, 2, 60) == 0xFF00FF00u);
        }
        owner.detach();
        Model::detach(rig.primary.engine);
      }
      CHECK(owner.device() == nullptr && owner.queue() == nullptr);
    };
    life();
    rig.settle();
    const uint64_t device_before = rig.arena.live_device_allocations(), heap_before = rig.arena.live_heap_allocations();
    life();
    rig.settle();
    CHECK(rig.arena.live_device_allocations() == device_before && rig.arena.live_heap_allocations() == heap_before);
  }
  {
    // Crescent Island has no render engine (1.3): no 3D device, nothing made.
    Part ci;
    ci.device = 0x674C;
    ci.graphics = 3511;
    ci.media = 3503;
    Rig rig(ci, 2000);
    IntelXe2Graphics owner;
    CHECK(owner.attach(rig.arena, *rig.be, rig.time, rig.identity) == Xe2RenderStatus::NotReady && owner.device() == nullptr);
  }
  {
    // Memory running out at each allocation of attach(): refused, nothing left behind, until it succeeds.
    bool done = false;
    g_quiet = true;
    for (uint32_t n = 0; n < 400 && !done; ++n) {
      Rig rig(lunar_lake(), 2000);
      {
        // One attachment without failures first (the backend's containers keep the capacity they grew to).
        IntelXe2Graphics warm;
        Xe2GraphicsOptions o;
        o.poll_backend = true;
        CHECK(warm.attach(rig.arena, *rig.be, rig.time, rig.identity, o) == Xe2RenderStatus::Ok);
      }
      rig.settle();
      const uint64_t device_before = rig.arena.live_device_allocations(), heap_before = rig.arena.live_heap_allocations();
      IntelXe2Graphics owner;
      Xe2GraphicsOptions o;
      o.poll_backend = true;
      rig.arena.fail_after(n);
      const Xe2RenderStatus st = owner.attach(rig.arena, *rig.be, rig.time, rig.identity, o);
      rig.arena.clear_failures();
      if (st == Xe2RenderStatus::Ok) {
        done = true;
        CHECK(n > 3);
      } else {
        CHECK(owner.device() == nullptr && owner.queue() == nullptr);
      }
      owner.detach();
      rig.settle();
      CHECK(rig.arena.live_device_allocations() == device_before && rig.arena.live_heap_allocations() == heap_before);
    }
    g_quiet = false;
    CHECK(done);
  }
}

void test_names() {
  CHECK(strcmp(xe2_gd_failure_name(Xe2GdFailure::None), "none") == 0);
  CHECK(strcmp(xe2_gd_failure_name(Xe2GdFailure::BatchFailed), "batch failed") == 0);
  CHECK(strcmp(xe2_gd_failure_name(static_cast<Xe2GdFailure>(99)), "?") == 0);
  // The model's Tile4 order: the first 16 bytes of a row, then the next rows of the column, then the next 16 bytes.
  CHECK(fake_intel_xe2_3d::tile4(0, 0, 512) == 0 && fake_intel_xe2_3d::tile4(15, 0, 512) == 15 && fake_intel_xe2_3d::tile4(0, 1, 512) == 16);
  CHECK(fake_intel_xe2_3d::tile4(0, 4, 512) == 256 && fake_intel_xe2_3d::tile4(128, 0, 512) == 4096 && fake_intel_xe2_3d::tile4(0, 32, 512) == 4 * 4096);
}

}  // namespace

int main() {
  test_names();
  test_urb();
  test_triangle();
  test_gradient();
  test_depth_cull_blend();
  test_constants_indices_scissor();
  test_texture();
  test_refusals();
  test_batch_split();
  test_out_of_memory();
  test_graphics_owner();
  if (g_failed) {
    printf("IntelXe2GraphicsDeviceTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelXe2GraphicsDeviceTest: all passed\n");
  return 0;
}
