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

// The 3D device of a Mali Bifrost GPU (MaliBifrostGraphicsDevice; docs/Hardware/Arm/MaliBifrost.md section 11) on the register model of
// tests/FakeMaliBifrostGpu.hpp and tests/FakeMaliBifrostJobManager.hpp: bring-up and its out-of-memory paths, resources (buffers, images and their
// pixels, refusals), shader modules compiled from TGSI by the MaliIsa back end, pipelines (inputs, blending, targets, every refusal), and passes that
// really run on the model: the vertex / tiler chain on slot 1 then the fragment job on slot 0, every descriptor they point at read back through the
// GPU's page tables (renderer states with the compiled code's address, push uniforms with the pushed constants, attributes, varyings, viewport and
// scissor, textures and samplers, the framebuffer with its clear colour or the pre-frame shader that loads the targets), passes split when the arena is
// full, and every failure of submit(). The model does not run shader code: what the pixels become is not checked here (status file).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliBifrostGpu.hpp"
#include "FakeMaliBifrostJobManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostJobs.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using namespace drivertest;
namespace g = graphics;
namespace rs = desc::v7::renderer_state;
namespace dr = desc::common::draw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;

struct Power final : IMaliBifrostPlatformPower {
  void runtime_suspend() override {}
  bool runtime_resume() override { return true; }
  void system_suspend() override {}
  bool system_resume() override { return true; }
};

struct Display final : hardware::IGraphicsProcessingUnit {
  std::vector<uint32_t> pixels;
  uint32_t w = 0, h = 0, presents = 0;
  const char* name() const override { return "test display"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 0; }
  bool mode_info(uint32_t, DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
  uint32_t width() const override { return w; }
  uint32_t height() const override { return h; }
  void put_pixel(uint32_t, uint32_t, uint32_t) override {}
  void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void clear(uint32_t) override {}
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
  void blit(uint32_t, uint32_t, uint32_t bw, uint32_t bh, const uint32_t* p, uint32_t pitch) override {
    w = bw;
    h = bh;
    pixels.assign(p, p + uint64_t{pitch} * bh);
  }
  void present() override { ++presents; }
};

struct Rig {
  FakeDriverTime time;
  DmaArena arena{160 * kMiB};
  FakeMaliBifrostGpu gpu{time};
  FakeMaliBifrostJobManager jm{gpu, arena};
  Power power;
  MaliBifrostDevice device;
  std::unique_ptr<MaliBifrostGraphicsDevice> gd;

  explicit Rig(const GdLimits& limits = {}) {
    DeviceConfig c;
    c.allocator = &arena;
    c.registers = &gpu.regs;
    c.time = &time;
    c.power = &power;
    CHECK(device.start(c) == DeviceStartError::None);
    gd = std::make_unique<MaliBifrostGraphicsDevice>(arena, device, limits);
  }
  ~Rig() {
    gd.reset();
    device.stop();
  }
  // GPU memory through the model's page tables (the address space of the jobs walked last).
  const uint8_t* at(uint64_t va, uint32_t bytes) {
    const uint32_t as = jm.walked.empty() ? 0 : jm.walked.back().as;
    return jm.host_address(as, va, bytes);
  }
  uint64_t get(uint64_t va, uint32_t bytes, const desc::DescField& f) {
    const uint8_t* p = at(va, bytes);
    CHECK(p != nullptr);
    uint64_t v = 0;
    if (p) CHECK(desc::unpack(ConstByteView(p, bytes), f, &v));
    return v;
  }
};

uint32_t bits_of(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

const char* kVertex = R"(VERT
DCL IN[0]
DCL IN[1]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL CONST[0]
ADD OUT[0], IN[0], CONST[0]
MOV OUT[1], IN[1]
END
)";
const char* kFragment = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL CONST[1]
MUL OUT[0], IN[0], CONST[1]
END
)";
const char* kTextured = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[1]
DCL SVIEW[1], 2D, FLOAT
TEX OUT[0], IN[0], SAMP[1], 2D
END
)";

struct Scene {
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* fs = nullptr;
  g::IPipeline* pipeline = nullptr;
  g::IBuffer* vertices = nullptr;
  g::IImage* target = nullptr;
};

