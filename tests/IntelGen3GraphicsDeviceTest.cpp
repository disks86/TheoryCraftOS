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

// The 3D device of a Gen3 chip (IntelGen3GraphicsDevice, DriverArchitecture.md 4.3) drawing through GEM and the command streamer of
// FakeIntelGen3Board, whose batches FakeIntelGen3Render executes from docs/Hardware/Intel/Gen3.md 11: the device information, resources and
// their refusals, pixels in both channel orders and through mip levels, shader modules and pipelines and their refusals, clears, triangles
// with varyings, push constants, indices of both widths, depth, stencil, blending, write masks, culling, the scissor, textures with filters
// and address modes, lines and points, draws cut over several small batches, the failures of submit(), present() through the blitter, the
// device the instance offers (Gen3 only), and that the model saw no word it does not take.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelGen3Board.hpp"
#include "FakeIntelGen3Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Instance.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using drivertest::FakeIntelGen3Board;
using drivertest::FakeIntelGen3Render;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Rig {
  FakeIntelGen3Board board;
  driver::DriverRegistry registry;
  driver::DriverHost host;
  IntelGen3Instance* gen3 = nullptr;
  explicit Rig(uint16_t id) : board(id), host(registry, board.services()) {
    register_intel_gen3(registry);
    gen3 = static_cast<IntelGen3Instance*>(host.bind_pci(board.graphics()));
  }
  allocators::IAllocator& allocator() { return *board.services().allocator; }
};

// --- Shaders ---------------------------------------------------------------------------------------------------------------------------------------

// Attribute 0 the clip-space position (x, y, z; w = 1 unless the attribute has four components), attribute 1 the varying.
void vs_pass(const graphics::Vec4* a, const uint8_t*, graphics::ShaderIo* out) {
  out->position = a[0];
  out->varying[0] = a[1];
}
// The position scaled by w = 2 (the same picture; perspective-correct interpolation must still give the same varyings).
void vs_w2(const graphics::Vec4* a, const uint8_t*, graphics::ShaderIo* out) {
  out->position = {a[0].x * 2, a[0].y * 2, a[0].z * 2, 2};
  out->varying[0] = a[1];
}

constexpr const char* kVarying = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
constexpr const char* kConstant = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0..1]\n0: MOV OUT[0], CONST[1]\n1: END\n";
constexpr const char* kTextured =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";
constexpr const char* kColorInput = "FRAG\nDCL IN[0], COLOR, LINEAR\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
constexpr const char* kKill =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL TEMP[0]\nIMM[0] FLT32 { 0.5, 0.0, 0.0, 0.0 }\n"
    "0: ADD TEMP[0], IN[0].xxxx, -IMM[0].xxxx\n1: KILL_IF TEMP[0]\n2: MOV OUT[0], IN[0]\n3: END\n";

struct Vtx {
  float x, y, z, r, g, b, a;
};

uint32_t argb(float r, float g, float b, float a) {
  auto u = [](float v) { return static_cast<uint32_t>(lrintf((v < 0 ? 0 : v > 1 ? 1 : v) * 255.0f)); };
  return u(a) << 24 | u(r) << 16 | u(g) << 8 | u(b);
}

bool near(uint32_t got, uint32_t want, uint32_t tolerance = 2) {
  for (uint32_t s = 0; s < 32; s += 8) {
    const int32_t a = static_cast<int32_t>((got >> s) & 0xFF), b = static_cast<int32_t>((want >> s) & 0xFF);
    if ((a > b ? a - b : b - a) > static_cast<int32_t>(tolerance)) return false;
  }
  return true;
}

