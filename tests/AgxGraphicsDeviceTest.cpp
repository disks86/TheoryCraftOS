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

// AgxGraphicsDevice (G6e) against the firmware model for all four chip and firmware combinations: what it offers; buffers (the CPU copy
// written into the object, ranges, write(), read_back, refused usages); images (the pixels of every level through the GPU-tiled layout,
// both byte orders, depth with a stencil image, refused descriptions); shader modules and pipelines (every refusal); a pass with a clear,
// a textured draw and an indexed draw submitted and completed, its stream walked block by block (the VDM state naming the linked vertex
// program, the PPP record naming the fragment variant, the index list's address, count and bias), the render command's size and depth
// attachment; binding carried from one pass to the next; every submit failure (draws outside a pass, an unended pass, unsupported commands,
// an unbound texture, a target bound as a texture, buffers too small, a LOD bias, too few targets, a foreign command buffer); present();
// out of memory at every allocation of a whole frame, with nothing left behind.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeAgxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxGraphicsDevice.hpp"

using namespace agxrig;
using graphics::Format;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const char* kVertexText =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\n"
    "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* kTexturedText =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D\nMUL OUT[0], TEMP[0], CONST[0]\nEND\n";
const char* kPlainText = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
const char* kAllTargetsText =
    "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";

uint32_t f32(float v) {
  uint32_t b;
  memcpy(&b, &v, 4);
  return b;
}

struct Reader final : IAgxStreamReader {
  const AgxArena* a = nullptr;
  const AgxArena* b = nullptr;
  bool read(uint64_t gpu, ByteView out) const override {
    ConstByteView v;
    if (!a->view(gpu, out.size(), &v) && !b->view(gpu, out.size(), &v)) return false;
    (void)out.copy_from(v);
    return true;
  }
};

std::vector<AgxStreamBlock> walk(const AgxGraphicsDevice& dev) {
  Reader reader;
  reader.a = &dev.general_arena();
  reader.b = &dev.usc_arena();
  std::vector<AgxStreamBlock> blocks;
  const Status s = agx_walk_stream(reader, AgxDataMaster::Vdm, dev.last_pass().info.stream, AgxWalkLimits(), [&](const AgxStreamBlock& blk) {
    blocks.push_back(blk);
    return true;
  });
  if (s != Status::Ok) blocks.clear();
  return blocks;
}

graphics::IShaderModule* module(AgxGraphicsDevice& dev, graphics::ShaderStage stage, const char* text) {
  graphics::ShaderModuleDesc d;
  d.stage = stage;
  d.tgsi = text;
  return dev.create_shader_module(d);
}

graphics::GraphicsPipelineDesc pipeline_desc(graphics::IShaderModule* vs, graphics::IShaderModule* fs, uint32_t textures) {
  graphics::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 20;
  p.attribute_count = 2;
  p.attributes[0] = {0, graphics::VertexFormat::Float3, 0};
  p.attributes[1] = {1, graphics::VertexFormat::Float2, 12};
  p.varying_count = 1;
  p.texture_count = textures;
  p.cull_mode = graphics::CullMode::None;
  return p;
}

// --------------------------------------------------------------------------------------------------------------------- resources

void test_info(AgxGraphicsDevice& dev) {
  const graphics::DeviceInfo i = dev.info();
  CHECK(i.kind == graphics::DeviceKind::Gpu && i.accelerated && i.max_push_constant_bytes == kAgxGdPushConstantBytes);
  CHECK((i.features & graphics::kFeatureLines) && (i.features & graphics::kFeatureMultipleTargets) && (i.features & graphics::kFeatureAddressModes) &&
        !(i.features & graphics::kFeatureCompute) && !(i.features & graphics::kFeatureMultisample) && !(i.features & graphics::kFeatureVertexFormats) &&
        !(i.features & graphics::kFeatureOcclusionQueries));
  CHECK((i.features2 & graphics::kFeature2RasterizerState) && (i.features3 & graphics::kFeature3ProvokingVertexLast) && i.blend_constant);
  CHECK(i.limits.color_targets == 8 && i.limits.texture_units == 16 && i.limits.vertex_attributes == 16 && i.limits.stencil && i.limits.depth_bias);
  CHECK(dev.max_image_dimension() == 16384);
}

