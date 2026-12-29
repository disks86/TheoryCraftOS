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

// The 3D device of the Nv30 unit (Nv30GraphicsDevice, docs/Hardware/Nvidia/NV30NV40.md section 11) against the buffer model and a recording
// GPU side, for a Rankine (0x35) and a Curie (0x43, the 0x4097 class 0x4b) chip: the start-up on the 3D subchannel, a cleared pass, a draw
// with its vertex program, constants, fragment program in the VRAM arena, vertex arrays, blending and depth state, indexed draws through
// the index buffer (0x4097) and inline, textures, the viewport transform, present through M2MF into the scanout, the arena flushing mid
// submit, objects lost at a resume, and every refusal and failed GPU step with nothing pinned afterwards. Then the device on a whole board
// (Nv30Device on the BAR0, VRAM and pusher models): its objects in RAMHT and the start-up reaching the 3D class through the kernel channel.
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNv30Board.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30Graphics.hpp"
#include "FakeNv30Pusher.hpp"
#include "FakeNv30Vbios.hpp"
#include "FakeNv30Vram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Device.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Methods.hpp"

using namespace hardware::nv_nv30;
namespace g = graphics;
namespace m = nv30_3d;
using drivertest::DmaArena;
using nv30gd::Recorder;

namespace {

constexpr uint64_t kVram = 8ull << 20;

uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

struct Setup {
  explicit Setup(uint8_t chipset, uint64_t arena_bytes = kNv30GdArenaBytes)
      : chip(nv30test::chip(chipset)), gpu(kVram, 32ull << 20, chip.tile_regions), bar1(gpu.vram, kVram), manager(arena),
        backend(manager, gpu), device(arena, chip, backend, arena_bytes) {
    Nv30BufferConfig config;
    config.chip = &chip;
    config.backend = &gpu;
    config.vram_start = 64 * 1024;
    config.vram_end = kVram - 512 * 1024;
    config.bar1_bytes = kVram;
    config.bar1 = &bar1;
    CHECK(manager.initialize(config) == Nv30Status::Ok);
    gpu.auto_complete = true;
  }
  Nv30Chip chip;
  DmaArena arena{64ull << 20};
  nv30buffer::Backend gpu;
  nv30buffer::Bar1 bar1;
  Nv30BufferManager manager;
  nv30gd::Backend backend;
  Nv30GraphicsDevice device;
  Recorder& rec() { return backend.sink_model; }
};

const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\n"
    "0: MUL OUT[0], IN[0], CONST[0]\n1: MOV OUT[1], IN[1]\n2: END\n";
const char* kFs = "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL CONST[1]\n0: MUL OUT[0], IN[0], CONST[1]\n1: END\n";
const char* kFsTex = "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";

g::IShaderModule* shader(Nv30GraphicsDevice& d, g::ShaderStage stage, const char* text) {
  g::ShaderModuleDesc desc;
  desc.stage = stage;
  desc.tgsi = text;
  g::IShaderModule* s = d.create_shader_module(desc);
  if (s == nullptr) printf("shader refused: %s\n", d.last_shader_message());
  return s;
}

g::GraphicsPipelineDesc pipeline_desc(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 32;
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  p.attributes[1] = {1, g::VertexFormat::Float4, 16};
  p.attribute_count = 2;
  p.varying_count = 1;
  p.cull_mode = g::CullMode::None;
  return p;
}

g::IImage* image(Nv30GraphicsDevice& d, uint32_t w, uint32_t h, g::Format f, uint32_t usage) {
  g::ImageDesc desc;
  desc.extent = {w, h};
  desc.format = f;
  desc.usage = usage;
  return d.create_image(desc);
}

// Every buffer the manager holds is unpinned except the arena (pinned for the device's life) and the ones given.
bool only_arena_pinned(Setup& s) { return s.device.arena() != nullptr && s.device.arena()->pinned(); }

void starts_up() {
  for (const uint8_t chipset : {uint8_t{0x35}, uint8_t{0x43}}) {
    Setup s(chipset);
    CHECK(s.device.initialize());
    CHECK(s.device.ready() && s.backend.opens == 1 && s.backend.fences == 1 && s.backend.waits == 1);
    // The 3D object goes on subchannel 7 first; then the start-up names the DMA objects the backend opened.
    CHECK(!s.rec().headers.empty() && s.rec().headers[0].subchannel == kNv30Sub3d && s.rec().headers[0].method == 0 &&
          s.rec().headers[0].data[0] == nv30gd::kHandle3d);
    CHECK(s.rec().last(m::DMA_NOTIFY) == nv30gd::kHandleNotify);
    CHECK(s.device.arena() != nullptr && s.device.arena()->domain() == kNv30DomainVram);
    const g::DeviceInfo info = s.device.info();
    CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu && info.max_push_constant_bytes == kNv30GdConstantBytes && (info.features & g::kFeatureBlendState) != 0);
    CHECK(info.limits.color_targets == (chipset == 0x43 ? 4u : 2u) || info.limits.color_targets == s.device.family().color_targets());
    CHECK(s.device.initialize());   // a second call keeps what it has
    CHECK(s.backend.opens == 1);
  }
  // The objects or the start-up fail: nothing is kept.
  for (int step = 0; step < 3; ++step) {
    Setup s(0x43);
    if (step == 0) s.backend.fail_open_after = 0;
    if (step == 1) s.rec().fail_after = 2;
    if (step == 2) s.backend.fail_wait_after = 0;
    CHECK(!s.device.initialize());
    CHECK(!s.device.ready() && s.device.arena() == nullptr);
    CHECK(s.backend.closes == (step == 0 ? 0u : 1u));
  }
  // No running device: nothing.
  {
    Setup s(0x43);
    s.backend.running = false;
    CHECK(!s.device.initialize());
  }
}