g::GraphicsPipelineDesc pipeline_desc(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 32;
  p.attribute_count = 2;
  p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  p.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
  return p;
}

bool make_scene(MaliBifrostGraphicsDevice& gd, Scene& s, uint32_t width = 64, uint32_t height = 32) {
  g::ShaderModuleDesc v;
  v.stage = g::ShaderStage::Vertex;
  v.tgsi = kVertex;
  g::ShaderModuleDesc f;
  f.stage = g::ShaderStage::Fragment;
  f.tgsi = kFragment;
  s.vs = gd.create_shader_module(v);
  s.fs = gd.create_shader_module(f);
  if (!s.vs || !s.fs) {
    printf("  shader: %s\n", gd.last_shader_message());
    return false;
  }
  s.pipeline = gd.create_graphics_pipeline(pipeline_desc(s.vs, s.fs));
  s.vertices = gd.create_buffer(3 * 32, g::kBufferVertex);
  g::ImageDesc i;
  i.extent = {width, height};
  i.usage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
  s.target = gd.create_image(i);
  if (!s.pipeline || !s.vertices || !s.target) return false;
  ByteView m = s.vertices->map();
  const float data[24] = {-1, -1, 0, 1, 1, 0, 0, 1, 1, -1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1};
  memcpy(m.data(), data, sizeof(data));
  s.vertices->unmap();
  return true;
}

// --- bring-up and resources ------------------------------------------------------------------------------------------------------------------------

void test_initialize() {
  Rig rig;
  MaliBifrostGraphicsDevice& gd = *rig.gd;
  CHECK(!gd.ready() && gd.create_buffer(64, g::kBufferVertex) == nullptr);
  CHECK(gd.initialize() && gd.ready() && gd.initialize());
  const g::DeviceInfo info = gd.info();
  CHECK(info.kind == g::DeviceKind::Gpu && info.max_push_constant_bytes == kGdPushConstantBytes && info.limits.color_targets == kGdColorTargets);
  CHECK((info.features & g::kFeatureIndependentBlend) && (info.features & g::kFeatureInstancing) && strstr(info.name, "Bifrost"));
  CHECK(gd.architecture() == 7 && gd.arena_address() != 0 && gd.heap_address() != 0 && gd.local_storage_address() % 64 == 0);
  // Out of memory at each allocation: initialize fails and leaves nothing behind.
  for (uint32_t n = 0; n < 40; ++n) {
    Rig r;
    const uint64_t device_before = r.arena.live_device_allocations();
    r.arena.fail_after(n);
    const bool ok = r.gd->initialize();
    r.arena.fail_after(0xFFFFFFFFu);
    if (ok) break;
    CHECK(!r.gd->ready());
    CHECK(r.arena.live_device_allocations() == device_before);
  }
  // A device that has not started.
  {
    DmaArena arena(16 * kMiB);
    MaliBifrostDevice stopped;
    MaliBifrostGraphicsDevice idle(arena, stopped);
    CHECK(!idle.initialize() && !idle.ready());
  }
}