void test_buffers(AgxGraphicsDevice& dev) {
  CHECK(dev.create_buffer(0, graphics::kBufferVertex) == nullptr);
  CHECK(dev.create_buffer(64, graphics::kBufferStorage) == nullptr);
  CHECK(dev.create_buffer(64, graphics::kBufferConstant) == nullptr);
  graphics::IBuffer* b = dev.create_buffer(100000, graphics::kBufferVertex | graphics::kBufferIndex);
  CHECK(b != nullptr && b->size() == 100000 && dev.gpu_address(b) != 0);
  if (!b) return;
  ByteView m = b->map();
  CHECK(m.size() == 100000);
  for (uint64_t i = 0; i < m.size(); ++i) m[i] = static_cast<uint8_t>(i * 13 + 7);
  b->unmap();
  // The object has the bytes: clear the CPU copy and read them back.
  m.fill(0);
  CHECK(b->read_back() && m[0] == 7 && m[99999] == static_cast<uint8_t>(99999u * 13 + 7) && m[40000] == static_cast<uint8_t>(40000u * 13 + 7));
  // A range: only those bytes go into the object.
  m.fill(0xAA);
  b->unmap_range(16384 - 2, 4);
  m.fill(0);
  CHECK(b->read_back() && m[16384 - 3] == static_cast<uint8_t>((16384u - 3) * 13 + 7) && m[16384 - 2] == 0xAA && m[16384 + 1] == 0xAA &&
        m[16384 + 2] == static_cast<uint8_t>((16384u + 2) * 13 + 7));
  const uint8_t bytes[3] = {1, 2, 3};
  CHECK(b->write(99997, ConstByteView(bytes, 3), false) && !b->write(99998, ConstByteView(bytes, 3), false));
  m.fill(0);
  CHECK(b->read_back() && m[99997] == 1 && m[99999] == 3);
  dev.destroy_buffer(b);
  dev.destroy_buffer(nullptr);
  CHECK(dev.gpu_address(b) == 0);
}