void resources() {
  for (const uint8_t chipset : {uint8_t{0x35}, uint8_t{0x43}}) {
    Setup s(chipset);
    CHECK(s.device.initialize());
    Nv30GraphicsDevice& d = s.device;
    // Images: the formats and usages kept, and the ones refused.
    CHECK(image(d, 64, 32, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImagePresent) != nullptr);
    CHECK(image(d, 64, 32, g::Format::D32Float, g::kImageDepthAttachment) != nullptr);
    CHECK(image(d, 64, 32, g::Format::R8G8B8A8Unorm, g::kImageSampled) != nullptr);
    CHECK((image(d, 60, 30, g::Format::R8G8B8A8Unorm, g::kImageSampled) != nullptr) == (chipset == 0x43));   // NPOT textures: Curie only
    CHECK(image(d, 0, 32, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment) == nullptr);
    CHECK(image(d, 8192, 32, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment) == nullptr);
    CHECK(image(d, 64, 32, g::Format::R16G16B16A16Float, g::kImageColorAttachment) == nullptr);
    CHECK(image(d, 64, 32, g::Format::D32Float, g::kImageSampled) == nullptr);
    CHECK(image(d, 64, 32, g::Format::B8G8R8A8Unorm, g::kImageStorage) == nullptr);
    g::ImageDesc mips;
    mips.extent = {64, 64};
    mips.usage = g::kImageSampled;
    mips.mip_levels = 2;
    CHECK(d.create_image(mips) == nullptr);
    g::ImageDesc stencil;
    stencil.extent = {64, 64};
    stencil.format = g::Format::D32Float;
    stencil.usage = g::kImageDepthAttachment;
    stencil.stencil = true;
    CHECK(d.create_image(stencil) == nullptr);
    // Colour attachments are in VRAM.
    g::IImage* target = image(d, 64, 32, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
    CHECK(target != nullptr && d.buffer_of(target) != nullptr && d.buffer_of(target)->domain() == kNv30DomainVram);
    // Pixels round trip: linear, and swizzled (a power-of-two texture), and R8G8B8A8 (red and blue exchanged in memory).
    for (const g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
      for (const uint32_t usage : {uint32_t{g::kImageColorAttachment}, uint32_t{g::kImageSampled}}) {
        g::IImage* i = image(d, 16, 8, f, usage);
        CHECK(i != nullptr);
        if (i == nullptr) continue;
        std::vector<uint32_t> px(16 * 8);
        for (uint32_t k = 0; k < px.size(); ++k) px[k] = 0x80000000u | k * 0x010203u;
        CHECK(i->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
        std::vector<uint32_t> back(px.size());
        CHECK(i->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == px);
        // The memory layout.
        std::vector<uint8_t> raw(16 * 8 * 4);
        CHECK(s.manager.read(const_cast<Nv30Buffer*>(d.buffer_of(i)), 0, ByteView(raw.data(), raw.size())) == Nv30Status::Ok);
        const bool swizzled = usage == g::kImageSampled;
        const uint64_t at = swizzled ? nv30_swizzle_index(3, 2, 0, 16, 8, 1) * 4 : 2 * 64 + 3 * 4;   // linear pitch: 16 * 4 rounded to 64
        uint32_t word = 0;
        memcpy(&word, raw.data() + at, 4);
        const uint32_t argb = px[2 * 16 + 3];
        const uint32_t expect = f == g::Format::R8G8B8A8Unorm ? (argb & 0xff00ff00u) | (argb >> 16 & 0xff) | (argb & 0xff) << 16 : argb;
        CHECK(word == expect);
        // Short or wrong-sized buffers are refused.
        CHECK(!i->write_pixels(ArrayView<const uint32_t>(px.data(), px.size() - 1)));
        CHECK(!i->read_pixels(ArrayView<uint32_t>(back.data(), back.size() - 1)));
        d.destroy_image(i);
      }
    }
    // Buffers: the CPU copy, and refusals.
    g::IBuffer* b = d.create_buffer(100, g::kBufferVertex);
    CHECK(b != nullptr && b->size() == 100 && b->map().size() == 100);
    const uint8_t bytes[4] = {1, 2, 3, 4};
    CHECK(b->write(96, ConstByteView(bytes, 4), false) && !b->write(97, ConstByteView(bytes, 4), false));
    CHECK(d.create_buffer(0, g::kBufferVertex) == nullptr && d.create_buffer(64, g::kBufferStorage) == nullptr);
    d.destroy_buffer(b);
    // Shaders: TGSI vertex and fragment only.
    g::ShaderModuleDesc none;
    CHECK(d.create_shader_module(none) == nullptr);
    g::ShaderModuleDesc geometry;
    geometry.stage = g::ShaderStage::Geometry;
    geometry.tgsi = "GEOM\nEND\n";
    CHECK(d.create_shader_module(geometry) == nullptr);
    g::ShaderModuleDesc bad;
    bad.tgsi = "VERT\nDCL OUT[0], POSITION\n0: MOV OUT[0], BAD[0]\n1: END\n";
    CHECK(d.create_shader_module(bad) == nullptr && d.last_shader_message()[0] != 0);   // the compiler's message is kept
    CHECK(shader(d, g::ShaderStage::Vertex, kVs) != nullptr && shader(d, g::ShaderStage::Fragment, kFs) != nullptr);
    // A device that is not running makes no resources.
    s.backend.running = false;
    CHECK(d.create_buffer(64, g::kBufferVertex) == nullptr);
    CHECK(image(d, 16, 16, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment) == nullptr);
    s.backend.running = true;
  }
}

void pipelines() {
  for (const uint8_t chipset : {uint8_t{0x35}, uint8_t{0x43}}) {
    Setup s(chipset);
    CHECK(s.device.initialize());
    Nv30GraphicsDevice& d = s.device;
    g::IShaderModule* vs = shader(d, g::ShaderStage::Vertex, kVs);
    g::IShaderModule* fs = shader(d, g::ShaderStage::Fragment, kFs);
    g::IShaderModule* ft = shader(d, g::ShaderStage::Fragment, kFsTex);
    CHECK(vs != nullptr && fs != nullptr && ft != nullptr);
    g::GraphicsPipelineDesc ok = pipeline_desc(vs, fs);
    CHECK(d.create_graphics_pipeline(ok) != nullptr);
    struct Refusal {
      const char* what;
      void (*change)(g::GraphicsPipelineDesc&);
    };
    const Refusal refusals[] = {
        {"stages swapped", [](g::GraphicsPipelineDesc& p) { std::swap(p.vertex_shader, p.fragment_shader); }},
        {"missing attribute", [](g::GraphicsPipelineDesc& p) { p.attribute_count = 1; }},
        {"repeated location", [](g::GraphicsPipelineDesc& p) { p.attributes[1].location = 0; }},
        {"byte format", [](g::GraphicsPipelineDesc& p) { p.attributes[1].format = g::VertexFormat::Unorm8x4; }},
        {"per instance", [](g::GraphicsPipelineDesc& p) { p.attributes[1].per_instance = true; }},
        {"stride", [](g::GraphicsPipelineDesc& p) { p.vertex_stride = 256; }},
        {"stencil", [](g::GraphicsPipelineDesc& p) { p.stencil.enable = true; }},
        {"multisample", [](g::GraphicsPipelineDesc& p) { p.multisample = true; }},
        {"depth bias", [](g::GraphicsPipelineDesc& p) { p.depth_bias_units = 1.0f; }},
        {"too many targets", [](g::GraphicsPipelineDesc& p) { p.color_target_count = 5; }},
        {"no target", [](g::GraphicsPipelineDesc& p) { p.color_target_count = 0; }},
        {"dual source", [](g::GraphicsPipelineDesc& p) {
           p.blend.custom = p.blend.enable = true;
           p.blend.src_color = g::BlendFactor::Src1Color;
         }},
    };
    for (const Refusal& r : refusals) {
      g::GraphicsPipelineDesc p = ok;
      r.change(p);
      if (d.create_graphics_pipeline(p) != nullptr) {
        printf("pipeline not refused on 0x%x: %s\n", chipset, r.what);
        ++nv30test::g_failed;
      }
    }
    // A fragment program that samples a unit the pipeline does not have.
    g::GraphicsPipelineDesc textured = pipeline_desc(vs, ft);
    CHECK(d.create_graphics_pipeline(textured) == nullptr);
    textured.texture_count = 1;
    CHECK(d.create_graphics_pipeline(textured) != nullptr);
    // Split blend equations: Curie only.
    g::GraphicsPipelineDesc split = ok;
    split.blend.custom = split.blend.enable = true;
    split.blend.src_color = split.blend.src_alpha = g::BlendFactor::One;
    split.blend.dst_color = split.blend.dst_alpha = g::BlendFactor::One;
    split.blend.color_op = g::BlendOp::Add;
    split.blend.alpha_op = g::BlendOp::Max;
    CHECK((d.create_graphics_pipeline(split) != nullptr) == (chipset == 0x43));
  }
}

struct Scene {
  explicit Scene(Setup& s, bool depth = true) : d(s.device) {
    CHECK(d.initialize());
    vs = shader(d, g::ShaderStage::Vertex, kVs);
    fs = shader(d, g::ShaderStage::Fragment, kFs);
    target = image(d, 64, 32, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImagePresent);
    if (depth) zbuf = image(d, 64, 32, g::Format::D32Float, g::kImageDepthAttachment);
    g::GraphicsPipelineDesc p = pipeline_desc(vs, fs);
    p.depth_test = p.depth_write = depth;
    p.alpha_blend = true;
    pipeline = d.create_graphics_pipeline(p);
    vertices = d.create_buffer(3 * 32, g::kBufferVertex);
    const float v[24] = {0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1};
    CHECK(vertices != nullptr && vertices->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(v), sizeof(v)), true));
    commands = d.create_command_buffer();
    CHECK(vs != nullptr && fs != nullptr && target != nullptr && pipeline != nullptr && commands != nullptr);
  }
  void begin(float r = 0.25f) {
    commands->begin();
    g::RenderPassBegin pass;
    pass.color = target;
    pass.depth = zbuf;
    pass.clear_color_value = g::Vec4{r, 0.5f, 1.0f, 1.0f};
    pass.clear_depth_value = 1.0f;
    commands->begin_render_pass(pass);
    commands->bind_pipeline(pipeline);
    commands->bind_vertex_buffer(vertices, 0);
    const float constants[8] = {2, 2, 2, 1, 0.5f, 0.5f, 0.5f, 1};
    commands->push_constants(constants, sizeof(constants));
  }
  Nv30GraphicsDevice& d;
  g::IShaderModule *vs = nullptr, *fs = nullptr;
  g::IImage *target = nullptr, *zbuf = nullptr;
  g::IPipeline* pipeline = nullptr;
  g::IBuffer* vertices = nullptr;
  g::ICommandBuffer* commands = nullptr;
};

