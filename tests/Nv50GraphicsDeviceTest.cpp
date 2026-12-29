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

// Nv50GraphicsDevice (G4) on the device model of tests/FakeNv50Gpu.hpp: bring-up of the channel, images that round-trip through M2MF,
// a cleared and drawn pass whose methods the model checks against the generated method tables, index-buffer draws, textures, the
// pushbuffer spill, present by 2D blit, suspend / resume, and the refusals and failures (timeout, faulted channel, exhausted memory).
#include <stdio.h>
#include <string.h>
#include "FakeNv50Check.hpp"
#include "FakeNv50Gpu.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Device.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50GraphicsDevice.hpp"

using namespace hardware::nv_nv50;
using nv50test::FakeNv50Board;
using nv50test::FakeNv50Gpu;
namespace g = graphics;
namespace d3 = hardware::nv_nv50::mthd_d3;

namespace {

const char* const kVertex =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "DCL CONST[0]\n"
    "ADD OUT[0], IN[0], CONST[0]\n"
    "MOV OUT[1], IN[1]\n"
    "END\n";
const char* const kFragment =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "MOV OUT[0], IN[0]\n"
    "END\n";
const char* const kTextured =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "TEX OUT[0], IN[0], SAMP[0], 2D\n"
    "END\n";

struct Rig {
  explicit Rig(uint16_t chipset, Nv50GdConfig gd_config = Nv50GdConfig{})
      : board(chipset), device(board.arena, board.bar0, board.time, board.vram), gd(board.arena, device, board.time, gd_config),
        config(gd_config) {}
  bool start() {
    Nv50DeviceConfig c;
    c.pci_device_id = FakeNv50Board::default_device(board.chipset);
    c.bar1_bytes = nv50test::kBar1Bytes;
    c.bar3_bytes = nv50test::kBar3Bytes;
    if (!device.start(c)) return false;
    const Nv50Chip& chip = device.chip();
    const Nv50GfxClasses cls = nv50_gfx_classes(chip);
    // The model learns the handles the device uses (its RAMHT is the fifo's; the model only needs handle to class).
    gpu = std::make_unique<FakeNv50Gpu>(
        board, device.memfifo().first_channel,
        [this] {
          FakeNv50Gpu::Ring r;
          r.block = device.fifo()->instance_block(gd.channel()).address;
          r.ib_va = gd.ib_va();
          r.entries = config.ib_entries;
          return r;
        },
        std::map<uint32_t, uint16_t>{{kNv50GdHandleM2mf, cls.m2mf}, {kNv50GdHandle2d, cls.two_d}, {kNv50GdHandle3d, cls.three_d}});
    const bool ok = gd.initialize();
    if (!ok) printf("initialize %#x: %s (%s, %s)\n", board.chipset, gd.status(), nv50_gd_failure_name(gd.failure()), gd.last_message());
    return ok;
  }
  FakeNv50Board board;
  Nv50Device device;
  Nv50GraphicsDevice gd;
  Nv50GdConfig config;
  std::unique_ptr<FakeNv50Gpu> gpu;
};

g::ImageDesc colour(uint32_t w, uint32_t h, g::Format f = g::Format::B8G8R8A8Unorm, uint32_t usage = g::kImageColorAttachment | g::kImageSampled) {
  g::ImageDesc d;
  d.extent = {w, h};
  d.format = f;
  d.usage = usage;
  return d;
}

struct Pipeline {
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* fs = nullptr;
  g::IPipeline* pipeline = nullptr;
};
Pipeline make_pipeline(Nv50GraphicsDevice& gd, const char* fragment = kFragment, uint32_t textures = 0) {
  Pipeline p;
  g::ShaderModuleDesc v;
  v.stage = g::ShaderStage::Vertex;
  v.tgsi = kVertex;
  g::ShaderModuleDesc f;
  f.stage = g::ShaderStage::Fragment;
  f.tgsi = fragment;
  p.vs = gd.create_shader_module(v);
  p.fs = gd.create_shader_module(f);
  if (!p.vs || !p.fs) {
    printf("module: %s\n", gd.last_message());
    return p;
  }
  g::GraphicsPipelineDesc d;
  d.vertex_shader = p.vs;
  d.fragment_shader = p.fs;
  d.vertex_stride = 32;
  d.attributes[0] = {0, g::VertexFormat::Float4, 0};
  d.attributes[1] = {1, g::VertexFormat::Float4, 16};
  d.attribute_count = 2;
  d.varying_count = 1;
  d.texture_count = textures;
  d.cull_mode = g::CullMode::Back;
  d.depth_test = true;
  d.depth_write = true;
  d.front_face = g::FrontFace::CounterClockwise;
  p.pipeline = gd.create_graphics_pipeline(d);
  if (!p.pipeline) printf("pipeline: %s\n", gd.last_message());
  return p;
}

uint32_t bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

// Bring-up: the channel runs the initial state to its fence; the objects are bound; nothing illegal.
void bring_up(uint16_t chipset) {
  Rig r(chipset);
  CHECK(r.start());
  CHECK(r.gd.ready() && r.gd.fences_waited() == 1 && r.gd.sequence() == 1);
  CHECK(r.gpu->illegal == 0 && r.gpu->unbound == 0 && r.gpu->faults == 0 && r.gpu->reports == 1);
  CHECK(r.gpu->get(3, 0) == kNv50GdHandle3d && r.gpu->get(4, 0) == kNv50GdHandle2d && r.gpu->get(5, 0) == kNv50GdHandleM2mf);
  CHECK(r.gpu->get(3, d3::VP_ADDRESS_HIGH) == static_cast<uint32_t>(r.gd.code_va() >> 32));
  // The fence report landed where the device waits for it.
  CHECK(r.gpu->read32(r.gd.fence_va()) == 1);
  const g::DeviceInfo info = r.gd.info();
  CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu && info.max_push_constant_bytes == 4096 && info.limits.texture_units == 16);
  r.gd.shutdown();
  CHECK(!r.gd.ready());
}