void test_images(AgxGraphicsDevice& dev) {
  graphics::ImageDesc d;
  d.extent = {50, 30};
  d.usage = graphics::kImageColorAttachment | graphics::kImageSampled | graphics::kImagePresent;
  d.mip_levels = 3;
  for (Format f : {Format::B8G8R8A8Unorm, Format::R8G8B8A8Unorm}) {
    d.format = f;
    graphics::IImage* image = dev.create_image(d);
    CHECK(image != nullptr && image->mip_levels() == 3 && dev.plan(image) && dev.plan(image)->layout == AgxLayout::GpuTiled);
    if (!image) continue;
    for (uint32_t level = 0; level < 3; ++level) {
      const uint32_t w = (50 >> level) ? 50 >> level : 1, h = (30 >> level) ? 30 >> level : 1;
      std::vector<uint32_t> px(uint64_t{w} * h), back(px.size());
      for (uint32_t i = 0; i < px.size(); ++i) px[i] = 0x80000000u + i * 0x010203u + level;
      CHECK(image->write_mip_pixels(level, ArrayView<const uint32_t>(px.data(), px.size())));
      CHECK(image->read_mip_pixels(level, ArrayView<uint32_t>(back.data(), back.size())) && back == px);
      CHECK(!image->write_mip_pixels(level, ArrayView<const uint32_t>(px.data(), px.size() - 1)));
    }
    std::vector<uint32_t> level0(50 * 30);
    CHECK(image->read_pixels(ArrayView<uint32_t>(level0.data(), level0.size())) && level0[0] == 0x80000000u && level0[51] == 0x80000000u + 51 * 0x010203u);
    CHECK(!image->write_mip_pixels(3, ArrayView<const uint32_t>(level0.data(), 1)));
    dev.destroy_image(image);
  }
  // Depth with a stencil image: drawn into only.
  graphics::ImageDesc z;
  z.extent = {50, 30};
  z.format = Format::D32Float;
  z.usage = graphics::kImageDepthAttachment;
  z.stencil = true;
  graphics::IImage* depth = dev.create_image(z);
  CHECK(depth != nullptr && dev.stencil_address(depth) != 0 && dev.gpu_address(depth) != 0);
  std::vector<uint32_t> px(50 * 30);
  CHECK(depth && !depth->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  dev.destroy_image(depth);
  // Refused.
  graphics::ImageDesc bad = z;
  bad.usage = graphics::kImageDepthAttachment | graphics::kImageSampled;
  CHECK(dev.create_image(bad) == nullptr);
  bad = d;
  bad.format = Format::R16G16B16A16Float;
  CHECK(dev.create_image(bad) == nullptr);
  bad = d;
  bad.mip_levels = 1;
  bad.samples = 4;
  CHECK(dev.create_image(bad) == nullptr);
  bad = d;
  bad.extent = {0, 4};
  CHECK(dev.create_image(bad) == nullptr);
  bad = d;
  bad.extent = {16385, 4};
  CHECK(dev.create_image(bad) == nullptr);
  bad = d;
  bad.mip_levels = 7;   // 50 x 30 has six
  CHECK(dev.create_image(bad) == nullptr);
  bad = d;
  bad.usage |= graphics::kImageStorage;
  CHECK(dev.create_image(bad) == nullptr);
  bad = d;
  bad.stencil = true;
  CHECK(dev.create_image(bad) == nullptr);
  bad = d;
  bad.kind = graphics::TextureKind::Texture2DArray;
  bad.layers = 2;
  CHECK(dev.create_image(bad) == nullptr);
}

void test_modules_and_pipelines(AgxGraphicsDevice& dev) {
  graphics::IShaderModule* vs = module(dev, graphics::ShaderStage::Vertex, kVertexText);
  graphics::IShaderModule* fs = module(dev, graphics::ShaderStage::Fragment, kTexturedText);
  graphics::IShaderModule* all = module(dev, graphics::ShaderStage::Fragment, kAllTargetsText);
  CHECK(vs && fs && all && vs->stage() == graphics::ShaderStage::Vertex);
  CHECK(module(dev, graphics::ShaderStage::Vertex, "VERT\nNOT AN INSTRUCTION\nEND\n") == nullptr && dev.message()[0] != 0);
  CHECK(module(dev, graphics::ShaderStage::Geometry, kVertexText) == nullptr && module(dev, graphics::ShaderStage::Vertex, nullptr) == nullptr);
  graphics::ShaderModuleDesc gl;
  gl.stage = graphics::ShaderStage::Fragment;
  gl.tgsi = kPlainText;
  gl.tgsi_gl = true;
  CHECK(dev.create_shader_module(gl) == nullptr);
  gl.tgsi_gl = false;
  gl.writes_point_size = true;
  CHECK(dev.create_shader_module(gl) == nullptr);

  graphics::IPipeline* p = dev.create_graphics_pipeline(pipeline_desc(vs, fs, 1));
  CHECK(p != nullptr && p->constant_bytes() == kAgxGdPushConstantBytes);
  graphics::GraphicsPipelineDesc four = pipeline_desc(vs, all, 0);
  four.color_target_count = 4;
  graphics::IPipeline* p4 = dev.create_graphics_pipeline(four);
  CHECK(p4 != nullptr);
  // Refusals.
  CHECK(dev.create_graphics_pipeline(pipeline_desc(vs, fs, 0)) == nullptr);   // the program samples unit 0
  CHECK(dev.create_graphics_pipeline(pipeline_desc(fs, vs, 1)) == nullptr);
  CHECK(dev.create_graphics_pipeline(pipeline_desc(nullptr, fs, 1)) == nullptr);
  const auto refused = [&](void (*change)(graphics::GraphicsPipelineDesc&)) {
    graphics::GraphicsPipelineDesc d = pipeline_desc(vs, fs, 1);
    change(d);
    return dev.create_graphics_pipeline(d) == nullptr;
  };
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.multisample = true; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.alpha_to_coverage = true; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.line_mode = graphics::LineMode::AlphaAntialiased; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.fill_mode = graphics::FillMode::Point; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.logic_op_enable = true; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.clip_distances = 1; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.points.enable = true; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.depth_bias_modes = 2; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.color_target_count = 9; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.color_target_count = 0; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.attributes[1].format = graphics::VertexFormat::Bgra8Unorm; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.attributes[1].location = 0; }));   // two attributes at one input
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.attribute_count = 1; }));           // the program reads IN[1]
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) { d.vertex_stride = 18; }));             // not a multiple of the component size
  CHECK(refused([](graphics::GraphicsPipelineDesc& d) {
    d.blend.custom = d.blend.enable = true;
    d.blend.src_color = graphics::BlendFactor::Src1Color;
  }));
  // Accepted: blending with the constant, the other vertex formats, fill modes and the last vertex provoking.
  graphics::GraphicsPipelineDesc ok = pipeline_desc(vs, fs, 1);
  ok.blend.custom = ok.blend.enable = true;
  ok.blend.src_color = graphics::BlendFactor::ConstantColor;
  ok.blend.constant[0] = 0.5f;
  ok.attributes[1].format = graphics::VertexFormat::Unorm16x2;
  ok.fill_mode = graphics::FillMode::Wireframe;
  ok.provoking_last = true;
  graphics::IPipeline* p2 = dev.create_graphics_pipeline(ok);
  CHECK(p2 != nullptr);
  dev.destroy_pipeline(p2);
  dev.destroy_pipeline(p4);
  dev.destroy_pipeline(p);
  dev.destroy_shader_module(all);
  dev.destroy_shader_module(fs);
  dev.destroy_shader_module(vs);
  CHECK(dev.code_heap().program_count() == 0);
}