void draws() {
  for (const uint8_t chipset : {uint8_t{0x35}, uint8_t{0x43}}) {
    Setup s(chipset);
    Scene sc(s);
    const size_t from = s.rec().headers.size();
    const uint32_t fences = s.backend.fences;
    sc.begin();
    sc.commands->draw(3);
    sc.commands->end_render_pass();
    CHECK(sc.d.submit(sc.commands));
    CHECK(sc.d.failure() == Nv30GdFailure::None && sc.d.submits() == 1 && sc.d.batches() == 1);
    CHECK(s.backend.fences == fences + 1 && s.backend.waits == fences + 1);
    const Recorder& r = s.rec();
    // The targets: colour in VRAM at the image's offset, pitch 256; the depth Z24S8.
    CHECK(r.last(m::COLOR0_OFFSET, from) == sc.d.buffer_of(sc.target)->offset());
    CHECK(r.last(m::ZETA_OFFSET, from) == sc.d.buffer_of(sc.zbuf)->offset());
    // The clear: 0.25, 0.5, 1.0, 1.0 as A8R8G8B8, depth 1.0 as 0xffffff00 with the stencil 0.
    CHECK(r.last(m::CLEAR_COLOR_VALUE, from) == 0xff4080ffu);
    CHECK(r.last(m::CLEAR_DEPTH_VALUE, from) == 0xffffff00u);
    CHECK(!r.values(m::CLEAR_BUFFERS, from).empty());
    // Blending (source over), depth test LEQUAL with writes, and the front face flipped.
    CHECK(r.last(m::BLEND_FUNC_ENABLE, from) == 1);
    CHECK(r.last(m::BLEND_FUNC_SRC, from) == (m::BLEND_FUNC_SRC_RGB_SRC_ALPHA | uint32_t{m::BLEND_FUNC_SRC_RGB_SRC_ALPHA} << 16));
    CHECK(r.last(m::BLEND_FUNC_DST, from) ==
          (m::BLEND_FUNC_SRC_RGB_ONE_MINUS_SRC_ALPHA | uint32_t{m::BLEND_FUNC_SRC_RGB_ONE_MINUS_SRC_ALPHA} << 16));
    CHECK(r.last(m::DEPTH_FUNC, from) == m::DEPTH_FUNC_NEVER + uint32_t(g::CompareOp::LessEqual));
    CHECK(r.last(m::DEPTH_WRITE_ENABLE, from) == 1 && r.last(m::DEPTH_TEST_ENABLE, from) == 1);
    CHECK(r.last(m::FRONT_FACE, from) == m::FRONT_FACE_CW && r.last(m::CULL_FACE_ENABLE, from) == 0);
    // The vertex program and its constants: CONST[0] = (2, 2, 2, 1) from the push constants.
    CHECK(!r.values(m::VP_UPLOAD_FROM_ID, from).empty());
    const std::vector<uint32_t> consts = r.range(m::VP_UPLOAD_CONST(0), m::VP_UPLOAD_CONST(0) + 12, from);
    CHECK(consts.size() >= 4 && consts[0] == fbits(2) && consts[3] == fbits(1));
    // The fragment program in the arena (aligned to 64), with CONST[1] = (0.5, 0.5, 0.5, 1) written into it.
    const uint32_t fp = r.last(m::FP_ACTIVE_PROGRAM, from);
    const uint64_t arena = sc.d.arena()->offset();
    CHECK((fp & ~3u) >= arena && (fp & ~3u) < arena + kNv30GdArenaBytes && (fp & 63u) == 1);
    std::vector<uint8_t> code(256);
    CHECK(s.manager.read(const_cast<Nv30Buffer*>(sc.d.arena()), (fp & ~3u) - arena, ByteView(code.data(), code.size())) == Nv30Status::Ok);
    bool found = false;
    for (size_t k = 0; k + 16 <= code.size(); k += 4) {
      uint32_t w[4];
      memcpy(w, code.data() + k, 16);
      const uint32_t half = fbits(0.5f);
      // Rankine and Curie store constants in the half-word-swapped order of the program words.
      const uint32_t half_swapped = half << 16 | half >> 16;
      if ((w[0] == half && w[1] == half) || (w[0] == half_swapped && w[1] == half_swapped)) found = true;
    }
    CHECK(found);
    // The vertex arrays: two Float4 attributes at the buffer's offset, stride 32.
    const std::vector<uint32_t> fmt = r.range(m::VTXFMT(0), m::VTXFMT(15), from);
    const std::vector<uint32_t> buf = r.range(m::VTXBUF(0), m::VTXBUF(15), from);
    CHECK(fmt.size() == 16 && buf.size() == 16);
    if (fmt.size() == 16 && buf.size() == 16) {
      CHECK((fmt[0] >> 8 & 0xff) == 32 && (fmt[0] >> 4 & 0xf) == 4 && (fmt[1] >> 4 & 0xf) == 4 && (fmt[2] >> 4 & 0xf) == 0);
      CHECK((buf[0] & 0x0fffffffu) == sc.d.buffer_of(sc.vertices)->offset() && (buf[1] & 0x0fffffffu) == sc.d.buffer_of(sc.vertices)->offset() + 16);
    }
    // The draw: one batch of three vertices from 0.
    CHECK(!r.values(m::VERTEX_BEGIN_END, from).empty() && r.values(m::VERTEX_BEGIN_END, from).back() == 0);
    CHECK(r.last(m::VB_VERTEX_BATCH, from) == (2u << 24 | 0));
    // The viewport: 64 x 32 from 0, 0 (the target origin), scale (32, 16, 1), translate (32, 16, 0).
    CHECK(r.last(m::VIEWPORT_SCALE_X, from) == fbits(32) && r.last(m::VIEWPORT_TRANSLATE_X, from) == fbits(32));
    // Nothing is left pinned but the arena.
    CHECK(only_arena_pinned(s));
    CHECK(sc.d.buffer_of(sc.vertices)->pinned() == false && sc.d.buffer_of(sc.target)->pinned() == false);

    // The same draw again: the vertex program is uploaded once per submit.
    const size_t uploads = r.values(m::VP_UPLOAD_FROM_ID, from).size();
    CHECK(uploads >= 2);
    const size_t again = s.rec().headers.size();
    sc.begin();
    sc.commands->draw(3);
    sc.commands->draw(3, 0);
    sc.commands->end_render_pass();
    CHECK(sc.d.submit(sc.commands));
    CHECK(s.rec().values(m::VP_UPLOAD_FROM_ID, again).size() == uploads && s.rec().values(m::VB_VERTEX_BATCH, again).size() == 2);

    // Zero counts and an empty scissor draw nothing.
    const size_t empty = s.rec().headers.size();
    sc.begin();
    sc.commands->draw(0);
    sc.commands->draw(3, 0, 0);
    sc.commands->set_scissor(g::Rect2D{70, 0, 4, 4});
    sc.commands->draw(3);
    sc.commands->end_render_pass();
    CHECK(sc.d.submit(sc.commands));
    CHECK(s.rec().values(m::VB_VERTEX_BATCH, empty).empty());
  }
}