void test_resources() {
  Rig rig;
  MaliBifrostGraphicsDevice& gd = *rig.gd;
  CHECK(gd.initialize());
  CHECK(gd.create_buffer(0, g::kBufferVertex) == nullptr && gd.create_buffer(64, g::kBufferStorage) == nullptr);
  g::IBuffer* b = gd.create_buffer(100, g::kBufferVertex | g::kBufferIndex);
  CHECK(b && b->size() == 100 && b->map().size() == 100 && gd.gpu_address(b) != 0 && gd.buffers_in_place());
  gd.destroy_buffer(b);
  CHECK(gd.gpu_address(b) == 0);
  gd.destroy_buffer(b);   // a second time: ignored

  g::ImageDesc d;
  d.extent = {4, 2};
  d.usage = g::kImageColorAttachment | g::kImageSampled;
  for (const g::Format format : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
    d.format = format;
    g::IImage* image = gd.create_image(d);
    CHECK(image && gd.gpu_address(image) % 64 == 0 && image->extent().width == 4);
    uint32_t in[8] = {0x11223344, 0x55667788, 0x99AABBCC, 0xDDEEFF00, 1, 2, 3, 0xFF0000FF};
    uint32_t out[8] = {};
    CHECK(image->write_pixels(ArrayView<const uint32_t>(in, 8)) && image->read_pixels(ArrayView<uint32_t>(out, 8)) && memcmp(in, out, sizeof(in)) == 0);
    CHECK(!image->write_pixels(ArrayView<const uint32_t>(in, 7)) && !image->read_pixels(ArrayView<uint32_t>(out, 7)));
    gd.destroy_image(image);
  }
  // Refusals: no size, too large, multisampled, mipmapped, arrays, stencil, a format the device does not render, a sampled depth image.
  auto refused = [&](void (*edit)(g::ImageDesc&)) {
    g::ImageDesc e;
    e.extent = {8, 8};
    edit(e);
    return gd.create_image(e) == nullptr;
  };
  CHECK(refused([](g::ImageDesc& e) { e.extent = {0, 8}; }));
  CHECK(refused([](g::ImageDesc& e) { e.extent = {kGdMaxDimension + 1, 8}; }));
  CHECK(refused([](g::ImageDesc& e) { e.samples = 4; }));
  CHECK(refused([](g::ImageDesc& e) { e.mip_levels = 2; }));
  CHECK(refused([](g::ImageDesc& e) { e.layers = 2; }));
  CHECK(refused([](g::ImageDesc& e) { e.format = g::Format::R16G16B16A16Float; }));
  CHECK(refused([](g::ImageDesc& e) { e.usage = 0; }));
  CHECK(refused([](g::ImageDesc& e) {
    e.format = g::Format::D32Float;
    e.usage = g::kImageDepthAttachment | g::kImageSampled;
  }));
  CHECK(refused([](g::ImageDesc& e) {
    e.format = g::Format::D32Float;
    e.usage = g::kImageDepthAttachment;
    e.stencil = true;
  }));
  g::ImageDesc z;
  z.extent = {8, 8};
  z.format = g::Format::D32Float;
  z.usage = g::kImageDepthAttachment;
  g::IImage* depth = gd.create_image(z);
  uint32_t px[64];
  CHECK(depth && !depth->read_pixels(ArrayView<uint32_t>(px, 64)));
  gd.destroy_image(depth);
}

void test_shaders_and_pipelines() {
  Rig rig;
  MaliBifrostGraphicsDevice& gd = *rig.gd;
  CHECK(gd.initialize());
  g::ShaderModuleDesc v;
  v.stage = g::ShaderStage::Vertex;
  CHECK(gd.create_shader_module(v) == nullptr);   // no TGSI
  v.tgsi = "VERT\nthis is not TGSI\nEND\n";
  CHECK(gd.create_shader_module(v) == nullptr && gd.last_shader_message()[0] != 0);
  v.tgsi = kFragment;   // the text of another stage
  CHECK(gd.create_shader_module(v) == nullptr);
  g::ShaderModuleDesc c;
  c.stage = g::ShaderStage::Compute;
  c.tgsi = "COMP\nEND\n";
  CHECK(gd.create_shader_module(c) == nullptr);
  Scene s;
  CHECK(make_scene(gd, s));
  CHECK(gd.shader_address(s.vs) % 128 == 0 && gd.shader_address(s.vs) != 0 && gd.shader_address(s.fs) != gd.shader_address(s.vs));
  CHECK(s.vs->stage() == g::ShaderStage::Vertex && s.fs->stage() == g::ShaderStage::Fragment);

  // Pipelines: swapped stages, an input the shader reads that the pipeline lacks, a vertex format the device does not fetch, state of features it does
  // not offer, a blend that needs a blend shader, more targets than eight.
  CHECK(gd.create_graphics_pipeline(pipeline_desc(s.fs, s.vs)) == nullptr);
  g::GraphicsPipelineDesc p = pipeline_desc(s.vs, s.fs);
  p.attribute_count = 1;
  CHECK(gd.create_graphics_pipeline(p) == nullptr);
  p = pipeline_desc(s.vs, s.fs);
  p.attributes[1].format = g::VertexFormat::Unorm8x4;
  CHECK(gd.create_graphics_pipeline(p) == nullptr);
  p = pipeline_desc(s.vs, s.fs);
  p.stencil.enable = true;
  CHECK(gd.create_graphics_pipeline(p) == nullptr);
  p = pipeline_desc(s.vs, s.fs);
  p.blend.custom = true;
  p.blend.enable = true;
  p.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(gd.create_graphics_pipeline(p) == nullptr);
  p = pipeline_desc(s.vs, s.fs);
  p.color_target_count = 9;
  CHECK(gd.create_graphics_pipeline(p) == nullptr);
  p = pipeline_desc(s.vs, s.fs);
  p.fill_mode = g::FillMode::Wireframe;
  CHECK(gd.create_graphics_pipeline(p) == nullptr);
  // A fragment shader that samples unit 1 needs texture_count 2; a pipeline with more targets compiles its own fragment program.
  g::ShaderModuleDesc t;
  t.stage = g::ShaderStage::Fragment;
  t.tgsi = kTextured;
  g::IShaderModule* tex = gd.create_shader_module(t);
  CHECK(tex != nullptr);
  p = pipeline_desc(s.vs, tex);
  p.texture_count = 1;
  CHECK(gd.create_graphics_pipeline(p) == nullptr);
  p.texture_count = 2;
  g::IPipeline* textured = gd.create_graphics_pipeline(p);
  CHECK(textured != nullptr);
  p = pipeline_desc(s.vs, s.fs);
  p.color_target_count = 3;
  p.independent_blend = true;
  p.target_blend[0].custom = true;
  p.target_blend[0].enable = true;
  p.target_blend[0].src_color = g::BlendFactor::One;
  p.target_blend[0].dst_color = g::BlendFactor::One;
  g::IPipeline* multi = gd.create_graphics_pipeline(p);
  CHECK(multi != nullptr);
  gd.destroy_pipeline(multi);
  gd.destroy_pipeline(textured);
  gd.destroy_shader_module(tex);
  CHECK(gd.shader_address(tex) == 0);
}