// --------------------------------------------------------------------------------------------------------------------- frames

struct Frame {
  AgxGraphicsDevice& dev;
  graphics::IImage* color = nullptr;
  graphics::IImage* depth = nullptr;
  graphics::IImage* texture = nullptr;
  graphics::IBuffer* vertices = nullptr;
  graphics::IBuffer* indices = nullptr;
  graphics::IShaderModule* vs = nullptr;
  graphics::IShaderModule* fs = nullptr;
  graphics::IPipeline* pipeline = nullptr;
  graphics::ICommandBuffer* commands = nullptr;
  explicit Frame(AgxGraphicsDevice& d) : dev(d) {}
  ~Frame() {
    dev.destroy_command_buffer(commands);
    dev.destroy_pipeline(pipeline);
    dev.destroy_shader_module(fs);
    dev.destroy_shader_module(vs);
    dev.destroy_buffer(indices);
    dev.destroy_buffer(vertices);
    dev.destroy_image(texture);
    dev.destroy_image(depth);
    dev.destroy_image(color);
  }
  bool make() {
    graphics::ImageDesc c;
    c.extent = {64, 32};
    c.usage = graphics::kImageColorAttachment | graphics::kImagePresent;
    color = dev.create_image(c);
    graphics::ImageDesc z = c;
    z.format = Format::D32Float;
    z.usage = graphics::kImageDepthAttachment;
    z.stencil = true;
    depth = dev.create_image(z);
    graphics::ImageDesc t;
    t.extent = {8, 8};
    t.format = Format::R8G8B8A8Unorm;
    t.usage = graphics::kImageSampled;
    texture = dev.create_image(t);
    vertices = dev.create_buffer(20 * 4, graphics::kBufferVertex);
    indices = dev.create_buffer(12, graphics::kBufferIndex);
    vs = module(dev, graphics::ShaderStage::Vertex, kVertexText);
    fs = module(dev, graphics::ShaderStage::Fragment, kTexturedText);
    if (!color || !depth || !texture || !vertices || !indices || !vs || !fs) return false;
    graphics::GraphicsPipelineDesc p = pipeline_desc(vs, fs, 1);
    p.depth_test = p.depth_write = true;
    pipeline = dev.create_graphics_pipeline(p);
    commands = dev.create_command_buffer();
    if (!pipeline || !commands) return false;
    std::vector<uint32_t> texels(64, 0xFF336699u);
    if (!texture->write_pixels(ArrayView<const uint32_t>(texels.data(), texels.size()))) return false;
    const float v[20] = {-1, -1, 0, 0, 0, 1, -1, 0, 1, 0, -1, 1, 0, 0, 1, 1, 1, 0, 1, 1};
    const uint16_t idx[6] = {0, 1, 2, 2, 1, 3};
    return vertices->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof(v)), true) &&
           indices->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(idx), sizeof(idx)), true);
  }
  graphics::RenderPassBegin pass() const {
    graphics::RenderPassBegin b;
    b.color = color;
    b.depth = depth;
    b.clear_color_value = {0.25f, 0.5f, 0.75f, 1.0f};
    b.clear_depth_value = 1.0f;
    b.clear_stencil_value = 7;
    return b;
  }
  // The frame of the tests: a clear, a draw and an indexed draw.
  void record(bool second_pass = false) {
    graphics::ICommandBuffer& c = *commands;
    c.begin();
    c.bind_pipeline(pipeline);
    c.bind_vertex_buffer(vertices, 0);
    c.bind_index_buffer(indices, graphics::IndexType::Uint16, 0);
    graphics::SamplerDesc s;
    s.filter = graphics::Filter::Linear;
    s.address_u = graphics::AddressMode::ClampToBorder;
    c.bind_texture(0, texture, s);
    const float constants[4] = {1, 1, 1, 1};
    c.push_constants(constants, sizeof(constants));
    c.begin_render_pass(pass());
    c.draw(3);
    c.draw_indexed(6, 0, 1);
    c.end_render_pass();
    if (second_pass) {
      graphics::RenderPassBegin load = pass();
      load.clear_color = load.clear_depth = load.clear_stencil = false;
      c.begin_render_pass(load);
      graphics::Rect2D scissor{4, 4, 16, 8};
      c.set_scissor(scissor);
      c.draw(3, 1);
      c.end_render_pass();
    }
    (void)c.end();
  }
};