// Images: allocated in VRAM, tiled; written and read back through M2MF; RGBA swaps red and blue in memory.
void images(uint16_t chipset) {
  Rig r(chipset);
  CHECK(r.start());
  for (const g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
    g::IImage* image = r.gd.create_image(colour(37, 19, f));
    CHECK(image != nullptr);
    if (!image) printf("image: %s; VRAM %#llx heap %#llx+%#llx instance %#llx\n", r.gd.last_message(), (unsigned long long)r.device.fb().vram.size,
                       (unsigned long long)r.device.fb().vram.heaps[0].start, (unsigned long long)r.device.fb().vram.heaps[0].bytes,
                       (unsigned long long)r.device.instmem()->config().heap_address);
    if (!image) continue;
    const auto* nv = static_cast<const Nv50GdImage*>(image);
    CHECK(nv->kind() == 0x70 && nv->pitch() == 192 && (nv->vram_offset() & 0xffff) == 0);
    std::vector<uint32_t> in(37 * 19), out(37 * 19, 0);
    for (size_t i = 0; i < in.size(); ++i) in[i] = 0x01020304u * static_cast<uint32_t>(i + 1) ^ 0xa5000000u;
    CHECK(image->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
    CHECK(image->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
    CHECK(in == out);
    // The bytes in VRAM: pixel (5, 7), tiled (9.6), in the format's order.
    const uint64_t at = r.gpu->tiled(nv->va(), nv->pitch(), 19, nv->tile_mode(), 5 * 4, 7);
    const uint32_t word = r.gpu->read32(at), want = in[7 * 37 + 5];
    CHECK(word == (f == g::Format::B8G8R8A8Unorm ? want : ((want & 0xff00ff00u) | ((want >> 16) & 0xff) | ((want & 0xff) << 16))));
    // Wrong sizes are refused.
    CHECK(!image->read_pixels(ArrayView<uint32_t>(out.data(), out.size() - 1)));
    r.gd.destroy_image(image);
  }
  CHECK(r.gpu->illegal == 0 && r.gpu->faults == 0);
  // Refusals: formats, mips, layers, samples, stencil, sizes, present usage on RGBA.
  CHECK(r.gd.create_image(colour(16, 16, g::Format::R8Unorm)) == nullptr);
  g::ImageDesc mip = colour(16, 16);
  mip.mip_levels = 2;
  CHECK(r.gd.create_image(mip) == nullptr);
  g::ImageDesc ms = colour(16, 16);
  ms.samples = 4;
  CHECK(r.gd.create_image(ms) == nullptr);
  CHECK(r.gd.create_image(colour(8193, 4)) == nullptr);
  CHECK(r.gd.create_image(colour(0, 4)) == nullptr);
  CHECK(r.gd.create_image(colour(4, 4, g::Format::R8G8B8A8Unorm, g::kImagePresent)) == nullptr);
  g::ImageDesc depth = colour(16, 16, g::Format::D32Float, g::kImageDepthAttachment);
  g::IImage* z = r.gd.create_image(depth);
  CHECK(z != nullptr && static_cast<Nv50GdImage*>(z)->kind() == 0x40);
  std::vector<uint32_t> px(256);
  CHECK(z && !z->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));   // depth images are not read back
  depth.stencil = true;
  CHECK(r.gd.create_image(depth) == nullptr);
}

// A pass: clear, pipeline, vertex buffer, push constants, viewport, scissor, draw, indexed draw.
void draw_pass(uint16_t chipset) {
  Rig r(chipset);
  CHECK(r.start());
  g::IImage* target = r.gd.create_image(colour(64, 32));
  g::IImage* depth = r.gd.create_image(colour(64, 32, g::Format::D32Float, g::kImageDepthAttachment));
  Pipeline p = make_pipeline(r.gd);
  CHECK(target && depth && p.pipeline);
  if (!target || !depth || !p.pipeline) return;
  const auto* pl = static_cast<const Nv50GdPipeline*>(p.pipeline);
  // The programs are in the code buffer at their offsets.
  const auto* vs = static_cast<const Nv50GdShaderModule*>(p.vs);
  ConstByteView code = r.gd.code_memory();
  CHECK(code.size() >= kNv50CodeBufferBytes);
  CHECK(memcmp(code.data() + pl->vp_offset(), vs->binary().code.view().data(), 4) == 0 || pl->state().linked.relocate_vp);

  g::IBuffer* vb = r.gd.create_buffer(3 * 32, g::kBufferVertex);
  g::IBuffer* ib = r.gd.create_buffer(6 * 2, g::kBufferIndex);
  CHECK(vb && ib);
  if (!vb || !ib) return;
  const uint16_t indices[6] = {0, 1, 2, 2, 1, 0};
  memcpy(ib->map().data(), indices, sizeof(indices));
  ib->unmap();
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  CHECK(cb != nullptr);
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = target;
  pass.depth = depth;
  pass.clear_color_value = {1.0f, 0.5f, 0.0f, 1.0f};
  pass.clear_depth_value = 0.25f;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb, 0);
  const float constants[4] = {0.5f, -0.5f, 0, 0};
  cb->push_constants(constants, sizeof(constants));
  g::Viewport v;
  v.x = 8, v.y = 4, v.width = 32, v.height = 16;
  cb->set_viewport(v);
  cb->set_scissor({2, 3, 40, 20});
  cb->set_primitive_topology(g::PrimitiveTopology::TriangleList);
  cb->draw(3, 0, 2, 1);
  cb->bind_index_buffer(ib, g::IndexType::Uint16, 0);
  cb->draw_indexed(6, 0, 0);
  cb->end_render_pass();
  cb->end();
  const uint32_t fences = r.gd.fences_waited();
  CHECK(r.gd.submit(cb));
  if (r.gd.failure() != Nv50GdFailure::None) printf("submit: %s (%s)\n", nv50_gd_failure_name(r.gd.failure()), r.gd.last_message());
  CHECK(r.gd.fences_waited() == fences + 1);
  CHECK(r.gpu->illegal == 0 && r.gpu->faults == 0 && r.gpu->unbound == 0);
  // The clear filled the target with BGRA (0, 128, 255, 255) and the depth with 0.25.
  std::vector<uint32_t> px(64 * 32);
  CHECK(target->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(px[0] == 0xffff8000u && px[64 * 32 - 1] == 0xffff8000u);
  const auto* zi = static_cast<const Nv50GdImage*>(depth);
  CHECK(r.gpu->read32(r.gpu->tiled(zi->va(), zi->pitch(), 32, zi->tile_mode(), 4 * 10, 9)) == bits(0.25f));
  // Methods: framebuffer, viewport transform (scale w/2, translate x + w/2), clip rectangle, scissor (exclusive max), cull state.
  CHECK(r.gpu->get(3, d3::RT_FORMAT) == fmt::SURFACE_FORMAT_BGRA8_UNORM && r.gpu->get(3, d3::RT_HORIZ) == 64 && r.gpu->get(3, d3::RT_VERT) == 32);
  CHECK(r.gpu->get(3, d3::VIEWPORT_SCALE_X) == bits(16.0f) && r.gpu->get(3, d3::VIEWPORT_SCALE_X + 4) == bits(8.0f));
  CHECK(r.gpu->get(3, d3::VIEWPORT_TRANSLATE_X) == bits(24.0f) && r.gpu->get(3, d3::VIEWPORT_TRANSLATE_X + 4) == bits(12.0f));
  CHECK(r.gpu->get(3, d3::VIEWPORT_HORIZ) == ((32u << 16) | 8u) && r.gpu->get(3, d3::VIEWPORT_VERT) == ((16u << 16) | 4u));
  CHECK(r.gpu->get(3, d3::SCISSOR_HORIZ) == ((42u << 16) | 2u) && r.gpu->get(3, d3::SCISSOR_VERT) == ((23u << 16) | 3u));
  CHECK(r.gpu->get(3, d3::CULL_FACE_ENABLE) == 1 && r.gpu->get(3, d3::CULL_FACE) == d3::CULL_FACE_BACK &&
        r.gpu->get(3, d3::FRONT_FACE) == d3::FRONT_FACE_CW);
  CHECK(r.gpu->get(3, d3::COLOR_MASK) == 0x1111);
  CHECK(r.gpu->get(3, d3::DEPTH_TEST_ENABLE) == 1);
  // Two draws: one instanced (two instances, each its own BEGIN / END), one indexed through the IB.
  CHECK(r.gpu->begins == 3 && r.gpu->ends == 3);
  CHECK(r.gpu->get(3, d3::VERTEX_BUFFER_FIRST) == 0 && r.gpu->get(3, d3::VERTEX_BUFFER_COUNT) == 3);
  {
    const size_t first = r.gpu->find(3, d3::VB_INSTANCE_BASE);
    CHECK(first != SIZE_MAX && r.gpu->calls[first].data == 1);
  }
  CHECK(r.gpu->get(3, d3::VERTEX_ARRAY_START_HIGH) == static_cast<uint32_t>(static_cast<Nv50GdBuffer*>(vb)->va() >> 32));
  // The push constants reached c[1] (slot 123, the first of the uniform area, 7.5) through CB_DATA.
  CHECK(r.gpu->read32(r.gd.uniforms_va()) == bits(0.5f));
  CHECK(r.gpu->read32(r.gd.uniforms_va() + 4) == bits(-0.5f));
  // The indexed draw: the indices come from the buffer through a non-main IB entry, so the model saw none as methods.
  bool not_main = false;
  for (const bool b : r.gpu->ib_not_main) not_main |= b;
  CHECK(not_main || r.gpu->elements.size() == 6);
  r.gd.destroy_command_buffer(cb);
}

// Textures: TIC/TSC entries written, BIND_TIC/TSC and a flush; a texture of the pass's target is refused.
void textures(uint16_t chipset) {
  Rig r(chipset);
  CHECK(r.start());
  g::IImage* target = r.gd.create_image(colour(16, 16));
  g::IImage* tex = r.gd.create_image(colour(8, 8));
  Pipeline p = make_pipeline(r.gd, kTextured, 1);
  g::IBuffer* vb = r.gd.create_buffer(3 * 32, g::kBufferVertex);
  CHECK(target && tex && p.pipeline && vb);
  if (!target || !tex || !p.pipeline || !vb) return;
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  g::SamplerDesc s;
  s.filter = g::Filter::Linear;
  s.address_u = g::AddressMode::ClampToEdge;
  cb->begin();
  cb->bind_texture(0, tex, s);
  g::RenderPassBegin pass;
  pass.color = target;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(r.gd.submit(cb));
  CHECK(r.gpu->illegal == 0 && r.gpu->faults == 0);
  CHECK(r.gpu->count(3, d3::BIND_TIC + 8 * 2) == 1 && r.gpu->count(3, d3::BIND_TSC + 8 * 2) == 1 && r.gpu->count(3, d3::TIC_FLUSH) == 1 && r.gpu->count(3, d3::TEX_CACHE_CTL) == 0);
  ConstByteView table = r.gd.texture_memory();
  const uint32_t tic0 = table[0] | table[1] << 8 | table[2] << 16 | uint32_t{table[3]} << 24;
  CHECK((tic0 & 0x3f) == fmt::TIC_0_COMPONENTS_SIZES_A8B8G8R8);
  const uint32_t tsc0 = table[0x10000] | table[0x10001] << 8;
  CHECK((tsc0 & 7) == fmt::TSC_WRAP_CLAMP_TO_EDGE);
  // A draw without its texture, and a texture that is the pass's target, are refused.
  cb->begin();
  g::RenderPassBegin pass2;
  pass2.color = target;
  cb->begin_render_pass(pass2);
  cb->bind_texture(0, target, s);
  cb->end_render_pass();
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == Nv50GdFailure::BadPass);
  CHECK(r.gd.ready());
  // An anisotropic or comparing sampler is refused.
  s.max_anisotropy = 4;
  cb->begin();
  cb->bind_texture(0, tex, s);
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == Nv50GdFailure::TextureRefused);
}