// Everything one test of drawing needs.
struct Scene {
  Rig& rig;
  IntelGen3GraphicsDevice& dev;
  FakeIntelGen3Render render;
  graphics::IShaderModule* vs = nullptr;
  graphics::IShaderModule* fs = nullptr;
  graphics::IShaderModule* vs2 = nullptr;
  bool expect_failure = false;   // draw() does not print the failure
  Scene(Rig& r, IntelGen3GraphicsDevice& d) : rig(r), dev(d), render(r.board.streamer) {
    graphics::ShaderModuleDesc v;
    v.stage = graphics::ShaderStage::Vertex;
    v.vertex_function = vs_pass;
    vs = dev.create_shader_module(v);
    v.vertex_function = vs_w2;
    vs2 = dev.create_shader_module(v);
    fs = fragment(kVarying);
    CHECK(vs && vs2 && fs);
  }
  ~Scene() {
    dev.destroy_shader_module(vs);
    dev.destroy_shader_module(vs2);
    dev.destroy_shader_module(fs);
  }
  graphics::IShaderModule* fragment(const char* tgsi) {
    graphics::ShaderModuleDesc f;
    f.stage = graphics::ShaderStage::Fragment;
    f.tgsi = tgsi;
    return dev.create_shader_module(f);
  }
  graphics::GraphicsPipelineDesc desc(graphics::IShaderModule* fragment_module = nullptr) const {
    graphics::GraphicsPipelineDesc d;
    d.vertex_shader = vs;
    d.fragment_shader = fragment_module ? fragment_module : fs;
    d.vertex_stride = sizeof(Vtx);
    d.attributes[0] = {0, graphics::VertexFormat::Float3, 0};
    d.attributes[1] = {1, graphics::VertexFormat::Float4, 12};
    d.attribute_count = 2;
    d.varying_count = 1;
    d.cull_mode = graphics::CullMode::None;
    return d;
  }
  graphics::IBuffer* buffer(const void* data, uint64_t size, uint32_t usage = graphics::kBufferVertex) {
    graphics::IBuffer* b = dev.create_buffer(size, usage);
    CHECK(b != nullptr);
    if (!b) return nullptr;
    ByteView view = b->map();
    CHECK(view.size() == size);
    if (view.size() == size) memcpy(view.data(), data, size);
    b->unmap();
    return b;
  }
  graphics::IImage* image(uint32_t w, uint32_t h, graphics::Format format = graphics::Format::B8G8R8A8Unorm,
                          uint32_t usage = graphics::kImageColorAttachment, bool stencil = false, uint32_t levels = 1) {
    graphics::ImageDesc d;
    d.extent = {w, h};
    d.format = format;
    d.usage = usage;
    d.stencil = stencil;
    d.mip_levels = levels;
    return dev.create_image(d);
  }
  std::vector<uint32_t> pixels(graphics::IImage* image) {
    std::vector<uint32_t> out(uint64_t{image->extent().width} * image->extent().height, 0xDEADBEEFu);
    CHECK(image->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
    return out;
  }
  // A full-target pass that clears to `clear` and draws `count` vertices of `vertices` with `pipeline`.
  bool draw(graphics::IImage* target, graphics::IImage* depth, graphics::IPipeline* pipeline, graphics::IBuffer* vertices, uint32_t count,
            uint32_t clear, bool clear_target = true) {
    graphics::ICommandBuffer* cb = dev.create_command_buffer();
    cb->begin();
    graphics::RenderPassBegin pass;
    pass.color = target;
    pass.depth = depth;
    pass.clear_color = clear_target;
    pass.clear_color_value = {((clear >> 16) & 0xFF) / 255.0f, ((clear >> 8) & 0xFF) / 255.0f, (clear & 0xFF) / 255.0f, (clear >> 24) / 255.0f};
    pass.clear_depth = clear_target;
    pass.clear_stencil = clear_target;
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(vertices);
    cb->draw(count);
    cb->end_render_pass();
    const bool ok = cb->end() && dev.submit(cb);
    if (!ok && !expect_failure) printf("  draw failed: %s (device line %u)\n", gd_failure_name(dev.failure()), dev.last_submit_failure());
    dev.destroy_command_buffer(cb);
    return ok;
  }
  void check_model() {
    for (const std::string& v : render.violations()) printf("  model: %s\n", v.c_str());
    CHECK(render.violations().empty());
    render.clear_violations();
  }
};

// --- Device information and resources ---------------------------------------------------------------------------------------------------------------

void test_info(IntelGen3GraphicsDevice& dev) {
  const graphics::DeviceInfo i = dev.info();
  CHECK(i.kind == graphics::DeviceKind::Gpu && i.accelerated);
  CHECK(dev.max_image_dimension() == 2048);
  CHECK((i.features & graphics::kFeatureBlendState) && (i.features & graphics::kFeatureLines) && (i.features & graphics::kFeatureAddressModes));
  CHECK((i.features & (graphics::kFeatureMultisample | graphics::kFeatureInstancing)) == 0);
  CHECK(i.features2 == 0 && i.features3 == 0 && i.features4 == 0 && i.sample_counts == 0);
  CHECK(i.limits.color_targets == 1 && i.limits.vertex_buffers == 1 && i.limits.stencil && i.limits.texture_units == 16 && i.limits.varyings == 8);
  CHECK(i.blend_constant && i.max_push_constant_bytes == kGdPushConstantBytes);
  CHECK(dev.buffers_in_place());
}

void test_resources(Scene& s) {
  IntelGen3GraphicsDevice& dev = s.dev;
  CHECK(dev.create_buffer(0, graphics::kBufferVertex) == nullptr);
  CHECK(dev.create_buffer(64, graphics::kBufferVertex | 0x80000000u) == nullptr);   // a use the device does not take
  graphics::IBuffer* b = dev.create_buffer(100, graphics::kBufferIndex);
  CHECK(b && b->size() == 100 && dev.gpu_address(b) != 0 && (dev.gpu_address(b) & 0xFFF) == 0);
  dev.destroy_buffer(b);
  dev.destroy_buffer(nullptr);

  // Images: sizes, formats and uses.
  CHECK(s.image(2049, 4) == nullptr && s.image(4, 2049) == nullptr && s.image(0, 4) == nullptr);
  CHECK(s.image(2048, 1) != nullptr);
  CHECK(s.image(8, 8, graphics::Format::D32Float, graphics::kImageSampled) == nullptr);   // depth: an attachment only
  CHECK(s.image(8, 8, graphics::Format::R8G8B8A8Unorm, graphics::kImagePresent | graphics::kImageColorAttachment) == nullptr);
  CHECK(s.image(8, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment, true) == nullptr);   // stencil on colour
  CHECK(s.image(8, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImageSampled, false, 2) == nullptr);
  CHECK(s.image(8, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled, false, 5) == nullptr);   // more levels than 8 x 8 has
  CHECK(s.image(8, 8, graphics::Format::R32Float) == nullptr);
  graphics::ImageDesc ms;
  ms.extent = {8, 8};
  ms.samples = 4;
  CHECK(dev.create_image(ms) == nullptr);

  // Pixels in both orders: read back as 0xAARRGGBB; in memory B, G, R, A or R, G, B, A.
  for (graphics::Format f : {graphics::Format::B8G8R8A8Unorm, graphics::Format::R8G8B8A8Unorm}) {
    graphics::IImage* img = s.image(5, 3, f, graphics::kImageSampled | graphics::kImageColorAttachment);
    CHECK(img != nullptr);
    if (!img) continue;
    std::vector<uint32_t> px(15);
    for (uint32_t i = 0; i < 15; ++i) px[i] = 0x80000000u | i * 0x010203u;
    CHECK(img->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
    CHECK(s.pixels(img) == px);
    // In memory: bytes B, G, R, A (B8G8R8A8) or R, G, B, A (R8G8B8A8) of the second pixel, 0x80010203.
    uint8_t* bytes = s.rig.board.streamer.translate(s.dev.gpu_address(img) + 4);
    CHECK(bytes != nullptr);
    if (bytes) {
      const bool rgba = f == graphics::Format::R8G8B8A8Unorm;
      CHECK(bytes[0] == (rgba ? 0x01 : 0x03) && bytes[1] == 0x02 && bytes[2] == (rgba ? 0x03 : 0x01) && bytes[3] == 0x80);
    }
    // write_rect into the middle.
    const uint32_t patch[2] = {0xFF112233u, 0xFF445566u};
    CHECK(img->write_rect({1, 1, 2, 1}, ArrayView<const uint32_t>(patch, 2), 2));
    const std::vector<uint32_t> after = s.pixels(img);
    CHECK(after[6] == 0xFF112233u && after[7] == 0xFF445566u && after[5] == px[5] && after[8] == px[8]);
    CHECK(!img->write_rect({4, 2, 2, 1}, ArrayView<const uint32_t>(patch, 2), 2));   // past the right edge
    CHECK(!img->write_pixels(ArrayView<const uint32_t>(px.data(), 14)));
    dev.destroy_image(img);
  }

  // Mip levels: written, read back, and generated by the box filter.
  graphics::IImage* mip = s.image(4, 4, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled, false, 3);
  CHECK(mip && mip->mip_levels() == 3);
  if (mip) {
    std::vector<uint32_t> l0(16, 0xFF00FF00u);
    for (uint32_t i = 0; i < 16; i += 2) l0[i] = 0xFF0000FFu;
    CHECK(mip->write_mip_pixels(0, ArrayView<const uint32_t>(l0.data(), l0.size())));
    const uint32_t l2 = 0xFFABCDEFu;
    CHECK(mip->write_mip_pixels(2, ArrayView<const uint32_t>(&l2, 1)));
    uint32_t back = 0;
    CHECK(mip->read_mip_pixels(2, ArrayView<uint32_t>(&back, 1)) && back == l2);
    CHECK(mip->generate_mipmaps());
    uint32_t l1[4] = {};
    CHECK(mip->read_mip_pixels(1, ArrayView<uint32_t>(l1, 4)));
    CHECK(near(l1[0], 0xFF008080u, 1) && near(l1[3], 0xFF008080u, 1));
    CHECK(!mip->read_mip_pixels(3, ArrayView<uint32_t>(l1, 4)));
    dev.destroy_image(mip);
  }
  graphics::IImage* depth = s.image(8, 8, graphics::Format::D32Float, graphics::kImageDepthAttachment, true);
  CHECK(depth != nullptr);
  uint32_t dummy[64];
  CHECK(depth && !depth->read_pixels(ArrayView<uint32_t>(dummy, 64)));
  dev.destroy_image(depth);
}

void test_modules_and_pipelines(Scene& s) {
  IntelGen3GraphicsDevice& dev = s.dev;
  graphics::ShaderModuleDesc v;
  v.stage = graphics::ShaderStage::Vertex;
  CHECK(dev.create_shader_module(v) == nullptr && *dev.last_message());   // no vertex function: no vertex hardware
  CHECK(s.fragment("FRAG\n0: BOGUS\n") == nullptr && *dev.last_message());
  CHECK(s.fragment("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n") == nullptr);
  graphics::ShaderModuleDesc g;
  g.stage = graphics::ShaderStage::Geometry;
  g.tgsi = kVarying;
  CHECK(dev.create_shader_module(g) == nullptr);

  graphics::GraphicsPipelineDesc d = s.desc();
  graphics::IPipeline* p = dev.create_graphics_pipeline(d);
  CHECK(p != nullptr && p->constant_bytes() == kGdPushConstantBytes);
  dev.destroy_pipeline(p);
  // Refusals: a COLOR input (no source), a varying past varying_count, dual-source blending, two targets, the wrong modules,
  // a texture unit past texture_count, integer attributes.
  graphics::IShaderModule* color_input = s.fragment(kColorInput);
  CHECK(color_input != nullptr);
  CHECK(dev.create_graphics_pipeline(s.desc(color_input)) == nullptr && *dev.last_message());
  d = s.desc();
  d.varying_count = 0;
  CHECK(dev.create_graphics_pipeline(d) == nullptr);
  d = s.desc();
  d.blend.custom = d.blend.enable = true;
  d.blend.src_color = graphics::BlendFactor::Src1Color;
  CHECK(dev.create_graphics_pipeline(d) == nullptr);
  d = s.desc();
  d.color_target_count = 2;
  CHECK(dev.create_graphics_pipeline(d) == nullptr);
  d = s.desc();
  d.vertex_shader = s.fs;
  CHECK(dev.create_graphics_pipeline(d) == nullptr);
  graphics::IShaderModule* textured = s.fragment(kTextured);
  CHECK(textured != nullptr);
  CHECK(dev.create_graphics_pipeline(s.desc(textured)) == nullptr);   // texture_count 0
  d = s.desc(textured);
  d.texture_count = 1;
  p = dev.create_graphics_pipeline(d);
  CHECK(p != nullptr);
  dev.destroy_pipeline(p);
  d = s.desc();
  d.attributes[1].format = graphics::VertexFormat::Uint8x4;
  CHECK(dev.create_graphics_pipeline(d) == nullptr);
  dev.destroy_shader_module(color_input);
  dev.destroy_shader_module(textured);
}

// --- Drawing -------------------------------------------------------------------------------------------------------------------------------------------

// A triangle covering the upper-left half of a 16 x 16 target, coloured from its varying; the clear elsewhere.
void test_triangle(Scene& s, graphics::Format format) {
  IntelGen3GraphicsDevice& dev = s.dev;
  graphics::IImage* target = s.image(16, 16, format);
  CHECK(target != nullptr);
  const Vtx tri[3] = {{-1, -1, 0.5f, 1, 0, 0, 1}, {1, -1, 0.5f, 1, 0, 0, 1}, {-1, 1, 0.5f, 1, 0, 0, 1}};
  graphics::IBuffer* vb = s.buffer(tri, sizeof tri);
  graphics::IPipeline* p = dev.create_graphics_pipeline(s.desc());
  CHECK(p != nullptr);
  const uint64_t before = dev.batches_submitted();
  CHECK(s.draw(target, nullptr, p, vb, 3, 0xFF0000FFu));
  CHECK(dev.batches_submitted() == before + 1 && dev.failure() == GdFailure::None);
  s.check_model();
  const std::vector<uint32_t> px = s.pixels(target);
  CHECK_EQ(px[0], 0xFFFF0000u);              // (0, 0): inside
  CHECK_EQ(px[15 * 16 + 15], 0xFF0000FFu);   // (15, 15): the clear
  CHECK_EQ(px[1 * 16 + 13], 0xFFFF0000u);    // (13, 1): x + y < 15
  CHECK_EQ(px[8 * 16 + 9], 0xFF0000FFu);     // (9, 8): x + y > 15
  // In memory: B8G8R8A8 keeps bytes B, G, R, A; R8G8B8A8 keeps R, G, B, A.
  uint32_t word = 0;
  const uint64_t address = dev.gpu_address(target);
  CHECK(address != 0);
  uint8_t* p0 = s.rig.board.streamer.translate(address);
  CHECK(p0 != nullptr);
  if (p0) memcpy(&word, p0, 4);
  CHECK_EQ(word, format == graphics::Format::R8G8B8A8Unorm ? 0xFF0000FFu : 0xFFFF0000u);
  dev.destroy_pipeline(p);
  dev.destroy_buffer(vb);
  dev.destroy_image(target);
}

// Varyings interpolated across the triangle, with and without w = 2 (perspective correction must give the same picture).
void test_interpolation(Scene& s) {
  IntelGen3GraphicsDevice& dev = s.dev;
  graphics::IImage* target = s.image(32, 32);
  // A full-target quad, red rising left to right, green top to bottom.
  const Vtx quad[6] = {{-1, -1, 0, 0, 0, 0, 1}, {1, -1, 0, 1, 0, 0, 1}, {-1, 1, 0, 0, 1, 0, 1},
                       {1, -1, 0, 1, 0, 0, 1},  {1, 1, 0, 1, 1, 0, 1},  {-1, 1, 0, 0, 1, 0, 1}};
  graphics::IBuffer* vb = s.buffer(quad, sizeof quad);
  for (int pass = 0; pass < 2; ++pass) {
    graphics::GraphicsPipelineDesc d = s.desc();
    if (pass) d.vertex_shader = s.vs2;
    graphics::IPipeline* p = dev.create_graphics_pipeline(d);
    CHECK(s.draw(target, nullptr, p, vb, 6, 0));
    s.check_model();
    const std::vector<uint32_t> px = s.pixels(target);
    for (uint32_t y = 0; y < 32; y += 5)
      for (uint32_t x = 0; x < 32; x += 5) {
        const float r = (x + 0.5f) / 32, g = (y + 0.5f) / 32;
        if (!near(px[y * 32 + x], argb(r, g, 0, 1))) {
          printf("  interpolation pass %d (%u, %u): 0x%08x want 0x%08x\n", pass, x, y, px[y * 32 + x], argb(r, g, 0, 1));
          ++g_failed;
        }
      }
    dev.destroy_pipeline(p);
  }
  dev.destroy_buffer(vb);
  dev.destroy_image(target);
}

void test_constants_and_indices(Scene& s) {
  IntelGen3GraphicsDevice& dev = s.dev;
  graphics::IImage* target = s.image(8, 8);
  graphics::IShaderModule* constant = s.fragment(kConstant);
  CHECK(constant != nullptr);
  graphics::GraphicsPipelineDesc d = s.desc(constant);
  d.varying_count = 0;
  graphics::IPipeline* p = dev.create_graphics_pipeline(d);
  CHECK(p != nullptr);
  // Four corners, drawn as two triangles through indices.
  const Vtx corners[4] = {{-1, -1, 0, 0, 0, 0, 0}, {1, -1, 0, 0, 0, 0, 0}, {-1, 1, 0, 0, 0, 0, 0}, {1, 1, 0, 0, 0, 0, 0}};
  graphics::IBuffer* vb = s.buffer(corners, sizeof corners);
  const uint16_t i16[6] = {0, 1, 2, 1, 3, 2};
  const uint32_t i32[7] = {99, 0, 1, 2, 1, 3, 2};
  graphics::IBuffer* ib16 = s.buffer(i16, sizeof i16, graphics::kBufferIndex);
  graphics::IBuffer* ib32 = s.buffer(i32, sizeof i32, graphics::kBufferIndex);
  const float constants[8] = {9, 9, 9, 9, 0.0f, 1.0f, 0.0f, 1.0f};   // CONST[1] = green
  for (int wide = 0; wide < 2; ++wide) {
    graphics::ICommandBuffer* cb = dev.create_command_buffer();
    cb->begin();
    graphics::RenderPassBegin pass;
    pass.color = target;
    cb->begin_render_pass(pass);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->push_constants(constants, sizeof constants);
    if (wide) {
      cb->bind_index_buffer(ib32, graphics::IndexType::Uint32);
      cb->draw_indexed(6, 1);   // from the second index
    } else {
      cb->bind_index_buffer(ib16, graphics::IndexType::Uint16);
      cb->draw_indexed(6);
    }
    cb->end_render_pass();
    CHECK(dev.submit(cb));
    dev.destroy_command_buffer(cb);
    s.check_model();
    const std::vector<uint32_t> px = s.pixels(target);
    uint32_t green = 0;
    for (uint32_t v : px) green += v == 0xFF00FF00u;
    CHECK_EQ(green, 64u);
  }
  // An index past the vertex buffer, and an index range past the index buffer.
  const uint16_t bad[3] = {0, 1, 7};
  graphics::IBuffer* ib_bad = s.buffer(bad, sizeof bad, graphics::kBufferIndex);
  for (int which = 0; which < 2; ++which) {
    graphics::ICommandBuffer* cb = dev.create_command_buffer();
    cb->begin();
    graphics::RenderPassBegin pass;
    pass.color = target;
    cb->begin_render_pass(pass);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->push_constants(constants, sizeof constants);
    cb->bind_index_buffer(which ? ib16 : ib_bad, graphics::IndexType::Uint16);
    cb->draw_indexed(which ? 9 : 3);
    cb->end_render_pass();
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::BadDraw);
    dev.destroy_command_buffer(cb);
  }
  dev.destroy_buffer(ib_bad);
  dev.destroy_buffer(ib16);
  dev.destroy_buffer(ib32);
  dev.destroy_buffer(vb);
  dev.destroy_pipeline(p);
  dev.destroy_shader_module(constant);
  dev.destroy_image(target);
}

// Depth: a near triangle drawn first stays in front of a far one drawn after it; with the test off the far one wins.
void test_depth_and_stencil(Scene& s) {
  IntelGen3GraphicsDevice& dev = s.dev;
  graphics::IImage* target = s.image(8, 8);
  graphics::IImage* depth = s.image(8, 8, graphics::Format::D32Float, graphics::kImageDepthAttachment, true);
  CHECK(target && depth);
  const Vtx two[6] = {{-1, -1, 0.25f, 1, 0, 0, 1}, {3, -1, 0.25f, 1, 0, 0, 1}, {-1, 3, 0.25f, 1, 0, 0, 1},
                      {-1, -1, 0.75f, 0, 0, 1, 1}, {3, -1, 0.75f, 0, 0, 1, 1}, {-1, 3, 0.75f, 0, 0, 1, 1}};
  graphics::IBuffer* vb = s.buffer(two, sizeof two);
  graphics::GraphicsPipelineDesc d = s.desc();
  d.depth_test = d.depth_write = true;
  graphics::IPipeline* tested = dev.create_graphics_pipeline(d);
  d.depth_test = d.depth_write = false;
  graphics::IPipeline* untested = dev.create_graphics_pipeline(d);
  CHECK(s.draw(target, depth, tested, vb, 6, 0));
  s.check_model();
  CHECK_EQ(s.pixels(target)[27], 0xFFFF0000u);
  CHECK(s.draw(target, depth, untested, vb, 6, 0));
  CHECK_EQ(s.pixels(target)[27], 0xFF0000FFu);
  // Depth compare Greater with the clear at 1.0: nothing passes.
  d.depth_test = true;
  d.depth_compare = graphics::CompareOp::Greater;
  graphics::IPipeline* greater = dev.create_graphics_pipeline(d);
  CHECK(s.draw(target, depth, greater, vb, 6, 0xFF123456u));
  CHECK_EQ(s.pixels(target)[27], 0xFF123456u);

  // Stencil: the left half writes 7 (colour masked off), then a full quad drawn where stencil == 7 colours the left half only.
  const Vtx left[3] = {{-1, -1, 0, 0, 1, 0, 1}, {0, -1, 0, 0, 1, 0, 1}, {0, 3, 0, 0, 1, 0, 1}};
  const Vtx left2[3] = {{-1, -1, 0, 0, 1, 0, 1}, {0, 3, 0, 0, 1, 0, 1}, {-1, 3, 0, 0, 1, 0, 1}};
  const Vtx full[6] = {{-1, -1, 0, 0, 1, 0, 1}, {3, -1, 0, 0, 1, 0, 1}, {-1, 3, 0, 0, 1, 0, 1}};
  std::vector<Vtx> mark(left, left + 3);
  mark.insert(mark.end(), left2, left2 + 3);
  graphics::IBuffer* vb_mark = s.buffer(mark.data(), mark.size() * sizeof(Vtx));
  graphics::IBuffer* vb_full = s.buffer(full, 3 * sizeof(Vtx));
  graphics::GraphicsPipelineDesc w = s.desc();
  w.stencil.enable = true;
  w.stencil.compare = graphics::CompareOp::Always;
  w.stencil.pass_op = graphics::StencilOp::Replace;
  w.stencil.reference = 7;
  w.blend.custom = true;
  w.blend.write_mask = 0;
  graphics::IPipeline* writer = dev.create_graphics_pipeline(w);
  graphics::GraphicsPipelineDesc t = s.desc();
  t.stencil.enable = true;
  t.stencil.compare = graphics::CompareOp::Equal;
  t.stencil.reference = 7;
  graphics::IPipeline* tester = dev.create_graphics_pipeline(t);
  CHECK(writer && tester);
  CHECK(s.draw(target, depth, writer, vb_mark, 6, 0xFF000000u));
  s.check_model();
  CHECK_EQ(s.pixels(target)[0], 0xFF000000u);   // colour writes masked off
  CHECK(s.draw(target, depth, tester, vb_full, 3, 0, false));   // no clear: the stencil stays
  s.check_model();
  const std::vector<uint32_t> px = s.pixels(target);
  CHECK_EQ(px[3 * 8 + 1], 0xFF00FF00u);
  CHECK_EQ(px[3 * 8 + 6], 0xFF000000u);
  // The stencil test needs a stencil plane: a pass with a depth image without one refuses the draw.
  graphics::IImage* depth_only = s.image(8, 8, graphics::Format::D32Float, graphics::kImageDepthAttachment, false);
  s.expect_failure = true;
  CHECK(!s.draw(target, depth_only, tester, vb_full, 3, 0) && dev.failure() == GdFailure::BadDraw);
  s.expect_failure = false;
  dev.destroy_image(depth_only);
  dev.destroy_pipeline(writer);
  dev.destroy_pipeline(tester);
  dev.destroy_pipeline(greater);
  dev.destroy_pipeline(tested);
  dev.destroy_pipeline(untested);
  dev.destroy_buffer(vb_mark);
  dev.destroy_buffer(vb_full);
  dev.destroy_buffer(vb);
  dev.destroy_image(depth);
  dev.destroy_image(target);
}

void test_blend_cull_scissor(Scene& s, graphics::Format format) {
  IntelGen3GraphicsDevice& dev = s.dev;
  graphics::IImage* target = s.image(8, 8, format);
  const Vtx half[3] = {{-1, -1, 0, 1, 0, 0, 0.5f}, {3, -1, 0, 1, 0, 0, 0.5f}, {-1, 3, 0, 1, 0, 0, 0.5f}};
  graphics::IBuffer* vb = s.buffer(half, sizeof half);
  // Source over destination: half red over blue.
  graphics::GraphicsPipelineDesc d = s.desc();
  d.alpha_blend = true;
  graphics::IPipeline* over = dev.create_graphics_pipeline(d);
  CHECK(s.draw(target, nullptr, over, vb, 3, 0xFF0000FFu));
  s.check_model();
  CHECK(near(s.pixels(target)[9], 0xBF80007Fu, 2));   // alpha 0.5 * 0.5 + 1 * 0.5 = 0.75
  // Separate alpha (constant colour for the alpha): colour ONE/ZERO, alpha from the constant.
  d = s.desc();
  d.blend.custom = d.blend.enable = true;
  d.blend.src_color = graphics::BlendFactor::One;
  d.blend.dst_color = graphics::BlendFactor::Zero;
  d.blend.src_alpha = graphics::BlendFactor::Zero;
  d.blend.dst_alpha = graphics::BlendFactor::ConstantAlpha;
  d.blend.constant[0] = 0.0f;
  d.blend.constant[1] = 0.0f;
  d.blend.constant[2] = 0.0f;
  d.blend.constant[3] = 0.5f;
  d.blend.write_mask = 0xF & ~4u;   // blue untouched
  graphics::IPipeline* separate = dev.create_graphics_pipeline(d);
  CHECK(s.draw(target, nullptr, separate, vb, 3, 0xFF0000FFu));
  s.check_model();
  CHECK(near(s.pixels(target)[9], 0x80FF00FFu, 1));
  // Culling: the triangle above winds clockwise on the screen (x right, y down: (0,0), (w,0), (0,h)).
  d = s.desc();
  d.cull_mode = graphics::CullMode::Back;
  d.front_face = graphics::FrontFace::CounterClockwise;
  graphics::IPipeline* cull_ccw_front = dev.create_graphics_pipeline(d);
  d.front_face = graphics::FrontFace::Clockwise;
  graphics::IPipeline* cull_cw_front = dev.create_graphics_pipeline(d);
  CHECK(s.draw(target, nullptr, cull_ccw_front, vb, 3, 0xFF000000u));
  CHECK_EQ(s.pixels(target)[9], 0xFF000000u);   // back face: culled
  CHECK(s.draw(target, nullptr, cull_cw_front, vb, 3, 0xFF000000u));
  CHECK_EQ(s.pixels(target)[9], 0x80FF0000u);   // front face: drawn
  s.check_model();
  // The scissor: only (2..3, 1..2).
  graphics::IPipeline* plain = dev.create_graphics_pipeline(s.desc());
  graphics::ICommandBuffer* cb = dev.create_command_buffer();
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = target;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(plain);
  cb->bind_vertex_buffer(vb);
  cb->set_scissor({2, 1, 2, 2});
  cb->draw(3);
  cb->set_scissor({-5, -5, 6, 6});   // clipped to the target: nothing but (0, 0)
  cb->draw(3);
  cb->set_scissor({20, 20, 4, 4});   // outside: nothing
  cb->draw(3);
  cb->end_render_pass();
  CHECK(dev.submit(cb));
  dev.destroy_command_buffer(cb);
  s.check_model();
  const std::vector<uint32_t> px = s.pixels(target);
  uint32_t drawn = 0;
  for (uint32_t v : px) drawn += v != 0;
  CHECK_EQ(drawn, 5u);
  CHECK(px[1 * 8 + 2] == 0x80FF0000u && px[2 * 8 + 3] == 0x80FF0000u && px[0] == 0x80FF0000u && px[3 * 8 + 3] == 0);
  dev.destroy_pipeline(plain);
  dev.destroy_pipeline(over);
  dev.destroy_pipeline(separate);
  dev.destroy_pipeline(cull_ccw_front);
  dev.destroy_pipeline(cull_cw_front);
  dev.destroy_buffer(vb);
  dev.destroy_image(target);
}

void test_textures(Scene& s, graphics::Format texture_format) {
  IntelGen3GraphicsDevice& dev = s.dev;
  graphics::IImage* target = s.image(8, 8);
  graphics::IImage* tex = s.image(2, 2, texture_format, graphics::kImageSampled);
  CHECK(target && tex);
  const uint32_t texels[4] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu};
  CHECK(tex->write_pixels(ArrayView<const uint32_t>(texels, 4)));
  graphics::IShaderModule* textured = s.fragment(kTextured);
  graphics::GraphicsPipelineDesc d = s.desc(textured);
  d.texture_count = 1;
  graphics::IPipeline* p = dev.create_graphics_pipeline(d);
  CHECK(p != nullptr);
  // A full-target quad, coordinates 0 to 2 (repeat shows the texture twice each way).
  const Vtx quad[6] = {{-1, -1, 0, 0, 0, 0, 1}, {1, -1, 0, 2, 0, 0, 1}, {-1, 1, 0, 0, 2, 0, 1},
                       {1, -1, 0, 2, 0, 0, 1},  {1, 1, 0, 2, 2, 0, 1},  {-1, 1, 0, 0, 2, 0, 1}};
  graphics::IBuffer* vb = s.buffer(quad, sizeof quad);
  auto run = [&](const graphics::SamplerDesc& sampler, bool bind) {
    graphics::ICommandBuffer* cb = dev.create_command_buffer();
    cb->begin();
    graphics::RenderPassBegin pass;
    pass.color = target;
    cb->begin_render_pass(pass);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    if (bind) cb->bind_texture(0, tex, sampler);
    cb->draw(6);
    cb->end_render_pass();
    const bool ok = dev.submit(cb);
    dev.destroy_command_buffer(cb);
    return ok;
  };
  graphics::SamplerDesc nearest;
  CHECK(run(nearest, true));
  s.check_model();
  std::vector<uint32_t> px = s.pixels(target);
  // Pixel (x, y) samples texel (x % 2... ): coordinates 0..2 over 8 pixels: 2 pixels per texel, period 4.
  CHECK_EQ(px[0], texels[0]);
  CHECK_EQ(px[2], texels[1]);
  CHECK_EQ(px[2 * 8 + 0], texels[2]);
  CHECK_EQ(px[2 * 8 + 2], texels[3]);
  CHECK_EQ(px[4 * 8 + 4], texels[0]);
  // Clamp to border (opaque white) outside 0..1, and to the edge.
  graphics::SamplerDesc border;
  border.address_u = border.address_v = graphics::AddressMode::ClampToBorder;
  border.border = graphics::BorderColor::OpaqueWhite;
  CHECK(run(border, true));
  px = s.pixels(target);
  CHECK_EQ(px[0], texels[0]);
  CHECK_EQ(px[6 * 8 + 6], 0xFFFFFFFFu);
  CHECK_EQ(px[0 * 8 + 6], 0xFFFFFFFFu);
  graphics::SamplerDesc edge;
  edge.address_u = edge.address_v = graphics::AddressMode::ClampToEdge;
  CHECK(run(edge, true));
  px = s.pixels(target);
  CHECK_EQ(px[0 * 8 + 6], texels[1]);
  CHECK_EQ(px[6 * 8 + 0], texels[2]);
  // Mirror: the second copy is flipped.
  graphics::SamplerDesc mirror;
  mirror.address_u = mirror.address_v = graphics::AddressMode::MirrorRepeat;
  CHECK(run(mirror, true));
  px = s.pixels(target);
  CHECK_EQ(px[0 * 8 + 4], texels[1]);
  CHECK_EQ(px[0 * 8 + 6], texels[0]);
  // Linear: between two texels.
  graphics::SamplerDesc linear;
  linear.filter = graphics::Filter::Linear;
  linear.address_u = linear.address_v = graphics::AddressMode::ClampToEdge;
  CHECK(run(linear, true));
  px = s.pixels(target);
  CHECK(near(px[0], texels[0], 1));                     // centre of texel 0
  CHECK(near(px[1], argb(0.75f, 0.25f, 0, 1), 3));      // a quarter of the way to texel 1
  s.check_model();
  // Unbound: refused.
  CHECK(!run(nearest, false) && dev.failure() == GdFailure::TextureRefused);
  // A pass may not sample its own target.
  graphics::IImage* both = s.image(8, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImageSampled);
  graphics::ICommandBuffer* cb = dev.create_command_buffer();
  cb->begin();
  cb->bind_texture(0, both, nearest);
  graphics::RenderPassBegin pass;
  pass.color = both;
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(!dev.submit(cb) && dev.failure() == GdFailure::BadPass);
  dev.destroy_command_buffer(cb);
  dev.destroy_image(both);
  dev.destroy_pipeline(p);
  dev.destroy_shader_module(textured);
  dev.destroy_buffer(vb);
  dev.destroy_image(tex);
  dev.destroy_image(target);
}