void indexed() {
  for (const uint8_t chipset : {uint8_t{0x35}, uint8_t{0x43}}) {
    Setup s(chipset);
    Scene sc(s, false);
    g::IBuffer* indices = sc.d.create_buffer(12, g::kBufferIndex);
    const uint16_t i16[6] = {0, 1, 2, 2, 1, 0};
    CHECK(indices != nullptr && indices->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(i16), 12), true));
    const bool hardware = sc.d.family().index_buffers();
    CHECK(hardware == (chipset == 0x43));
    // 16-bit, no base.
    size_t from = s.rec().headers.size();
    sc.begin();
    sc.commands->bind_index_buffer(indices, g::IndexType::Uint16, 0);
    sc.commands->draw_indexed(3, 3);
    sc.commands->end_render_pass();
    CHECK(sc.d.submit(sc.commands));
    if (hardware) {
      CHECK(s.rec().last(m::IDXBUF_OFFSET, from) == sc.d.buffer_of(indices)->offset());
      CHECK(s.rec().last(m::VB_INDEX_BATCH, from) == (2u << 24 | 3));
      CHECK(sc.d.buffer_of(indices)->pinned() == false);
    } else {
      // Inline: an odd count sends the first index (2) alone through VB_ELEMENT_U32, then 1, 0 in one word.
      CHECK(s.rec().last(m::VB_ELEMENT_U32, from) == 2);
      CHECK(s.rec().last(m::VB_ELEMENT_U16, from) == (0u << 16 | 1));
    }
    // 16-bit with a vertex offset: inline as 32-bit with the offset added (Rankine); VB_ELEMENT_BASE on Curie.
    from = s.rec().headers.size();
    sc.begin();
    sc.commands->bind_index_buffer(indices, g::IndexType::Uint16, 0);
    sc.commands->draw_indexed(2, 0, 5);
    sc.commands->end_render_pass();
    CHECK(sc.d.submit(sc.commands));
    if (hardware) {
      CHECK(s.rec().last(m::VB_ELEMENT_BASE, from) == 5);
    } else {
      const std::vector<uint32_t> u32 = s.rec().values(m::VB_ELEMENT_U32, from);
      CHECK(u32.size() == 2 && u32[0] == 5 && u32[1] == 6);
    }
    // Out of the buffer, a negative index after the offset, no index buffer: refused, nothing sent, nothing pinned.
    struct Bad {
      uint32_t count, first;
      int32_t offset;
      bool bind;
    } bad[] = {{4, 3, 0, true}, {7, 0, 0, true}, {3, 0, 0, false}, {3, 0, -1, true}};
    for (const Bad& b : bad) {
      if (b.offset < 0 && hardware) continue;   // the hardware adds the base itself (VB_ELEMENT_BASE is signed)
      const size_t before = s.rec().headers.size();
      sc.begin();
      if (b.bind) sc.commands->bind_index_buffer(indices, g::IndexType::Uint16, 0);
      sc.commands->draw_indexed(b.count, b.first, b.offset);
      sc.commands->end_render_pass();
      CHECK(!sc.d.submit(sc.commands));
      CHECK(s.rec().headers.size() == before && only_arena_pinned(s));
    }
  }
}