void test_frame(Rig& rig, AgxClient& client, AgxGraphicsDevice& dev) {
  Frame f(dev);
  CHECK(f.make());
  if (!f.pipeline) return;
  f.record();
  const uint64_t passes = dev.passes_run();
  {
    FirmwareThread firmware(rig);
    CHECK(dev.submit(f.commands));
  }
  CHECK(dev.failure() == AgxGdFailure::None && dev.passes_run() == passes + 1 && dev.last_pass().draws == 2);
  const AgxRenderCommand& rc = dev.last_pass().info.command;
  CHECK(rc.width == 64 && rc.height == 32 && rc.depth.base == dev.gpu_address(f.depth) && rc.stencil.base == dev.stencil_address(f.depth) &&
        rc.isp_bgobjdepth == f32(1.0f));
  CHECK(dev.last_command_buffer().size() == 8 + 240);
  // The stream: barrier, initial PPP, then per draw a VDM state update, a PPP record and an index list; terminate.
  const std::vector<AgxStreamBlock> blocks = walk(dev);
  CHECK(blocks.size() == 9);
  if (blocks.size() == 9) {
    CHECK(blocks[2].kind == AgxBlockKind::VdmState && blocks[3].kind == AgxBlockKind::PppState && blocks[4].kind == AgxBlockKind::IndexList &&
          blocks[5].kind == AgxBlockKind::VdmState && blocks[7].kind == AgxBlockKind::IndexList && blocks[8].kind == AgxBlockKind::Terminate);
    const AgxDraw& d1 = blocks[4].draw;
    CHECK(!d1.indexed && d1.count == 3 && d1.instances == 1 && d1.start == 0 && d1.primitive == cs::Primitive::kTriangles);
    const AgxDraw& d2 = blocks[7].draw;
    CHECK(d2.indexed && d2.count == 6 && d2.start == 1 && d2.index_buffer == dev.gpu_address(f.indices) && d2.index_size == cs::IndexSize::kU16);
    AgxPppState s;
    ConstByteView record;
    CHECK(dev.general_arena().view(blocks[3].target, blocks[3].ppp_words * 4ull, &record) || dev.usc_arena().view(blocks[3].target, blocks[3].ppp_words * 4ull, &record));
    CHECK(agx_ppp_read(record, &s) == Status::Ok && s.has_fragment_shader && s.has_output_select && s.has_cull);
    // The fragment block's Texture record holds the bound image's descriptor (2D, its levels, its address).
    ConstByteView fb;
    const uint64_t block = client.plan().usc_base + s.fragment_shader_1.pipeline;
    for (uint64_t bytes = 256; bytes >= 16 && fb.size() == 0; bytes /= 2)
      if (!dev.usc_arena().view(block, bytes, &fb)) (void)dev.general_arena().view(block, bytes, &fb);
    uint64_t texture_buffer = 0;
    uint32_t walked = 0;
    CHECK(agx_walk_usc(fb, [&](const AgxUscEntry& e, ConstByteView r) {
            cs::USCTexture t;
            if (e.kind == AgxUscRecord::Texture && cs::unpack(r, &t)) texture_buffer = t.buffer;
            return true;
          }, &walked) == Status::Ok);
    uint8_t expected[kAgxDescriptorBytes] = {};
    AgxView view;
    view.format = agx_format("R8G8B8A8_UNORM");
    CHECK(dev.image_desc(f.texture) &&
          agx_texture_descriptor(*dev.image_desc(f.texture), *dev.plan(f.texture), dev.gpu_address(f.texture), view, ByteView(expected, sizeof(expected))) == Status::Ok);
    ConstByteView got;
    CHECK(texture_buffer != 0 && dev.general_arena().view(texture_buffer, kAgxDescriptorBytes, &got) && memcmp(got.data(), expected, sizeof(expected)) == 0);
  }
  CHECK((rc.isp_bgobjvals & 0xFF) == 7 && rc.bg.usc != 0 && rc.eot.usc != 0);

  // Two passes: the bindings of the first carry into the second (loads, a scissor).
  f.record(true);
  {
    FirmwareThread firmware(rig);
    CHECK(dev.submit(f.commands));
  }
  CHECK(dev.passes_run() == passes + 3 && dev.last_pass().draws == 1 && dev.last_pass().info.scissors >= 1);

  // present().
  struct Screen final : hardware::IGraphicsProcessingUnit {
    std::vector<uint32_t> got;
    uint32_t presents = 0;
    const char* name() const override { return "screen"; }
    bool initialize() override { return true; }
    void shutdown() override {}
    uint32_t mode_count() const override { return 1; }
    bool mode_info(uint32_t, hardware::DisplayMode*) const override { return false; }
    uint32_t current_mode() const override { return 0; }
    bool set_mode(uint32_t) override { return true; }
    uint32_t width() const override { return 64; }
    uint32_t height() const override { return 32; }
    void put_pixel(uint32_t, uint32_t, uint32_t) override {}
    void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void clear(uint32_t) override {}
    uint32_t glyph_width() const override { return 8; }
    uint32_t glyph_height() const override { return 16; }
    void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
    void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
    void blit(uint32_t, uint32_t, uint32_t w, uint32_t h, const uint32_t* p, uint32_t pitch) override {
      got.clear();
      for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) got.push_back(p[y * pitch + x]);
    }
    void present() override { ++presents; }
  } screen;
  std::vector<uint32_t> px(64 * 32);
  for (uint32_t i = 0; i < px.size(); ++i) px[i] = 0xFF000000u | i;
  CHECK(f.color->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  CHECK(!dev.present(f.color));   // no display
  dev.set_display(&screen);
  CHECK(dev.present(f.color) && screen.presents == 1 && screen.got == px);
  CHECK(!dev.present(f.texture) && !dev.present(f.depth) && !dev.present(nullptr));
  dev.set_display(nullptr);
}