void test_kill_lines_points(Scene& s) {
  IntelGen3GraphicsDevice& dev = s.dev;
  graphics::IImage* target = s.image(8, 8);
  // TGSI KILL_IF: pixels whose red is below 0.5 are discarded.
  graphics::IShaderModule* kill = s.fragment(kKill);
  CHECK(kill != nullptr);
  graphics::IPipeline* pk = dev.create_graphics_pipeline(s.desc(kill));
  const Vtx quad[6] = {{-1, -1, 0, 0, 0, 0, 1}, {1, -1, 0, 1, 0, 0, 1}, {-1, 1, 0, 0, 0, 0, 1},
                       {1, -1, 0, 1, 0, 0, 1},  {1, 1, 0, 1, 0, 0, 1},  {-1, 1, 0, 0, 0, 0, 1}};
  graphics::IBuffer* vb = s.buffer(quad, sizeof quad);
  CHECK(pk && s.draw(target, nullptr, pk, vb, 6, 0xFF0000FFu));
  s.check_model();
  std::vector<uint32_t> px = s.pixels(target);
  CHECK_EQ(px[1], 0xFF0000FFu);
  CHECK(near(px[6], argb(6.5f / 8, 0, 0, 1)));
  // A horizontal line through row 3 and a point at (5, 6).
  const Vtx line[2] = {{-1, -0.125f, 0, 1, 1, 1, 1}, {1, -0.125f, 0, 1, 1, 1, 1}};
  const Vtx point[1] = {{0.375f, 0.625f, 0, 1, 1, 0, 1}};
  graphics::IBuffer* vl = s.buffer(line, sizeof line);
  graphics::IBuffer* vp = s.buffer(point, sizeof point);
  graphics::IPipeline* p = dev.create_graphics_pipeline(s.desc());
  graphics::ICommandBuffer* cb = dev.create_command_buffer();
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = target;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p);
  cb->set_primitive_topology(graphics::PrimitiveTopology::LineList);
  cb->bind_vertex_buffer(vl);
  cb->draw(2);
  cb->set_primitive_topology(graphics::PrimitiveTopology::PointList);
  cb->bind_vertex_buffer(vp);
  cb->draw(1);
  cb->end_render_pass();
  CHECK(dev.submit(cb));
  dev.destroy_command_buffer(cb);
  s.check_model();
  px = s.pixels(target);
  uint32_t row3 = 0, others = 0;
  for (uint32_t y = 0; y < 8; ++y)
    for (uint32_t x = 0; x < 8; ++x) {
      const uint32_t v = px[y * 8 + x];
      if (y == 3) row3 += v == 0xFFFFFFFFu;
      else if (v != 0) ++others;
    }
  CHECK_EQ(row3, 8u);
  CHECK_EQ(others, 1u);
  CHECK_EQ(px[6 * 8 + 5], 0xFFFFFF00u);
  // A strip is not a list Gen3 draws here: refused.
  cb = dev.create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->set_primitive_topology(graphics::PrimitiveTopology::TriangleListAdjacency);
  cb->draw(6);
  cb->end_render_pass();
  CHECK(!dev.submit(cb) && dev.failure() == GdFailure::Unsupported);
  dev.destroy_command_buffer(cb);
  dev.destroy_pipeline(p);
  dev.destroy_pipeline(pk);
  dev.destroy_shader_module(kill);
  dev.destroy_buffer(vl);
  dev.destroy_buffer(vp);
  dev.destroy_buffer(vb);
  dev.destroy_image(target);
}