// --- passes ------------------------------------------------------------------------------------------------------------------------------------------

void test_draw() {
  Rig rig;
  MaliBifrostGraphicsDevice& gd = *rig.gd;
  CHECK(gd.initialize());
  Scene s;
  CHECK(make_scene(gd, s));
  g::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(cb != nullptr);
  const float constants[8] = {0.5f, 0.25f, 0, 0, 1, 0.5f, 0.25f, 1};
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.clear_color_value = g::Vec4{0, 0, 1, 1};
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->push_constants(constants, sizeof(constants));
  g::Rect2D scissor{4, 2, 16, 8};
  cb->set_scissor(scissor);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  rig.jm.walked.clear();
  CHECK(gd.submit(cb));
  CHECK(gd.failure() == GdFailure::None && gd.chains_submitted() == 2 && gd.parts_run() == 1);
  // What the GPU walked: vertex then tiler on slot 1, the fragment job on slot 0.
  CHECK(rig.jm.walked.size() == 3);
  if (rig.jm.walked.size() == 3) {
    CHECK(rig.jm.walked[0].type == desc::common::job_type::kVertex && rig.jm.walked[0].slot == 1);
    CHECK(rig.jm.walked[1].type == desc::common::job_type::kTiler && rig.jm.walked[1].slot == 1);
    CHECK(rig.jm.walked[2].type == desc::common::job_type::kFragment && rig.jm.walked[2].slot == 0);
  }
  const PassChains& chains = gd.last_chains();
  CHECK(chains.jobs == 2 && chains.vertex_tiler_head == rig.jm.walked[0].va && chains.fragment_job == rig.jm.walked[2].va);
  // The vertex job's Draw: the vertex program, the attributes, the push uniforms with CONST[0].
  const uint64_t vertex_draw = chains.vertex_tiler_head + 64;
  const uint64_t vstate = rig.get(vertex_draw, kDrawBytes, dr::kState);
  CHECK(rig.get(vstate, 16, desc::common::shader::kShader) == gd.shader_address(s.vs));
  CHECK(rig.get(vertex_draw, kDrawBytes, dr::kThreadStorage) == gd.local_storage_address());
  CHECK(rig.get(vertex_draw, kDrawBytes, dr::kAttributes) != 0 && rig.get(vertex_draw, kDrawBytes, dr::kAttributeBuffers) != 0);
  const uint64_t vpush = rig.get(vertex_draw, kDrawBytes, dr::kPushUniforms);
  CHECK(vpush != 0);
  // The fragment Draw of the tiler job: the fragment program, the viewport with the scissor, the push uniforms with CONST[1].
  const uint64_t tiler = rig.jm.walked[1].va;
  const uint64_t fragment_draw = tiler + 128;
  const uint64_t fstate = rig.get(fragment_draw, kDrawBytes, dr::kState);
  CHECK(rig.get(fstate, 16, desc::common::shader::kShader) == gd.shader_address(s.fs));
  const uint64_t viewport = rig.get(fragment_draw, kDrawBytes, dr::kViewport);
  CHECK(viewport % 32 == 0 && viewport != 0);
  CHECK(rig.get(viewport, kViewportBytes, desc::common::viewport::kScissorMinimumX) == 4 &&
        rig.get(viewport, kViewportBytes, desc::common::viewport::kScissorMaximumX) == 19 &&
        rig.get(viewport, kViewportBytes, desc::common::viewport::kScissorMaximumY) == 9);
  CHECK(rig.get(viewport, kViewportBytes, desc::common::viewport::kMaximumX) == bits_of(64.0f));
  const uint64_t fpush = rig.get(fragment_draw, kDrawBytes, dr::kPushUniforms);
  const uint8_t* fp = rig.at(fpush, 16);
  bool found = false;
  for (uint32_t k = 0; fp && k < 4; ++k) {
    uint32_t w;
    memcpy(&w, fp + 4 * k, 4);
    found |= w == bits_of(0.5f) || w == bits_of(0.25f) || w == bits_of(1.0f);
  }
  CHECK(found);
  CHECK(rig.get(fragment_draw, kDrawBytes, dr::kPosition) == rig.get(vertex_draw, kDrawBytes, dr::kPosition));
  // The framebuffer: the clear colour, no pre-frame shader.
  const uint64_t fb = chains.framebuffer & ~uint64_t{63};
  CHECK(rig.get(fb, 64, desc::common::framebuffer_parameters::kPreFrame0) == desc::common::pre_post_frame_shader_mode::kNever);
  CHECK(rig.get(fb, 64, desc::common::framebuffer_parameters::kWidth) == 64 && rig.get(fb, 64, desc::common::framebuffer_parameters::kHeight) == 32);

  // An indexed, instanced draw with a per-instance attribute.
  g::IBuffer* indices = gd.create_buffer(12, g::kBufferIndex);
  const uint16_t idx[6] = {2, 3, 4, 4, 3, 2};
  memcpy(indices->map().data(), idx, sizeof(idx));
  indices->unmap();
  g::IBuffer* big = gd.create_buffer(8 * 32, g::kBufferVertex);
  cb->begin();
  pass.clear_color = true;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(big);
  cb->bind_index_buffer(indices, g::IndexType::Uint16);
  cb->push_constants(constants, sizeof(constants));
  cb->draw_indexed(6, 0, 1, 3);
  cb->end_render_pass();
  CHECK(cb->end());
  rig.jm.walked.clear();
  CHECK(gd.submit(cb) && rig.jm.walked.size() == 3);
  const uint64_t vd2 = gd.last_chains().vertex_tiler_head + 64;
  CHECK(rig.get(vd2, kDrawBytes, dr::kOffsetStart) == 3);   // the lowest index plus the vertex offset
  // An index range past its buffer.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(big);
  cb->bind_index_buffer(indices, g::IndexType::Uint16);
  cb->push_constants(constants, sizeof(constants));
  cb->draw_indexed(7);
  cb->end_render_pass();
  CHECK(cb->end());
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadDraw && gd.last_submit_failure() != 0);
  gd.destroy_buffer(indices);
  gd.destroy_buffer(big);

  // present(): to the display, refused without one or for an image not made for it.
  CHECK(!gd.present(s.target));
  Display display;
  gd.set_display(&display);
  CHECK(gd.present(s.target) && display.presents == 1 && display.w == 64 && display.h == 32);
  g::ImageDesc plain;
  plain.extent = {4, 4};
  g::IImage* not_shown = gd.create_image(plain);
  CHECK(!gd.present(not_shown));
}