void test_submit_failures(Rig& rig, AgxGraphicsDevice& dev) {
  Frame f(dev);
  CHECK(f.make());
  if (!f.pipeline) return;
  graphics::ICommandBuffer& c = *f.commands;
  FirmwareThread firmware(rig);
  const auto expect = [&](AgxGdFailure failure, int line) {
    const bool refused = !dev.submit(f.commands);
    if (!refused || dev.failure() != failure) {
      printf("  line %d: submit %s, failure %s (status %s)\n", line, refused ? "refused" : "accepted", agx_gd_failure_name(dev.failure()),
             status_name(dev.status()));
      ++g_failed;
    }
    if (refused && dev.last_submit_failure() == 0) ++g_failed;
  };
  const auto setup = [&]() {
    c.begin();
    c.bind_pipeline(f.pipeline);
    c.bind_vertex_buffer(f.vertices, 0);
    c.bind_texture(0, f.texture, graphics::SamplerDesc());
  };
  // A draw outside a pass.
  setup();
  c.draw(3);
  (void)c.end();
  expect(AgxGdFailure::BadDraw, __LINE__);
  // A pass that never ends, and an end without a begin.
  setup();
  c.begin_render_pass(f.pass());
  c.draw(3);
  (void)c.end();
  expect(AgxGdFailure::BadPass, __LINE__);
  c.begin();
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::BadPass, __LINE__);
  // Unsupported commands: a query, a resolve, a patch list, a view.
  setup();
  c.begin_render_pass(f.pass());
  c.begin_occlusion_query(0);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::Unsupported, __LINE__);
  setup();
  c.set_primitive_topology(graphics::PrimitiveTopology::PatchList);
  c.begin_render_pass(f.pass());
  c.draw(3);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::Unsupported, __LINE__);
  // No texture at the unit the program samples.
  c.begin();
  c.bind_pipeline(f.pipeline);
  c.bind_vertex_buffer(f.vertices, 0);
  c.begin_render_pass(f.pass());
  c.draw(3);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::TextureRefused, __LINE__);
  // A depth image bound as a texture.
  setup();
  c.bind_texture(0, f.depth, graphics::SamplerDesc());
  (void)c.end();
  expect(AgxGdFailure::TextureRefused, __LINE__);
  // A LOD bias.
  setup();
  graphics::SamplerDesc biased;
  biased.lod_bias = 1.0f;
  c.bind_texture(0, f.texture, biased);
  c.begin_render_pass(f.pass());
  c.draw(3);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::Unsupported, __LINE__);
  // No vertex buffer, a vertex buffer offset past its end, an index range past the buffer, a misaligned index offset.
  c.begin();
  c.bind_pipeline(f.pipeline);
  c.bind_texture(0, f.texture, graphics::SamplerDesc());
  c.begin_render_pass(f.pass());
  c.draw(3);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::BadDraw, __LINE__);
  setup();
  c.bind_vertex_buffer(f.vertices, 70);
  c.begin_render_pass(f.pass());
  c.draw(3);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::BadDraw, __LINE__);
  setup();
  c.bind_index_buffer(f.indices, graphics::IndexType::Uint16, 0);
  c.begin_render_pass(f.pass());
  c.draw_indexed(7);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::BadDraw, __LINE__);
  setup();
  c.bind_index_buffer(f.indices, graphics::IndexType::Uint32, 2);
  c.begin_render_pass(f.pass());
  c.draw_indexed(1);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::BadDraw, __LINE__);
  // No pipeline.
  c.begin();
  c.begin_render_pass(f.pass());
  c.draw(3);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::BadDraw, __LINE__);
  // A pass without a colour image, a texture as a target, a pass of another size, a layered pass.
  setup();
  graphics::RenderPassBegin p = f.pass();
  p.color = f.texture;
  c.begin_render_pass(p);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::BadPass, __LINE__);
  graphics::ImageDesc small;
  small.extent = {32, 32};
  graphics::IImage* other = dev.create_image(small);
  CHECK(other != nullptr);
  setup();
  p = f.pass();
  p.extra_colors[0] = other;
  c.begin_render_pass(p);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::BadPass, __LINE__);
  setup();
  p = f.pass();
  p.level[0] = 1;
  c.begin_render_pass(p);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::Unsupported, __LINE__);
  // A pipeline writing four targets in a pass of one.
  graphics::IShaderModule* all = module(dev, graphics::ShaderStage::Fragment, kAllTargetsText);
  graphics::GraphicsPipelineDesc four = pipeline_desc(f.vs, all, 0);
  four.color_target_count = 4;
  graphics::IPipeline* p4 = dev.create_graphics_pipeline(four);
  CHECK(p4 != nullptr);
  c.begin();
  c.bind_pipeline(p4);
  c.bind_vertex_buffer(f.vertices, 0);
  c.begin_render_pass(f.pass());
  c.draw(3);
  c.end_render_pass();
  (void)c.end();
  expect(AgxGdFailure::BadDraw, __LINE__);
  // ... and the same pipeline in a pass of four targets is drawn.
  graphics::IImage* extra[3] = {};
  for (graphics::IImage*& e : extra) {
    graphics::ImageDesc d;
    d.extent = {64, 32};
    e = dev.create_image(d);
  }
  p = f.pass();
  for (uint32_t i = 0; i < 3; ++i) p.extra_colors[i] = extra[i];
  c.begin();
  c.bind_pipeline(p4);
  c.bind_vertex_buffer(f.vertices, 0);
  c.begin_render_pass(p);
  c.draw(3);
  c.end_render_pass();
  (void)c.end();
  CHECK(dev.submit(f.commands));
  uint32_t present = 0;
  for (bool b : dev.last_pass().info.layout.present) present += b;
  CHECK(present == 4 && dev.last_pass().draws == 1);
  // A draw of nothing is skipped.
  setup();
  c.begin_render_pass(f.pass());
  c.draw(0);
  c.draw(3, 0, 0);
  c.end_render_pass();
  (void)c.end();
  CHECK(dev.submit(f.commands) && dev.last_pass().draws == 0);
  // A command buffer of no device, a recording that failed.
  graphics::CommandRecorder stranger(rig.arena);
  stranger.begin();
  (void)stranger.end();
  CHECK(!dev.submit(&stranger) && dev.failure() == AgxGdFailure::NotRecorded);
  c.begin();
  c.push_constants(nullptr, 16);
  expect(AgxGdFailure::NotRecorded, __LINE__);
  for (graphics::IImage* e : extra) dev.destroy_image(e);
  dev.destroy_pipeline(p4);
  dev.destroy_shader_module(all);
  dev.destroy_image(other);
}