// A draw of many triangles through 1 KiB batches gives the picture of one 4 KiB batch.
void test_batches(Rig& rig) {
  std::vector<uint32_t> pictures[2];
  uint64_t batches[2] = {};
  for (int small = 0; small < 2; ++small) {
    GdLimits limits;
    limits.batch_bytes = small ? 1024 : kGdBatchBytes;
    IntelGen3GraphicsDevice dev(rig.allocator(), *rig.gen3->gem(), limits);
    CHECK(dev.initialize());
    Scene s(rig, dev);
    graphics::IImage* target = s.image(64, 64);
    graphics::IImage* depth = s.image(64, 64, graphics::Format::D32Float, graphics::kImageDepthAttachment);
    // 32 triangles in overlapping stripes with different depths and colours.
    std::vector<Vtx> v;
    for (uint32_t i = 0; i < 32; ++i) {
      const float x0 = -1 + i / 16.0f, x1 = x0 + 1 / 8.0f, z = (i % 7) / 7.0f, c = (i % 5) / 4.0f;
      v.push_back({x0, -1, z, c, 1 - c, 0.5f, 1});
      v.push_back({x1, -1, z, c, 1 - c, 0.5f, 1});
      v.push_back({x0, 1, z, c, 1 - c, 0.5f, 1});
    }
    graphics::IBuffer* vb = s.buffer(v.data(), v.size() * sizeof(Vtx));
    graphics::GraphicsPipelineDesc d = s.desc();
    d.depth_test = d.depth_write = true;
    graphics::IPipeline* p = dev.create_graphics_pipeline(d);
    const uint64_t before = dev.batches_submitted();
    CHECK(s.draw(target, depth, p, vb, static_cast<uint32_t>(v.size()), 0xFF202020u));
    batches[small] = dev.batches_submitted() - before;
    s.check_model();
    CHECK(s.render.max_batch_dwords <= limits.batch_bytes / 4);
    pictures[small] = s.pixels(target);
    dev.destroy_pipeline(p);
    dev.destroy_buffer(vb);
    dev.destroy_image(depth);
    dev.destroy_image(target);
  }
  CHECK(batches[0] == 1 && batches[1] > 4);
  CHECK(pictures[0] == pictures[1]);
  uint32_t background = 0;
  for (uint32_t v : pictures[0]) background += v == 0xFF202020u;
  CHECK(background > 0 && background < 64 * 64);
}