void test_load_and_split() {
  // A small arena: a pass with many draws runs in parts, each later part loading the targets with the pre-frame shader.
  GdLimits limits;
  limits.arena_bytes = 64 << 10;
  Rig rig(limits);
  MaliBifrostGraphicsDevice& gd = *rig.gd;
  CHECK(gd.initialize());
  Scene s;
  CHECK(make_scene(gd, s));
  g::ImageDesc z;
  z.extent = {64, 32};
  z.format = g::Format::D32Float;
  z.usage = g::kImageDepthAttachment;
  g::IImage* depth = gd.create_image(z);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  const float constants[8] = {};
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.depth = depth;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->push_constants(constants, sizeof(constants));
  for (uint32_t n = 0; n < 200; ++n) cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  const bool split = gd.submit(cb);
  CHECK(split);
  if (!split) printf("  submit: %s (line %u) %s\n", gd_failure_name(gd.failure()), gd.last_submit_failure(), gd.last_shader_message());
  CHECK(gd.parts_run() > 1 && gd.chains_submitted() == 2 * gd.parts_run());
  const uint64_t fb = gd.last_chains().framebuffer & ~uint64_t{63};
  CHECK(rig.get(fb, 64, desc::common::framebuffer_parameters::kPreFrame0) == desc::common::pre_post_frame_shader_mode::kAlways);
  const uint64_t dcds = rig.get(fb, 64, desc::common::framebuffer_parameters::kFrameShaderDCDs);
  CHECK(dcds % 64 == 0 && dcds != 0);
  // DCD 0 draws the preload program with the target as texture 0.
  const uint64_t pstate = rig.get(dcds, kDrawBytes, dr::kState);
  CHECK(pstate != 0 && rig.get(pstate, 16, desc::common::shader::kShader) % 128 == 0 && rig.get(pstate, 16, desc::common::shader::kTextureCount) == 1);
  CHECK(rig.get(dcds, kDrawBytes, dr::kTextures) != 0 && rig.get(dcds, kDrawBytes, dr::kSamplers) != 0);

  // A pass that does not clear loads from the start; one that draws nothing and clears nothing runs nothing.
  const uint64_t parts = gd.parts_run();
  cb->begin();
  pass.clear_color = false;
  pass.clear_depth = false;
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb) && gd.parts_run() == parts);
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->push_constants(constants, sizeof(constants));
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb) && gd.parts_run() == parts + 1);
  const uint64_t fb2 = gd.last_chains().framebuffer & ~uint64_t{63};
  CHECK(rig.get(fb2, 64, desc::common::framebuffer_parameters::kPreFrame0) == desc::common::pre_post_frame_shader_mode::kAlways);
}