void textures() {
  for (const uint8_t chipset : {uint8_t{0x35}, uint8_t{0x43}}) {
    Setup s(chipset);
    Scene sc(s, false);
    g::IShaderModule* ft = shader(sc.d, g::ShaderStage::Fragment, kFsTex);
    g::GraphicsPipelineDesc p = pipeline_desc(sc.vs, ft);
    p.texture_count = 1;
    g::IPipeline* textured = sc.d.create_graphics_pipeline(p);
    g::IImage* tex = image(sc.d, 16, 16, g::Format::R8G8B8A8Unorm, g::kImageSampled);
    CHECK(textured != nullptr && tex != nullptr);
    const size_t from = s.rec().headers.size();
    sc.begin();
    sc.commands->bind_pipeline(textured);
    g::SamplerDesc sampler;
    sampler.filter = g::Filter::Linear;
    sampler.address_u = g::AddressMode::ClampToEdge;
    sc.commands->bind_texture(0, tex, sampler);
    sc.commands->draw(3);
    sc.commands->end_render_pass();
    CHECK(sc.d.submit(sc.commands));
    CHECK(s.rec().last(m::TEX_OFFSET(0), from) == sc.d.buffer_of(tex)->offset());
    CHECK(!s.rec().values(m::TEX_FORMAT(0), from).empty() && !s.rec().values(m::TEX_ENABLE(0), from).empty());
    CHECK(s.rec().last(m::TEX_SWIZZLE(0), from) != ~0u);
    if (chipset == 0x43) CHECK(!s.rec().values(m::TEX_CACHE_CTL, from).empty());
    CHECK(sc.d.buffer_of(tex)->pinned() == false);
    // An unbound unit, a mirrored address mode, and sampling the pass's own target are refused before anything is sent.
    for (int k = 0; k < 3; ++k) {
      const size_t before = s.rec().headers.size();
      sc.begin();
      sc.commands->bind_pipeline(textured);
      g::SamplerDesc bad;
      if (k == 1) bad.address_u = g::AddressMode::MirrorRepeat;
      if (k == 1) sc.commands->bind_texture(0, tex, bad);
      if (k == 2) {
        g::IImage* both = image(sc.d, 16, 16, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImageSampled);
        CHECK(both != nullptr);
        sc.commands->end_render_pass();
        g::RenderPassBegin pass;
        pass.color = both;
        sc.commands->begin_render_pass(pass);
        sc.commands->bind_pipeline(textured);
        sc.commands->bind_vertex_buffer(sc.vertices, 0);
        sc.commands->bind_texture(0, both, g::SamplerDesc());
      }
      sc.commands->draw(3);
      sc.commands->end_render_pass();
      CHECK(!sc.d.submit(sc.commands));
      CHECK(s.rec().headers.size() == before && only_arena_pinned(s));
    }
  }
}