// Memory running out at every allocation (DriverArchitecture.md 7.3): a fresh device is made, given a target, a vertex buffer, two modules, a
// pipeline and a command buffer, and runs one clear and one draw, with the n-th allocation from the arena (heap and device memory) failing,
// for n = 0, 1, 2, ... until everything succeeds. Each step that fails must report it, and once everything is destroyed the arena holds what
// it held before (the batch object included: the device gives it back when it is destroyed).
void test_out_of_memory(Rig& rig) {
  drivertest::DmaArena& arena = rig.board.arena;
  IntelGen3Gem& gem = *rig.gen3->gem();
  const Vtx tri[3] = {{-1, -1, 0, 1, 0, 0, 1}, {1, -1, 0, 1, 0, 0, 1}, {-1, 1, 0, 1, 0, 0, 1}};
  const uint64_t heap_before = arena.live_heap_allocations(), device_before = arena.live_device_allocations();
  const uint64_t objects_before = gem.object_count();
  FakeIntelGen3Render render(rig.board.streamer);   // (it allocates nothing from the arena)
  bool completed = false;
  uint32_t n = 0;
  for (; n < 4000 && !completed; ++n) {
    {
      IntelGen3GraphicsDevice dev(rig.allocator(), gem);
      arena.fail_after(n);
      bool ok = dev.initialize();
      graphics::IImage* target = nullptr;
      graphics::IBuffer* vb = nullptr;
      graphics::IShaderModule* vs = nullptr;
      graphics::IShaderModule* fs = nullptr;
      graphics::IPipeline* p = nullptr;
      graphics::ICommandBuffer* cb = nullptr;
      if (ok) {
        graphics::ImageDesc d;
        d.extent = {16, 16};
        d.format = graphics::Format::B8G8R8A8Unorm;
        d.usage = graphics::kImageColorAttachment;
        ok = (target = dev.create_image(d)) != nullptr;
      }
      if (ok) ok = (vb = dev.create_buffer(sizeof tri, graphics::kBufferVertex)) != nullptr;
      if (ok) {
        ByteView view = vb->map();
        ok = view.size() == sizeof tri;
        if (ok) memcpy(view.data(), tri, sizeof tri);
        vb->unmap();
      }
      if (ok) {
        graphics::ShaderModuleDesc v;
        v.stage = graphics::ShaderStage::Vertex;
        v.vertex_function = vs_pass;
        ok = (vs = dev.create_shader_module(v)) != nullptr;
      }
      if (ok) {
        graphics::ShaderModuleDesc f;
        f.stage = graphics::ShaderStage::Fragment;
        f.tgsi = kVarying;
        ok = (fs = dev.create_shader_module(f)) != nullptr;
      }
      if (ok) {
        graphics::GraphicsPipelineDesc d;
        d.vertex_shader = vs;
        d.fragment_shader = fs;
        d.vertex_stride = sizeof(Vtx);
        d.attributes[0] = {0, graphics::VertexFormat::Float3, 0};
        d.attributes[1] = {1, graphics::VertexFormat::Float4, 12};
        d.attribute_count = 2;
        d.varying_count = 1;
        d.cull_mode = graphics::CullMode::None;
        ok = (p = dev.create_graphics_pipeline(d)) != nullptr;
      }
      if (ok) ok = (cb = dev.create_command_buffer()) != nullptr;
      if (ok) {
        cb->begin();
        graphics::RenderPassBegin pass;
        pass.color = target;
        pass.clear_color = true;
        pass.clear_color_value = {0, 0, 1, 1};
        cb->begin_render_pass(pass);
        cb->bind_pipeline(p);
        cb->bind_vertex_buffer(vb);
        cb->draw(3);
        cb->end_render_pass();
        const bool ended = cb->end();
        ok = ended && dev.submit(cb);
        if (ended && !ok) CHECK(dev.failure() != GdFailure::None);   // a failed submit says why
      }
      arena.clear_failures();
      if (ok) {
        // The picture is right: the corner inside the triangle red, the far corner the clear colour.
        std::vector<uint32_t> px(256);
        CHECK(target->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
        CHECK_EQ(px[0], 0xFFFF0000u);
        CHECK_EQ(px[255], 0xFF0000FFu);
        completed = true;
      }
      // The device still works after a failure: what was made is destroyed (in any order) and the device goes away with its batch object.
      dev.destroy_command_buffer(cb);
      dev.destroy_pipeline(p);
      dev.destroy_shader_module(fs);
      dev.destroy_shader_module(vs);
      dev.destroy_buffer(vb);
      dev.destroy_image(target);
    }
    if (arena.live_heap_allocations() != heap_before || arena.live_device_allocations() != device_before || gem.object_count() != objects_before) {
      printf("FAILED: memory kept after failing allocation %u (heap %llu/%llu, device %llu/%llu, objects %llu/%llu)\n", n,
             (unsigned long long)arena.live_heap_allocations(), (unsigned long long)heap_before, (unsigned long long)arena.live_device_allocations(),
             (unsigned long long)device_before, (unsigned long long)gem.object_count(), (unsigned long long)objects_before);
      ++g_failed;
      break;
    }
  }
  CHECK(completed && n > 10);
  for (const std::string& v : render.violations()) printf("  model: %s\n", v.c_str());
  CHECK(render.violations().empty());
}

void test_submit_failures(Scene& s) {
  IntelGen3GraphicsDevice& dev = s.dev;
  graphics::IImage* target = s.image(8, 8);
  graphics::IPipeline* p = dev.create_graphics_pipeline(s.desc());
  const Vtx tri[3] = {{-1, -1, 0, 1, 0, 0, 1}, {1, -1, 0, 1, 0, 0, 1}, {-1, 1, 0, 1, 0, 0, 1}};
  graphics::IBuffer* vb = s.buffer(tri, sizeof tri);
  CHECK(!dev.submit(nullptr) && dev.failure() == GdFailure::NotRecorded);
  auto expect = [&](GdFailure want, auto&& record) {
    graphics::ICommandBuffer* cb = dev.create_command_buffer();
    cb->begin();
    record(cb);
    CHECK(!dev.submit(cb));
    if (dev.failure() != want) {
      printf("  failure %s, expected %s (line %u)\n", gd_failure_name(dev.failure()), gd_failure_name(want), dev.last_submit_failure());
      ++g_failed;
    }
    dev.destroy_command_buffer(cb);
  };
  graphics::RenderPassBegin pass;
  pass.color = target;
  expect(GdFailure::BadDraw, [&](graphics::ICommandBuffer* cb) {   // a draw outside a pass
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
  });
  expect(GdFailure::BadDraw, [&](graphics::ICommandBuffer* cb) {   // no pipeline
    cb->begin_render_pass(pass);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    cb->end_render_pass();
  });
  expect(GdFailure::BadDraw, [&](graphics::ICommandBuffer* cb) {   // past the vertex buffer
    cb->begin_render_pass(pass);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(3, 1);
    cb->end_render_pass();
  });
  expect(GdFailure::BadPass, [&](graphics::ICommandBuffer* cb) { cb->begin_render_pass(pass); });   // never ended
  expect(GdFailure::BadPass, [&](graphics::ICommandBuffer* cb) {   // nothing to draw into
    graphics::RenderPassBegin none;
    cb->begin_render_pass(none);
    cb->end_render_pass();
  });
  expect(GdFailure::Unsupported, [&](graphics::ICommandBuffer* cb) {   // instancing is not offered
    cb->begin_render_pass(pass);
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(3, 0, 2);
    cb->end_render_pass();
  });
  expect(GdFailure::Unsupported, [&](graphics::ICommandBuffer* cb) { cb->dispatch(1, 1, 1); });
  graphics::IImage* other = s.image(4, 4, graphics::Format::D32Float, graphics::kImageDepthAttachment);
  expect(GdFailure::BadPass, [&](graphics::ICommandBuffer* cb) {   // depth of another size
    graphics::RenderPassBegin mixed = pass;
    mixed.depth = other;
    cb->begin_render_pass(mixed);
    cb->end_render_pass();
  });
  dev.destroy_image(other);
  // The device still works after each failure.
  CHECK(s.draw(target, nullptr, p, vb, 3, 0));
  CHECK(dev.failure() == GdFailure::None);
  s.check_model();
  dev.destroy_pipeline(p);
  dev.destroy_buffer(vb);
  dev.destroy_image(target);
}

void test_present(Scene& s) {
  IntelGen3GraphicsDevice& dev = s.dev;
  IntelGen3Gem& gem = dev.gem();
  graphics::IImage* image = s.image(16, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImagePresent);
  CHECK(image != nullptr);
  std::vector<uint32_t> px(128);
  for (uint32_t i = 0; i < 128; ++i) px[i] = 0xFF000000u | i * 0x020301u;
  CHECK(image->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  CHECK(!dev.present(image));   // no surface yet
  // A scanout surface of 32 x 16 (the display unit gives the real one).
  uint32_t handle = 0;
  uint64_t address = 0;
  CHECK(gem.create(32 * 4 * 16, &handle) == GemStatus::Ok && gem.pin(handle, true, &address) == GemStatus::Ok);
  PresentSurface surface;
  surface.address = address;
  surface.pitch = 128;
  surface.width = 32;
  surface.height = 16;
  surface.bytes = 32 * 4 * 16;
  PresentSurface bad = surface;
  bad.bytes = 100;
  CHECK(dev.set_present_surface(bad) == Status::BadArgument);
  CHECK(dev.set_present_surface(surface) == Status::Ok);
  const uint32_t blits = s.render.blits;
  CHECK(dev.present(image));
  CHECK(s.render.blits == blits + 1);
  s.check_model();
  std::vector<uint32_t> screen(32 * 16);
  CHECK(gem.pread(handle, 0, ByteView(reinterpret_cast<uint8_t*>(screen.data()), screen.size() * 4)) == GemStatus::Ok);
  CHECK_EQ(screen[0], px[0]);
  CHECK_EQ(screen[7 * 32 + 15], px[7 * 16 + 15]);
  CHECK_EQ(screen[3 * 32 + 5], px[3 * 16 + 5]);
  CHECK_EQ(screen[3 * 32 + 20], 0u);   // outside the image
  // Not presentable: an image without kImagePresent, a depth image, something else.
  graphics::IImage* plain = s.image(4, 4);
  CHECK(!dev.present(plain) && !dev.present(nullptr));
  dev.destroy_image(plain);
  dev.clear_present_surface();
  CHECK(!dev.present(image));
  gem.unpin(handle);
  CHECK(gem.close(handle) == GemStatus::Ok);
  dev.destroy_image(image);
}

void run_chip(uint16_t id) {
  printf("-- chip 0x%04x\n", id);
  Rig rig(id);
  CHECK(rig.gen3 != nullptr);
  if (!rig.gen3) return;
  IntelGen3GraphicsDevice* dev = rig.gen3->gen3_graphics();
  CHECK(dev != nullptr && rig.gen3->graphics_device() == dev && dev->ready());
  if (!dev) return;
  test_info(*dev);
  {
    Scene s(rig, *dev);
    test_resources(s);
    test_modules_and_pipelines(s);
    test_triangle(s, graphics::Format::B8G8R8A8Unorm);
    test_triangle(s, graphics::Format::R8G8B8A8Unorm);
    test_interpolation(s);
    test_constants_and_indices(s);
    test_depth_and_stencil(s);
    test_blend_cull_scissor(s, graphics::Format::B8G8R8A8Unorm);
    test_textures(s, graphics::Format::B8G8R8A8Unorm);
    test_textures(s, graphics::Format::R8G8B8A8Unorm);
    test_kill_lines_points(s);
    test_submit_failures(s);
    test_present(s);
    CHECK(s.render.batches > 0 && s.render.programs_loaded > 0 && s.render.clears > 0);
  }
  test_batches(rig);
  test_out_of_memory(rig);
  // stop() destroys the device before GEM.
  rig.gen3->stop();
  CHECK(rig.gen3->graphics_device() == nullptr);
}

}  // namespace

int main() {
  run_chip(0x2772);   // 945G
  run_chip(0x2582);   // 915G (the 915 texture layout)
  run_chip(0x29b2);   // G33 (36-bit GTT entries)
  {
    Rig gen2(0x3577);   // i830: no 3D device
    CHECK(gen2.gen3 != nullptr && gen2.gen3->graphics_device() == nullptr);
  }
  if (g_failed) {
    printf("IntelGen3GraphicsDeviceTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3GraphicsDeviceTest: all checks passed\n");
  return 0;
}