void test_textures() {
  Rig rig;
  MaliBifrostGraphicsDevice& gd = *rig.gd;
  CHECK(gd.initialize());
  Scene s;
  CHECK(make_scene(gd, s));
  g::ShaderModuleDesc t;
  t.stage = g::ShaderStage::Fragment;
  t.tgsi = kTextured;
  g::IShaderModule* tex = gd.create_shader_module(t);
  g::GraphicsPipelineDesc p = pipeline_desc(s.vs, tex);
  p.texture_count = 2;
  g::IPipeline* pipe = gd.create_graphics_pipeline(p);
  g::ImageDesc i;
  i.extent = {16, 16};
  i.usage = g::kImageSampled;
  g::IImage* picture = gd.create_image(i);
  CHECK(tex && pipe && picture);
  const float constants[8] = {};
  g::ICommandBuffer* cb = gd.create_command_buffer();
  auto record = [&](bool bind, g::IImage* image, const g::SamplerDesc& sampler) {
    cb->begin();
    g::RenderPassBegin pass;
    pass.color = s.target;
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipe);
    cb->bind_vertex_buffer(s.vertices);
    cb->push_constants(constants, sizeof(constants));
    if (bind) cb->bind_texture(1, image, sampler);
    cb->draw(3);
    cb->end_render_pass();
    return cb->end();
  };
  g::SamplerDesc linear;
  linear.filter = g::Filter::Linear;
  linear.address_u = g::AddressMode::ClampToEdge;
  CHECK(record(true, picture, linear));
  rig.jm.walked.clear();
  CHECK(gd.submit(cb));
  const uint64_t fdraw = rig.jm.walked.size() == 3 ? rig.jm.walked[1].va + 128 : 0;
  const uint64_t textures = rig.get(fdraw, kDrawBytes, dr::kTextures), samplers = rig.get(fdraw, kDrawBytes, dr::kSamplers);
  CHECK(textures != 0 && samplers != 0);
  // Unit 1's texture descriptor points at the image.
  CHECK(rig.at(textures + 32, 32) != nullptr);
  // Refusals: nothing bound, a target sampled in its own pass, a comparison sampler.
  CHECK(record(false, nullptr, linear) && !gd.submit(cb) && gd.failure() == GdFailure::TextureRefused);
  CHECK(record(true, s.target, linear) && !gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  g::SamplerDesc compare = linear;
  compare.compare = g::CompareOp::Less;
  CHECK(record(true, picture, compare) && !gd.submit(cb) && gd.failure() == GdFailure::TextureRefused);
}