// Out of memory at every allocation of a whole frame: every step fails cleanly, and nothing stays allocated.
void test_out_of_memory(Rig& rig, AgxClient& client) {
  const uint32_t buffers = client.live_buffers();
  bool done = false;
  for (uint64_t n = 0; !done && n < 4000; ++n) {
    AgxGraphicsDevice dev(rig.arena, client);
    CHECK(dev.initialize() == Status::Ok);
    rig.arena.fail_after(n);
    {
      Frame f(dev);
      if (f.make()) {
        f.record();
        FirmwareThread firmware(rig);
        done = dev.submit(f.commands);
      }
    }
    rig.arena.clear_failures();
    CHECK(dev.live_objects() == 0);
  }
  CHECK(done);
  CHECK(client.live_buffers() == buffers);
}

void run(const Combo& combo) {
  Rig rig(combo);
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  {
    std::unique_ptr<AgxClient> client(new AgxClient(rig.arena, rig.device));
    {
      AgxGraphicsDevice closed(rig.arena, *client);
      CHECK(closed.initialize() == Status::Invalid && !closed.ready() && closed.create_buffer(64, graphics::kBufferVertex) == nullptr &&
            closed.create_command_buffer() == nullptr);
    }
    CHECK(client->open() == Status::Ok);
    {
      AgxGraphicsDevice dev(rig.arena, *client);
      CHECK(dev.initialize() == Status::Ok && dev.ready());
      test_info(dev);
      test_buffers(dev);
      test_images(dev);
      test_modules_and_pipelines(dev);
      test_frame(rig, *client, dev);
      test_submit_failures(rig, dev);
      CHECK(dev.live_objects() == 0);
    }
    CHECK(client->live_buffers() == 0);
    test_out_of_memory(rig, *client);
    client->close();
  }
  rig.device.reap();
  rig.device.detach();
  CHECK(rig.gpu.stop() == Status::Ok);
  CHECK(rig.back_to_baseline());
}

}  // namespace

int main() {
  for (const Combo& combo : kCombos) run(combo);
  if (g_failed) {
    printf("AgxGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxGraphicsDeviceTest: all passed\n");
  return 0;
}