// A small pushbuffer: a long submit spills through several fences and still runs every draw.
void spill() {
  Nv50GdConfig c;
  c.push_words = 1024;
  c.ib_entries = 16;
  Rig r(0x84, c);
  CHECK(r.start());
  g::IImage* target = r.gd.create_image(colour(16, 16));
  Pipeline p = make_pipeline(r.gd);
  g::IBuffer* vb = r.gd.create_buffer(3 * 32, g::kBufferVertex);
  CHECK(target && p.pipeline && vb);
  if (!target || !p.pipeline || !vb) return;
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = target;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb);
  for (int i = 0; i < 400; ++i) {
    const float k[4] = {static_cast<float>(i), 0, 0, 0};
    cb->push_constants(k, sizeof(k));
    cb->draw(3);
  }
  cb->end_render_pass();
  cb->end();
  const uint32_t before = r.gd.fences_waited();
  CHECK(r.gd.submit(cb));
  CHECK(r.gd.fences_waited() > before + 2);
  CHECK(r.gpu->begins == 400 && r.gpu->illegal == 0 && r.gpu->faults == 0);
}

// Present: a 2D blit into a linear BGRA surface in VRAM.
void present() {
  Rig r(0xa3);
  CHECK(r.start());
  g::IImage* image = r.gd.create_image(colour(20, 10, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImagePresent));
  CHECK(image != nullptr);
  if (!image) return;
  std::vector<uint32_t> in(200);
  for (size_t i = 0; i < in.size(); ++i) in[i] = 0xff000000u | static_cast<uint32_t>(i * 977);
  CHECK(image->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
  CHECK(!r.gd.present(image) && r.gd.failure() == Nv50GdFailure::BadPass);   // no surface yet
  Nv50GdPresentSurface s{0x100000, 128, 20, 10};
  CHECK(r.gd.set_present_surface(s));
  CHECK(r.gd.present(image));
  CHECK(r.gpu->blits == 1 && r.gpu->illegal == 0 && r.gpu->faults == 0);
  bool same = true;
  for (uint32_t y = 0; y < 10; ++y)
    for (uint32_t x = 0; x < 20; ++x) {
      uint32_t v;
      memcpy(&v, r.board.vram.data() + 0x100000 + y * 128 + x * 4, 4);
      same &= v == in[y * 20 + x];
    }
  CHECK(same);
  CHECK(!r.gd.set_present_surface(Nv50GdPresentSurface{0x100000, 60, 20, 10}));   // pitch not 64-aligned
}

// Suspend / resume: the images' contents survive a VRAM wipe.
void suspend_resume() {
  Rig r(0x50);
  CHECK(r.start());
  g::IImage* image = r.gd.create_image(colour(16, 16));
  std::vector<uint32_t> in(256), out(256);
  for (size_t i = 0; i < in.size(); ++i) in[i] = static_cast<uint32_t>(i * 0x01010101u);
  CHECK(image && image->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
  if (!image) return;
  CHECK(r.gd.suspend());
  const auto* nv = static_cast<const Nv50GdImage*>(image);
  memset(r.board.vram.data() + nv->vram_offset(), 0, nv->bytes());
  CHECK(r.gd.resume());
  CHECK(image->read_pixels(ArrayView<uint32_t>(out.data(), out.size())) && in == out);
}

// Failures: a GPU that never runs (fence timeout), a missing fence, refused pipelines and modules, unsupported commands.
void failures() {
  {
    Rig r(0x84);
    CHECK(r.start());
    r.gpu->stall = true;
    g::IImage* image = r.gd.create_image(colour(4, 4));
    std::vector<uint32_t> px(16);
    CHECK(image && !image->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
    CHECK(r.gd.failure() == Nv50GdFailure::GpuFailed);
    // Lost: everything after is refused, also when the GPU recovers.
    r.gpu->stall = false;
    CHECK(!r.gd.present(image) && r.gd.failure() == Nv50GdFailure::NotReady);
    r.gd.shutdown();
  }
  {
    Rig r(0xa0);
    CHECK(r.start());
    r.gpu->skip_fence = true;
    g::IImage* image = r.gd.create_image(colour(4, 4));
    std::vector<uint32_t> px(16);
    CHECK(image && !image->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
    CHECK(r.gd.failure() == Nv50GdFailure::GpuFailed && strstr(r.gd.last_message(), "fence") != nullptr);
  }
  {
    // A device that was never started: initialize refuses.
    FakeNv50Board board(0x84);
    Nv50Device device(board.arena, board.bar0, board.time, board.vram);
    Nv50GraphicsDevice gd(board.arena, device, board.time, Nv50GdConfig{});
    CHECK(!gd.initialize() && !gd.ready());
    CHECK(gd.create_buffer(16, g::kBufferVertex) == nullptr);
  }
  {
    Rig r(0x84);
    CHECK(r.start());
    // Modules: bad TGSI, a geometry stage, GL conventions.
    g::ShaderModuleDesc bad;
    bad.stage = g::ShaderStage::Vertex;
    bad.tgsi = "VERT\nNOPE\nEND\n";
    CHECK(r.gd.create_shader_module(bad) == nullptr);
    bad.stage = g::ShaderStage::Geometry;
    bad.tgsi = kVertex;
    CHECK(r.gd.create_shader_module(bad) == nullptr);
    bad.stage = g::ShaderStage::Vertex;
    bad.tgsi_gl = true;
    CHECK(r.gd.create_shader_module(bad) == nullptr);
    // Pipelines: stencil, a non-float attribute, an input without an attribute.
    Pipeline p = make_pipeline(r.gd);
    CHECK(p.pipeline != nullptr);
    g::GraphicsPipelineDesc d;
    d.vertex_shader = p.vs;
    d.fragment_shader = p.fs;
    d.vertex_stride = 32;
    d.attributes[0] = {0, g::VertexFormat::Float4, 0};
    d.attributes[1] = {1, g::VertexFormat::Float4, 16};
    d.attribute_count = 2;
    d.stencil.enable = true;
    CHECK(r.gd.create_graphics_pipeline(d) == nullptr);
    d.stencil.enable = false;
    d.attribute_count = 1;
    CHECK(r.gd.create_graphics_pipeline(d) == nullptr);
    d.attribute_count = 2;
    d.attributes[1].format = g::VertexFormat::Unorm8x4;
    CHECK(r.gd.create_graphics_pipeline(d) == nullptr);
    // Buffers: storage usage is refused.
    CHECK(r.gd.create_buffer(64, g::kBufferStorage) == nullptr);
    // A draw outside a pass, and an unsupported topology.
    g::ICommandBuffer* cb = r.gd.create_command_buffer();
    cb->begin();
    cb->draw(3);
    cb->end();
    CHECK(!r.gd.submit(cb) && r.gd.failure() == Nv50GdFailure::BadDraw);
    cb->begin();
    cb->set_primitive_topology(g::PrimitiveTopology::PatchList);
    cb->end();
    CHECK(!r.gd.submit(cb) && r.gd.failure() == Nv50GdFailure::Unsupported);
    // Foreign objects.
    CHECK(!r.gd.submit(nullptr) && r.gd.failure() == Nv50GdFailure::NotRecorded);
    CHECK(r.gd.ready());
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  for (const uint16_t chipset : {0x50, 0x84, 0xa0, 0xa3}) {
    bring_up(chipset);
    images(chipset);
    draw_pass(chipset);
    textures(chipset);
  }
  spill();
  present();
  suspend_resume();
  failures();
  return nv50test::report("Nv50GraphicsDeviceTest");
}