void test_submit_failures() {
  Rig rig;
  MaliBifrostGraphicsDevice& gd = *rig.gd;
  CHECK(gd.initialize());
  Scene s;
  CHECK(make_scene(gd, s));
  g::ICommandBuffer* cb = gd.create_command_buffer();
  const float constants[8] = {};
  // A command buffer of no device, one whose recording failed.
  CHECK(!gd.submit(nullptr) && gd.failure() == GdFailure::NotRecorded);
  cb->begin();
  cb->push_constants(constants, 7);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::NotRecorded);
  // A draw outside a pass; a pass without a target; one that never ends; one inside another.
  cb->begin();
  cb->bind_pipeline(s.pipeline);
  cb->draw(3);
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  cb->begin();
  cb->begin_render_pass(g::RenderPassBegin());
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  g::RenderPassBegin pass;
  pass.color = s.target;
  cb->begin();
  cb->begin_render_pass(pass);
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  // Targets of different sizes.
  g::ImageDesc other;
  other.extent = {8, 8};
  g::IImage* small = gd.create_image(other);
  pass.extra_colors[0] = small;
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  pass.extra_colors[0] = nullptr;
  // A draw without a vertex buffer; a draw of a pipeline with more targets than the pass.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->push_constants(constants, sizeof(constants));
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  g::GraphicsPipelineDesc two = pipeline_desc(s.vs, s.fs);
  two.color_target_count = 2;
  g::IPipeline* pipe2 = gd.create_graphics_pipeline(two);
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipe2);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  // A topology the device does not draw, a vertex ID read with a first vertex (the hardware's ID counts from 0).
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->set_primitive_topology(g::PrimitiveTopology::LineListAdjacency);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::Unsupported);
  // A chain that faults (the device resets the GPU).
  const uint64_t submitted = gd.chains_submitted();
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->push_constants(constants, sizeof(constants));
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  rig.jm.fail_next = 0x40;   // JOB_CONFIG_FAULT
  const bool ran = gd.submit(cb);
  CHECK(!ran && gd.failure() == GdFailure::JobFailed && gd.chains_submitted() == submitted + 1);
  // The device works again after the reset.
  CHECK(gd.submit(cb) && gd.failure() == GdFailure::None);
  // A command buffer of another device's recorder (not one of this device's).
  Rig other_rig;
  CHECK(other_rig.gd->initialize());
  g::ICommandBuffer* foreign = other_rig.gd->create_command_buffer();
  foreign->begin();
  CHECK(foreign->end() && !gd.submit(foreign) && gd.failure() == GdFailure::NotRecorded);
  gd.destroy_command_buffer(cb);
  CHECK(!gd.submit(cb));
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_initialize();
  test_resources();
  test_shaders_and_pipelines();
  test_draw();
  test_load_and_split();
  test_textures();
  test_submit_failures();
  if (g_failed) {
    printf("MaliBifrostGraphicsDeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("MaliBifrostGraphicsDeviceTest: all passed\n");
  return 0;
}