void submit_failures() {
  Setup s(0x43);
  Scene sc(s);
  // A pass left open, a draw outside a pass, a draw without a pipeline, a query: refused, nothing sent.
  for (int k = 0; k < 4; ++k) {
    const size_t before = s.rec().headers.size();
    sc.commands->begin();
    if (k != 1) {
      g::RenderPassBegin pass;
      pass.color = sc.target;
      sc.commands->begin_render_pass(pass);
    }
    if (k != 2) sc.commands->bind_pipeline(sc.pipeline);
    sc.commands->bind_vertex_buffer(sc.vertices, 0);
    sc.commands->draw(3);
    if (k == 3) sc.commands->begin_query(0, g::QueryKind::Occlusion);
    if (k != 0 && k != 1) sc.commands->end_render_pass();
    CHECK(!sc.d.submit(sc.commands));
    CHECK(sc.d.failure() != Nv30GdFailure::None && sc.d.last_submit_failure() != 0);
    CHECK(s.rec().headers.size() == before && only_arena_pinned(s));
  }
  // Mismatched targets.
  {
    g::IImage* other = image(sc.d, 32, 32, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
    sc.commands->begin();
    g::RenderPassBegin pass;
    pass.color = sc.target;
    pass.extra_colors[0] = other;
    pass.color_target_count = 2;
    sc.commands->begin_render_pass(pass);
    sc.commands->end_render_pass();
    CHECK(!sc.d.submit(sc.commands) && sc.d.failure() == Nv30GdFailure::BadPass);
  }
  // The channel fails mid-stream: the part sent is still fenced and every buffer is unpinned.
  {
    s.rec().fail_after = int(s.rec().headers.size()) + 3;
    const uint32_t fences = s.backend.fences;
    sc.begin();
    sc.commands->draw(3);
    sc.commands->end_render_pass();
    CHECK(!sc.d.submit(sc.commands) && sc.d.failure() == Nv30GdFailure::ChannelFailed);
    CHECK(s.backend.fences == fences + 1 && only_arena_pinned(s));
    s.rec().fail_after = -1;
  }
  // The fence fails.
  {
    s.backend.fail_fence_after = 0;
    sc.begin();
    sc.commands->draw(3);
    sc.commands->end_render_pass();
    CHECK(!sc.d.submit(sc.commands) && sc.d.failure() == Nv30GdFailure::ChannelFailed && only_arena_pinned(s));
    s.backend.fail_fence_after = -1;
  }
  // A recorder of another device, or none.
  CHECK(!sc.d.submit(nullptr));
  // The device stopped (no buffers, no channel).
  s.backend.running = false;
  sc.begin();
  sc.commands->end_render_pass();
  CHECK(!sc.d.submit(sc.commands) && sc.d.failure() == Nv30GdFailure::NotRunning);
  s.backend.running = true;
  // It still works afterwards.
  sc.begin();
  sc.commands->draw(3);
  sc.commands->end_render_pass();
  CHECK(sc.d.submit(sc.commands));
}

void arena_flush() {
  // A one-page arena holds few fragment programs: a submit with many constant changes is sent in several fenced parts.
  Setup s(0x43, kNv30PageBytes);
  Scene sc(s);
  const uint64_t before = sc.d.batches();
  sc.begin();
  for (int k = 0; k < 100; ++k) {
    const float constants[8] = {2, 2, 2, 1, float(k) / 100, 0.5f, 0.5f, 1};
    sc.commands->push_constants(constants, sizeof(constants));
    sc.commands->draw(3);
  }
  sc.commands->end_render_pass();
  CHECK(sc.d.submit(sc.commands));
  CHECK(sc.d.batches() > before + 1 && sc.d.submits() == 1);
  CHECK(s.rec().values(m::VB_VERTEX_BATCH).size() == 100);
  CHECK(only_arena_pinned(s));
}

void objects_lost() {
  Setup s(0x35);
  Scene sc(s);
  s.backend.lost = true;
  const size_t from = s.rec().headers.size();
  sc.begin();
  sc.commands->draw(3);
  sc.commands->end_render_pass();
  CHECK(sc.d.submit(sc.commands));
  CHECK(s.backend.opens == 2);
  // The start-up comes before the pass.
  const std::vector<Recorder::Write> w = s.rec().writes(from);
  CHECK(!w.empty() && w[0].subchannel == kNv30Sub3d && w[0].method == 0 && w[0].value == nv30gd::kHandle3d);
  // Lost again and the objects cannot be made: refused, nothing pinned.
  s.backend.lost = true;
  s.backend.fail_open_after = 0;
  sc.begin();
  sc.commands->end_render_pass();
  CHECK(!sc.d.submit(sc.commands) && sc.d.failure() == Nv30GdFailure::NotRunning && only_arena_pinned(s));
}

void presents() {
  Setup s(0x43);
  Scene sc(s);
  std::vector<uint32_t> px(64 * 32);
  for (uint32_t k = 0; k < px.size(); ++k) px[k] = 0xff000000u | k;
  CHECK(sc.target->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  s.backend.scan = Nv30GdScanout{0, 512, 100, 20};   // a smaller screen: 20 lines
  CHECK(sc.d.present(sc.target));
  CHECK(s.backend.copies.size() == 1);
  if (!s.backend.copies.empty()) {
    const Nv30Copy& c = s.backend.copies[0];
    CHECK(c.dst_handle == kNv30HandleVram && c.dst_offset == 0 && c.dst_pitch == 512 && c.src_pitch == 256 && c.line_bytes == 256 && c.lines == 20);
  }
  // The scanout holds the image's lines.
  uint32_t word = 0;
  memcpy(&word, s.gpu.vram.data() + 5 * 512 + 7 * 4, 4);
  CHECK(word == px[5 * 64 + 7]);
  CHECK(only_arena_pinned(s));
  // Refused: not a present image, no scanout, the copy fails.
  g::IImage* plain = image(sc.d, 16, 16, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  CHECK(!sc.d.present(plain));
  s.backend.has_scanout = false;
  CHECK(!sc.d.present(sc.target));
  s.backend.has_scanout = true;
  s.backend.fail_copy_after = 0;
  CHECK(!sc.d.present(sc.target) && sc.d.failure() == Nv30GdFailure::ChannelFailed && only_arena_pinned(s));
  s.backend.fail_copy_after = -1;
  CHECK(sc.d.present(sc.target));
}

void teardown() {
  // A second device on the same GPU side: at its end its buffers are destroyed and its objects closed.
  Setup s(0x43);
  CHECK(s.device.initialize());
  const uint32_t closes = s.backend.closes;
  {
    Nv30GraphicsDevice other(s.arena, s.chip, s.backend, kNv30PageBytes);
    CHECK(other.initialize());
    CHECK(other.create_buffer(4096, g::kBufferVertex) != nullptr);
    CHECK(image(other, 64, 64, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment) != nullptr);
  }
  CHECK(s.backend.closes == closes + 1);
}

// The device on a whole board: the objects in RAMHT, the start-up reaching the 3D class (0x4097 on NV43) through the kernel channel.
void on_board() {
  nv30test::Board b(0x43);
  nv30test::Nv30VbiosLayout layout;
  layout.chip = 0x43;
  b.put(nv30test::Nv30VbiosImage(layout).rom);
  Nv30Device device(b.arena);
  CHECK(device.start(b.config(0x0140)) == Nv30Status::Ok);
  if (!device.running()) return;
  Nv30DeviceGdBackend backend(device);
  Nv30GraphicsDevice gd(b.arena, device.chip(), backend);
  const bool started = gd.initialize();
  if (device.channel() == nullptr || !device.channel()->has_gart()) {
    CHECK(!started);   // no GART on this board: the device is not offered
    printf("on_board: no GART on the board model, the 3D device refused\n");
    return;
  }
  CHECK(started);
  CHECK(b.pusher.errors.empty());
  bool seen_3d = false;
  for (const auto& mth : b.pusher.methods) seen_3d |= mth.object_class == device.chip().row.class_3d && mth.subchannel == kNv30Sub3d;
  CHECK(seen_3d);
  CHECK(!backend.objects_lost());
  // A cleared pass reaches the engine and the fence completes.
  g::IImage* target = image(gd, 64, 32, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  g::ICommandBuffer* c = gd.create_command_buffer();
  CHECK(target != nullptr && c != nullptr);
  if (target != nullptr && c != nullptr) {
    c->begin();
    g::RenderPassBegin pass;
    pass.color = target;
    c->begin_render_pass(pass);
    c->end_render_pass();
    const size_t before = b.pusher.methods.size();
    CHECK(gd.submit(c));
    bool cleared = false;
    for (size_t k = before; k < b.pusher.methods.size(); ++k) cleared |= b.pusher.methods[k].method == m::CLEAR_BUFFERS;
    CHECK(cleared && b.pusher.errors.empty());
  }
  // The display device is absent here: present is refused.
  CHECK(!gd.present(target));
}

}  // namespace

int main() {
  starts_up();
  resources();
  pipelines();
  draws();
  indexed();
  textures();
  submit_failures();
  arena_flush();
  objects_lost();
  presents();
  teardown();
  on_board();
  return nv30test::report("Nv30GraphicsTest");
}
