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

// Vc6V3dGraphicsDevice (graphics::IGraphicsDevice over Vc6V3dDevice) on 4.2 and 7.1, against the job-taking FakeVc6V3dGpu (which does not run
// control lists) and the QPU model of FakeVc6V3dQpu.hpp: the device information, buffers and images in the layouts of section 9.5 (pixels
// checked at the addresses Vc6V3dLayout gives), a pass with a triangle (the bin and render jobs started with the lists the device built, every
// packet of both lists checked by the codec, the shader state and attribute records decoded, the vertex and fragment shaders run on the QPU
// model with the uniform streams the device wrote), indexed and instanced draws, blend, depth and cull state in Cfg Bits, a texture's TMU
// state, mip generation on the TFU (11.8), a pass split into parts when the arena fills, presenting, and the failure paths: objects of no
// device, commands outside a pass, refused state, unsupported commands, a hung job, allocation failure.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeMonitors.hpp"
#include "FakeVc6V3dGpu.hpp"
#include "FakeVc6V3dQpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPacketCodec.hpp"

using namespace hardware::vc6_v3d;
namespace g = graphics;
using drivertest::FakeVc6V3dBoard;
using vc6test::bitsf;
using vc6test::fbits;
using vc6test::Lanes;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kVersions[] = {42, 71};

struct Rig {
  FakeVc6V3dBoard board;
  vc6test::HostAllocator alloc;
  Vc6V3dDevice device;
  std::unique_ptr<Vc6V3dShaderBackend> backend;
  std::unique_ptr<Vc6V3dGraphicsDevice> gd;
  explicit Rig(uint32_t version, GdLimits limits = {}) : board(version) {
    CHECK(device.start(board.config(chip_for(board.device))) == Vc6V3dDevice::StartError::None);
    backend = std::make_unique<Vc6V3dShaderBackend>(alloc, version);
    gd = std::make_unique<Vc6V3dGraphicsDevice>(alloc, device, *backend, limits);
    CHECK(gd->initialize());
  }
  ~Rig() {
    gd.reset();
    device.stop();
  }
  bool clean() const {
    const std::vector<std::string> v = board.gpu.violations();
    for (const std::string& line : v) printf("  violation: %s\n", line.c_str());
    return v.empty();
  }
  std::vector<drivertest::FakeVc6V3dGpu::StartedJob> jobs(char kind) const {
    std::vector<drivertest::FakeVc6V3dGpu::StartedJob> out;
    for (const auto& j : board.gpu.started())
      if (j.kind == kind) out.push_back(j);
    return out;
  }
};

uint32_t word_at(ConstByteView v, uint64_t at) {
  return uint32_t(v[at]) | uint32_t(v[at + 1]) << 8 | uint32_t(v[at + 2]) << 16 | uint32_t(v[at + 3]) << 24;
}

const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* kFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
// A fragment shader that also adds a constant (CONST[0]) and a texture sample.
const char* kFsTex =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL CONST[0]\nDCL TEMP[0]\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D\nADD OUT[0], TEMP[0], CONST[0]\nEND\n";

g::IShaderModule* module(Vc6V3dGraphicsDevice& gd, g::ShaderStage stage, const char* text) {
  g::ShaderModuleDesc d;
  d.stage = stage;
  d.tgsi = text;
  return gd.create_shader_module(d);
}

// Position (vec4) and colour (vec4) per vertex, 32 bytes.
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

struct Scene {
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* fs = nullptr;
  g::IPipeline* pipeline = nullptr;
  g::IBuffer* vertices = nullptr;
  g::IImage* target = nullptr;
};

constexpr float kTri[3][8] = {{-0.5f, -0.5f, 0.25f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                              {0.5f, -0.5f, 0.25f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f},
                              {0.0f, 0.5f, 0.25f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f}};

Scene make_scene(Rig& r, uint32_t w = 64, uint32_t h = 32, const char* fs_text = kFs) {
  Scene s;
  s.vs = module(*r.gd, g::ShaderStage::Vertex, kVs);
  s.fs = module(*r.gd, g::ShaderStage::Fragment, fs_text);
  CHECK(s.vs && s.fs);
  g::GraphicsPipelineDesc d = pipeline_desc(s.vs, s.fs);
  if (fs_text == kFsTex) d.texture_count = 1;
  s.pipeline = r.gd->create_graphics_pipeline(d);
  CHECK(s.pipeline);
  if (!s.pipeline) printf("  shader: %s\n", r.gd->last_shader_message());
  s.vertices = r.gd->create_buffer(sizeof(kTri), g::kBufferVertex);
  CHECK(s.vertices);
  if (s.vertices) {
    ByteView m = s.vertices->map();
    memcpy(m.data(), kTri, sizeof(kTri));
    s.vertices->unmap();
  }
  g::ImageDesc id;
  id.extent = {w, h};
  id.usage = g::kImageColorAttachment | g::kImagePresent;
  s.target = r.gd->create_image(id);
  CHECK(s.target);
  return s;
}

g::RenderPassBegin clear_pass(g::IImage* target, float red = 0.0f) {
  g::RenderPassBegin p;
  p.color = target;
  p.clear_color = true;
  p.clear_color_value = {red, 0.25f, 0.5f, 1.0f};
  return p;
}

// The BCL packets (layout, offset) of the last part.
struct Packet {
  uint16_t layout;
  uint64_t offset;
};
std::vector<Packet> packets(uint32_t version, ConstByteView list, cl::ListKind kind) {
  std::vector<Packet> out;
  uint64_t at = 0;
  while (at < list.size()) {
    cl::Decoded d;
    ConstByteView rest;
    if (!list.try_subview(at, list.size() - at, &rest) || cl::decode(version, kind, rest, &d) != cl::CodecError::None || d.bytes == 0) break;
    out.push_back({d.layout, at});
    at += d.bytes;
  }
  return out;
}
uint64_t field(uint16_t layout, ConstByteView bytes, uint8_t f) {
  uint64_t v = 0;
  CHECK(cl::field_value(layout, bytes, f, &v));
  return v;
}

uint8_t sel(bool v71, uint8_t field71, uint8_t field42) { return v71 ? field71 : field42; }

// The generic tile list the rendering list names (where the loads and stores are).
ConstByteView generic_list(Rig& r, uint32_t v, ConstByteView rcl) {
  for (const Packet& p : packets(v, rcl, cl::ListKind::Rendering))
    if (p.layout == cl::kStartAddressOfGenericTileList) {
      const ConstByteView at = rcl.subview(p.offset, rcl.size() - p.offset);
      const uint64_t start = field(p.layout, at, cl::start_address_of_generic_tile_list::kStart);
      const uint64_t end = field(p.layout, at, cl::start_address_of_generic_tile_list::kEnd);
      if (end > start) return r.gd->cpu_view(uint32_t(start), end - start);
    }
  return ConstByteView();
}

// ---------------------------------------------------------------------------------------------------------------------------------------------

void test_info() {
  for (uint32_t v : kVersions) {
    Rig r(v);
    const g::DeviceInfo i = r.gd->info();
    CHECK(i.kind == g::DeviceKind::Gpu && i.accelerated);
    CHECK(strcmp(i.name, v == 42 ? "Broadcom V3D 4.2" : "Broadcom V3D 7.1") == 0);
    CHECK(i.features == (g::kFeatureBlendState | g::kFeatureInstancing | g::kFeatureLines | g::kFeatureMultipleTargets |
                         g::kFeatureIndependentBlend | g::kFeatureAddressModes));
    CHECK(i.features2 == 0 && i.features3 == 0 && i.features4 == 0);
    CHECK(i.limits.color_targets == 4 && i.limits.vertex_attributes == 16 && i.limits.vertex_buffers == 8 && i.limits.texture_units == 16);
    CHECK(i.blend_constant && i.max_push_constant_bytes == kGdPushConstantBytes);
    CHECK(r.gd->max_image_dimension() == kGdMaxDimension);
    CHECK(r.gd->buffers_in_place());
    CHECK(r.clean());
  }
  // A device that has not started, or a backend of another version, gives no 3D device.
  {
    FakeVc6V3dBoard board(42);
    vc6test::HostAllocator alloc;
    Vc6V3dDevice device;
    Vc6V3dShaderBackend backend(alloc, 42);
    Vc6V3dGraphicsDevice gd(alloc, device, backend);
    CHECK(!gd.initialize() && !gd.ready());
    CHECK(gd.create_buffer(64, g::kBufferVertex) == nullptr);
    CHECK(device.start(board.config(chip_for(board.device))) == Vc6V3dDevice::StartError::None);
    Vc6V3dShaderBackend other(alloc, 71);
    Vc6V3dGraphicsDevice wrong(alloc, device, other);
    CHECK(!wrong.initialize());
    device.stop();
  }
}

void test_buffers() {
  for (uint32_t v : kVersions) {
    Rig r(v);
    g::IBuffer* b = r.gd->create_buffer(100, g::kBufferVertex | g::kBufferIndex);
    CHECK(b && b->size() == 100 && b->map().size() == 100);
    CHECK(r.gd->gpu_address(b) != 0 && (r.gd->gpu_address(b) & 4095) == 0);
    ByteView m = b->map();
    m[99] = 0x5A;
    b->unmap_range(96, 4, true);
    CHECK(b->read_back() && b->map()[99] == 0x5A);
    CHECK(r.gd->create_buffer(0, g::kBufferVertex) == nullptr);
    CHECK(r.gd->create_buffer(64, 1u << 7) == nullptr);   // a usage of a feature not offered
    r.gd->destroy_buffer(b);
    CHECK(r.gd->gpu_address(b) == 0);
    r.gd->destroy_buffer(b);   // (twice: nothing)
    CHECK(r.clean());
  }
}

void test_images() {
  for (uint32_t v : kVersions) {
    Rig r(v);
    for (g::Format format : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
      g::ImageDesc d;
      d.extent = {37, 21};
      d.format = format;
      d.usage = g::kImageSampled | g::kImageColorAttachment;
      g::IImage* image = r.gd->create_image(d);
      CHECK(image && image->extent().width == 37 && image->mip_levels() == 1);
      if (!image) continue;
      std::vector<uint32_t> px(37 * 21);
      for (uint32_t i = 0; i < px.size(); ++i) px[i] = 0x80000000u | i * 0x010203u;
      CHECK(image->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
      // The word in memory at the place the layout gives: 0xAARRGGBB for B8G8R8A8, red and blue swapped for R8G8B8A8.
      const ImageLayout* layout = r.gd->layout(image);
      CHECK(layout != nullptr);
      const ConstByteView memory = r.gd->cpu_view(r.gd->gpu_address(image), layout->bytes);
      CHECK(memory.size() == layout->bytes);
      for (uint32_t y : {0u, 7u, 20u})
        for (uint32_t x : {0u, 5u, 36u}) {
          uint64_t at = 0;
          CHECK(block_offset(layout->levels[0], 4, x, y, &at));
          const uint32_t want = px[y * 37 + x];
          const uint32_t swapped = (want & 0xFF00FF00u) | (want >> 16 & 0xFF) | (want & 0xFF) << 16;
          CHECK(word_at(memory, layout->levels[0].offset + at) == (format == g::Format::B8G8R8A8Unorm ? want : swapped));
        }
      std::vector<uint32_t> back(px.size());
      CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == px);
      // write_rect and its bounds
      const uint32_t patch[6] = {1, 2, 3, 4, 5, 6};
      CHECK(image->write_rect({35, 19, 2, 2}, ArrayView<const uint32_t>(patch, 6), 3));
      CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back[19 * 37 + 35] == 1 && back[20 * 37 + 36] == 5);
      CHECK(!image->write_rect({36, 19, 2, 2}, ArrayView<const uint32_t>(patch, 6), 3));
      CHECK(!image->write_rect({-1, 0, 1, 1}, ArrayView<const uint32_t>(patch, 6), 3));
      CHECK(!image->write_rect({0, 0, 3, 2}, ArrayView<const uint32_t>(patch, 5), 3));
      CHECK(!image->write_pixels(ArrayView<const uint32_t>(px.data(), px.size() - 1)));
      CHECK(!image->generate_mipmaps());   // one level
      r.gd->destroy_image(image);
    }
    // Mip levels, each written and read on its own.
    {
      g::ImageDesc d;
      d.extent = {16, 8};
      d.usage = g::kImageSampled;
      d.mip_levels = 5;
      g::IImage* image = r.gd->create_image(d);
      CHECK(image && image->mip_levels() == 5);
      for (uint32_t level = 0; image && level < 5; ++level) {
        const uint32_t w = minify(16, level), h = minify(8, level);
        std::vector<uint32_t> px(w * h, 0xFF000000u | level * 0x111111u), back(w * h);
        CHECK(image->write_mip_pixels(level, ArrayView<const uint32_t>(px.data(), px.size())));
        CHECK(image->read_mip_pixels(level, ArrayView<uint32_t>(back.data(), back.size())) && back == px);
      }
      if (image) {
        std::vector<uint32_t> px(1);
        CHECK(!image->write_mip_pixels(5, ArrayView<const uint32_t>(px.data(), 1)));
      }
    }
    // Depth: an attachment, no pixel access.
    {
      g::ImageDesc d;
      d.extent = {8, 8};
      d.format = g::Format::D32Float;
      d.usage = g::kImageDepthAttachment;
      g::IImage* depth = r.gd->create_image(d);
      CHECK(depth);
      std::vector<uint32_t> px(64);
      CHECK(depth && !depth->read_pixels(ArrayView<uint32_t>(px.data(), 64)) && !depth->write_pixels(ArrayView<const uint32_t>(px.data(), 64)));
    }
    // Refusals.
    auto refused = [&](void (*edit)(g::ImageDesc&)) {
      g::ImageDesc d;
      d.extent = {8, 8};
      edit(d);
      return r.gd->create_image(d) == nullptr;
    };
    CHECK(refused([](g::ImageDesc& d) { d.extent = {0, 8}; }));
    CHECK(refused([](g::ImageDesc& d) { d.extent = {4097, 8}; }));
    CHECK(refused([](g::ImageDesc& d) { d.layers = 2; }));
    CHECK(refused([](g::ImageDesc& d) { d.samples = 4; }));
    CHECK(refused([](g::ImageDesc& d) { d.mip_levels = 5; }));   // 8 x 8 has four
    CHECK(refused([](g::ImageDesc& d) { d.mip_levels = 0; }));
    CHECK(refused([](g::ImageDesc& d) { d.usage = g::kImageStorage; }));
    CHECK(refused([](g::ImageDesc& d) { d.format = g::Format::D32Float, d.usage = g::kImageDepthAttachment | g::kImageSampled; }));
    CHECK(refused([](g::ImageDesc& d) { d.format = g::Format::D32Float, d.usage = g::kImageDepthAttachment, d.stencil = true; }));
    CHECK(refused([](g::ImageDesc& d) { d.format = g::Format::R16G16B16A16Float; }));
    CHECK(refused([](g::ImageDesc& d) { d.kind = g::TextureKind::TextureCube; }));
    CHECK(r.clean());
  }
}

void test_modules_and_pipelines() {
  for (uint32_t v : kVersions) {
    Rig r(v);
    g::IShaderModule* vs = module(*r.gd, g::ShaderStage::Vertex, kVs);
    g::IShaderModule* fs = module(*r.gd, g::ShaderStage::Fragment, kFs);
    CHECK(vs && fs && vs->stage() == g::ShaderStage::Vertex);
    CHECK(module(*r.gd, g::ShaderStage::Vertex, "VERT\nNOT AN OPCODE\nEND\n") == nullptr);
    CHECK(module(*r.gd, g::ShaderStage::Vertex, kFs) == nullptr);   // a fragment program as a vertex module
    CHECK(module(*r.gd, g::ShaderStage::Compute, kVs) == nullptr);
    g::ShaderModuleDesc none;
    CHECK(r.gd->create_shader_module(none) == nullptr);   // no TGSI
    CHECK(r.gd->create_graphics_pipeline(pipeline_desc(vs, fs)) != nullptr);
    auto refused = [&](void (*edit)(g::GraphicsPipelineDesc&)) {
      g::GraphicsPipelineDesc d = pipeline_desc(vs, fs);
      edit(d);
      return r.gd->create_graphics_pipeline(d) == nullptr;
    };
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.attributes[1].format = g::VertexFormat::Unorm8x4; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.attributes[1].location = 0; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.attributes[1].slot = 8; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.color_target_count = 5; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.color_target_count = 0; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stencil.enable = true; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.depth_bias.constant = 1.0f; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.fill_mode = g::FillMode::Wireframe; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.multisample = true; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.logic_op_enable = true; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.stream_output_count = 1; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.blend.custom = true, d.blend.enable = true, d.blend.src_color = g::BlendFactor::Src1Color; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) {
      d.color_target_count = 2, d.independent_blend = true;
      d.blend.custom = d.target_blend[0].custom = true;
      d.blend.enable = d.target_blend[0].enable = true;
      d.blend.src_color = d.target_blend[0].src_color = g::BlendFactor::ConstantColor;
      d.blend.constant[0] = 0.5f, d.target_blend[0].constant[0] = 0.25f;   // two constants: the TLB has one
    }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.geometry_shader = d.vertex_shader; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { d.vertex_shader = nullptr; }));
    CHECK(refused([](g::GraphicsPipelineDesc& d) { std::swap(d.vertex_shader, d.fragment_shader); }));
    if (v == 42) CHECK(refused([](g::GraphicsPipelineDesc& d) { d.depth_clip = false; }));
    // The fragment shader reads a varying the vertex shader does not write.
    g::IShaderModule* fs2 = module(*r.gd, g::ShaderStage::Fragment, "FRAG\nDCL IN[0], GENERIC[3], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n");
    CHECK(fs2 != nullptr);
    g::GraphicsPipelineDesc d = pipeline_desc(vs, fs2);
    CHECK(r.gd->create_graphics_pipeline(d) == nullptr);
    // Allocation failure while compiling.
    r.alloc.fail_after(3);
    CHECK(r.gd->create_graphics_pipeline(pipeline_desc(vs, fs)) == nullptr);
    r.alloc.fail_after(-1);
    CHECK(r.clean());
  }
}

// The vertex shader and the fragment shader of the last part, run on the QPU model with the device's uniform streams.
// `colour`: what the fragment shader writes for the first vertex's colour (the sampler returns 0.125 in every channel).
void check_shaders(Rig& r, uint32_t v, g::IPipeline* pipeline, ConstByteView bcl, uint32_t width, uint32_t height, const float colour[4]) {
  uint64_t state_address = 0, attributes = 0;
  for (const Packet& p : packets(v, bcl, cl::ListKind::Binning))
    if (p.layout == cl::kGlShaderState) {
      state_address = field(cl::kGlShaderState, bcl.subview(p.offset, bcl.size() - p.offset), cl::gl_shader_state::kAddress);
      attributes = field(cl::kGlShaderState, bcl.subview(p.offset, bcl.size() - p.offset), cl::gl_shader_state::kNumberOfAttributeArrays);
    }
  CHECK(state_address != 0 && attributes == 2);
  const uint16_t record = v >= 71 ? (r.device.features().draw_index_record ? cl::kGlShaderStateRecordDrawIndexV71 : cl::kGlShaderStateRecordV71)
                                  : cl::kGlShaderStateRecordV42;
  const ConstByteView rec = r.gd->cpu_view(uint32_t(state_address), cl::layout_bytes(record) + 2 * cl::layout_bytes(cl::kGlShaderStateAttributeRecord));
  CHECK(!rec.empty());
  if (rec.empty()) return;
  CHECK(cl::check_layout(v, record, rec) == cl::CodecError::None);
  namespace s = cl::gl_shader_state_record_v42;   // (the leading fields are the same on 7.1)
  const uint64_t vs_code = field(record, rec, s::kVertexShaderCodeAddress), vs_uniforms = field(record, rec, s::kVertexShaderUniformsAddress);
  const uint64_t fs_code = field(record, rec, s::kFragmentShaderCodeAddress), fs_uniforms = field(record, rec, s::kFragmentShaderUniformsAddress);
  const uint64_t cs_code = field(record, rec, s::kCoordinateShaderCodeAddress);
  const uint32_t code = r.gd->code_address(pipeline);
  CHECK(vs_code == code && cs_code > code && fs_code > cs_code);
  // Attribute records: position at the buffer, colour 16 bytes in, stride 32, two vertices' worth of index past the last (3 vertices: max index 2).
  const ConstByteView a0 = rec.subview(cl::layout_bytes(record), cl::layout_bytes(cl::kGlShaderStateAttributeRecord));
  const ConstByteView a1 = rec.subview(cl::layout_bytes(record) + cl::layout_bytes(cl::kGlShaderStateAttributeRecord), cl::layout_bytes(cl::kGlShaderStateAttributeRecord));
  namespace ar = cl::gl_shader_state_attribute_record;
  CHECK(field(cl::kGlShaderStateAttributeRecord, a0, ar::kStride) == 32 && field(cl::kGlShaderStateAttributeRecord, a1, ar::kStride) == 32);
  CHECK(field(cl::kGlShaderStateAttributeRecord, a1, ar::kAddress) == field(cl::kGlShaderStateAttributeRecord, a0, ar::kAddress) + 16);
  CHECK(field(cl::kGlShaderStateAttributeRecord, a0, ar::kMaximumIndex) == 2);
  CHECK(field(cl::kGlShaderStateAttributeRecord, a0, ar::kVecSize) % 4 == 0);   // (4 is encoded as 0)
  const ConstByteView all = r.gd->code_view(pipeline);
  std::vector<uint64_t> words;
  for (uint64_t k = 0; k + 8 <= all.size(); k += 8) {
    uint64_t w = 0;
    for (uint32_t b = 0; b < 8; ++b) w |= uint64_t(all[k + b]) << (8 * b);
    words.push_back(w);
  }
  auto uniforms = [&](uint64_t address) {
    std::vector<uint32_t> u;
    const ConstByteView view = r.gd->cpu_view(uint32_t(address), 64 * 4);
    for (uint64_t k = 0; k + 4 <= view.size(); k += 4) u.push_back(word_at(view, k));
    return u;
  };
  // Vertex shader: lane l is vertex l % 3.
  {
    vc6test::QpuModel m{int(v)};
    uint32_t row = 0;
    for (uint32_t a = 0; a < 2; ++a)
      for (uint32_t c = 0; c < 4; ++c) {
        Lanes lanes;
        for (uint32_t l = 0; l < 16; ++l) lanes[l] = fbits(kTri[l % 3][a * 4 + c]);
        m.vpm_in[row++] = lanes;
      }
    m.uniforms = uniforms(vs_uniforms);
    CHECK(m.run(words, 0));
    if (!m.error.empty()) printf("  vs: %s\n", m.error.c_str());
    const float granularity = v == 42 ? 256.0f : 64.0f;
    for (uint32_t l = 0; l < 3; ++l) {
      const float sx = kTri[l][0] * float(width) * 0.5f * granularity, sy = kTri[l][1] * float(height) * 0.5f * granularity;
      CHECK(m.vpm_out.count(0) && int32_t(m.vpm_out[0][l]) == int32_t(sx));
      CHECK(m.vpm_out.count(1) && int32_t(m.vpm_out[1][l]) == int32_t(sy));
      CHECK(m.vpm_out.count(2) && m.vpm_out[2][l] == fbits(0.25f));   // z * (max - min) + min
      CHECK(m.vpm_out.count(3) && m.vpm_out[3][l] == fbits(1.0f));
      for (uint32_t c = 0; c < 4; ++c) CHECK(m.vpm_out.count(4 + c) && m.vpm_out[4 + c][l] == fbits(kTri[l][4 + c]));
    }
  }
  // Fragment shader: the varying is the first vertex's colour everywhere.
  {
    vc6test::QpuModel m{int(v)};
    m.set_payload(1.0f, 1.0f, 0.5f);
    for (uint32_t c = 0; c < 4; ++c) {
      vc6test::QpuModel::Varying var;
      for (uint32_t l = 0; l < 16; ++l) var.c[l] = kTri[0][4 + c], var.term[l] = 0.0f;
      m.varyings.push_back(var);
    }
    m.sampler = [](const vc6test::TmuRequest&, uint32_t (*out)[16]) {
      for (uint32_t c = 0; c < 4; ++c)
        for (uint32_t l = 0; l < 16; ++l) out[c][l] = fbits(0.125f);
    };
    m.uniforms = uniforms(fs_uniforms);
    CHECK(m.run(words, uint32_t((fs_code - code) / 8)));
    if (!m.error.empty()) printf("  fs: %s\n", m.error.c_str());
    CHECK(m.tlb.size() == 2);
    auto pack16 = [](float a, float b) { return uint32_t(vc6test::f16(a)) | uint32_t(vc6test::f16(b)) << 16; };
    if (m.tlb.size() == 2) {
      CHECK(m.tlb[0].value[0] == pack16(colour[0], colour[1]));
      CHECK(m.tlb[1].value[0] == pack16(colour[2], colour[3]));
    }
  }
}

void test_triangle() {
  for (uint32_t v : kVersions) {
    Rig r(v);
    Scene s = make_scene(r);
    g::ICommandBuffer* c = r.gd->create_command_buffer();
    CHECK(c != nullptr);
    c->begin();
    c->begin_render_pass(clear_pass(s.target, 1.0f));
    c->bind_pipeline(s.pipeline);
    c->bind_vertex_buffer(s.vertices);
    c->draw(3);
    c->end_render_pass();
    const bool ok = r.gd->submit(c);
    CHECK(ok);
    if (!ok) printf("  %u: %s (line %u)\n", v, gd_failure_name(r.gd->failure()), r.gd->last_submit_failure());
    CHECK(r.gd->jobs_submitted() == 1);
    const GdPartRecord part = r.gd->last_part();
    CHECK(part.draws == 1 && !part.loaded);
    const auto bins = r.jobs('b'), renders = r.jobs('r');
    CHECK(bins.size() == 1 && renders.size() == 1);
    if (bins.size() == 1 && renders.size() == 1) {
      CHECK(bins[0].start == part.bcl_start && bins[0].end == part.bcl_end);
      CHECK(renders[0].start == part.rcl_start && renders[0].end == part.rcl_end);
      CHECK(bins[0].qma == part.tile_alloc && bins[0].qms == part.tile_alloc_bytes && (bins[0].qts & ~3u) == part.tile_state);   // (the device sets QTS's enable bit)
    }
    // Both lists pass the codec, packet by packet.
    const ConstByteView bcl = r.gd->cpu_view(part.bcl_start, part.bcl_end - part.bcl_start);
    const ConstByteView rcl = r.gd->cpu_view(part.rcl_start, part.rcl_end - part.rcl_start);
    CHECK(!bcl.empty() && !rcl.empty());
    const cl::ListCheck bc = cl::check_control_list(v, cl::ListKind::Binning, bcl);
    const cl::ListCheck rc = cl::check_control_list(v, cl::ListKind::Rendering, rcl);
    CHECK(bc.error == cl::CodecError::None && rc.error == cl::CodecError::None);
    if (bc.error != cl::CodecError::None) printf("  bcl: %s at %llu\n", cl::codec_error_name(bc.error), (unsigned long long)bc.offset);
    if (rc.error != cl::CodecError::None) printf("  rcl: %s at %llu\n", cl::codec_error_name(rc.error), (unsigned long long)rc.offset);
    // The binning state: Cfg Bits (no depth: ALWAYS, both faces), the clip window over the whole target, a triangle draw of 3.
    bool cfg = false, clip = false, prims = false, blend_enables = false;
    for (const Packet& p : packets(v, bcl, cl::ListKind::Binning)) {
      const ConstByteView at = bcl.subview(p.offset, bcl.size() - p.offset);
      if (p.layout == cl::kCfgBitsV42 || p.layout == cl::kCfgBitsV71) {
        namespace f = cl::cfg_bits_v42;
        namespace f7 = cl::cfg_bits_v71;
        const bool v71 = p.layout == cl::kCfgBitsV71;
        CHECK(field(p.layout, at, sel(v71, f7::kDepthTestFunction, f::kDepthTestFunction)) == cl::compare_function::kAlways);
        CHECK(field(p.layout, at, sel(v71, f7::kZUpdatesEnable, f::kZUpdatesEnable)) == 0);
        CHECK(field(p.layout, at, sel(v71, f7::kEnableForwardFacingPrimitive, f::kEnableForwardFacingPrimitive)) == 1);
        CHECK(field(p.layout, at, sel(v71, f7::kEnableReverseFacingPrimitive, f::kEnableReverseFacingPrimitive)) == 1);
        CHECK(field(p.layout, at, sel(v71, f7::kBlendEnable, f::kBlendEnable)) == 0);
        CHECK(field(p.layout, at, sel(v71, f7::kDirect3dProvokingVertex, f::kDirect3dProvokingVertex)) == 1);
        if (v71) CHECK(field(p.layout, at, f7::kZClippingMode) == cl::z_clip_mode::kZeroToOne);
        cfg = true;
      } else if (p.layout == cl::kClipWindow) {
        namespace w = cl::clip_window;
        CHECK(field(p.layout, at, w::kClipWindowLeftPixelCoordinate) == 0 && field(p.layout, at, w::kClipWindowBottomPixelCoordinate) == 0);
        CHECK(field(p.layout, at, w::kClipWindowWidthInPixels) == 64 && field(p.layout, at, w::kClipWindowHeightInPixels) == 32);
        clip = true;
      } else if (p.layout == cl::kVertexArrayPrims) {
        CHECK(field(p.layout, at, cl::vertex_array_prims::kLength) == 3 && field(p.layout, at, cl::vertex_array_prims::kMode) == cl::primitive::kTriangles);
        prims = true;
      } else if (p.layout == cl::kBlendEnables) {
        CHECK(field(p.layout, at, cl::blend_enables::kMask) == 0);
        blend_enables = true;
      }
    }
    CHECK(cfg && clip && prims && blend_enables);
    // The rendering list: target 0 cleared to (1, 0.25, 0.5, 1) as RGBA8, stored to the image (no load: it is cleared).
    bool cleared = false, stored = false, loaded = false;
    for (const Packet& p : packets(v, rcl, cl::ListKind::Rendering)) {
      const ConstByteView at = rcl.subview(p.offset, rcl.size() - p.offset);
      if (p.layout == cl::kTileRenderingModeCfgClearColorsPart1V42)
        cleared |= field(p.layout, at, cl::tile_rendering_mode_cfg_clear_colors_part1_v42::kClearColorLow32Bits) == 0xFF8040FFu;
      if (p.layout == cl::kTileRenderingModeCfgRenderTargetPart1V71)
        cleared |= (field(p.layout, at, cl::tile_rendering_mode_cfg_render_target_part1_v71::kClearColorLowBits) & 0xFFFFFF) == 0x8040FFu;
    }
    const ConstByteView sub = generic_list(r, v, rcl);
    CHECK(!sub.empty() && cl::check_control_list(v, cl::ListKind::Either, sub).error == cl::CodecError::None);
    for (const Packet& p : packets(v, sub, cl::ListKind::Either)) {
      const ConstByteView at = sub.subview(p.offset, sub.size() - p.offset);
      if (p.layout == cl::kStoreTileBufferGeneral) {
        namespace f = cl::store_tile_buffer_general;
        const LevelLayout& l0 = r.gd->layout(s.target)->levels[0];
        stored |= field(p.layout, at, f::kAddress) == r.gd->gpu_address(s.target) + l0.offset &&
                  field(p.layout, at, f::kMemoryFormat) == uint64_t(l0.tiling) && field(p.layout, at, f::kRBSwap) == 1 &&
                  field(p.layout, at, f::kHeightInUbOrStride) == l0.padded_height_ub;
      }
      if (p.layout == cl::kLoadTileBufferGeneral) loaded = true;
    }
    CHECK(cleared);
    CHECK(stored);
    CHECK(!loaded);
    check_shaders(r, v, s.pipeline, bcl, 64, 32, &kTri[0][4]);
    // A second pass that does not clear and draws nothing runs no job; one that clears runs one.
    c->begin();
    g::RenderPassBegin keep;
    keep.color = s.target;
    keep.clear_color = keep.clear_depth = false;
    c->begin_render_pass(keep);
    c->end_render_pass();
    CHECK(r.gd->submit(c) && r.gd->jobs_submitted() == 1);
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->end_render_pass();
    CHECK(r.gd->submit(c) && r.gd->jobs_submitted() == 2 && r.gd->last_part().draws == 0);
    // A pass that draws without clearing loads its target.
    c->begin();
    c->begin_render_pass(keep);
    c->bind_pipeline(s.pipeline);
    c->bind_vertex_buffer(s.vertices);
    c->draw(3);
    c->end_render_pass();
    CHECK(r.gd->submit(c) && r.gd->jobs_submitted() == 3);
    // Present: the image goes to the display.
    fakemon::FakeGpu screen;
    screen.w = 32, screen.h = 16;
    CHECK(!r.gd->present(s.target));   // no display yet
    r.gd->set_display(&screen);
    std::vector<uint32_t> px(64 * 32);
    for (uint32_t i = 0; i < px.size(); ++i) px[i] = i;
    CHECK(s.target->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
    CHECK(r.gd->present(s.target) && screen.blits == 1 && screen.presents == 1);
    CHECK(screen.screen.size() == 32 * 16 && screen.screen[5 * 32 + 7] == 5 * 64 + 7);
    CHECK(r.clean());
  }
}

void test_indexed_instanced() {
  for (uint32_t v : kVersions) {
    Rig r(v);
    Scene s = make_scene(r);
    g::GraphicsPipelineDesc d = pipeline_desc(s.vs, s.fs);
    d.attributes[1].per_instance = true;   // the colour steps with the instance
    d.attributes[1].step_rate = 2;
    g::IPipeline* instanced = r.gd->create_graphics_pipeline(d);
    CHECK(instanced != nullptr);
    g::IBuffer* indices = r.gd->create_buffer(12, g::kBufferIndex);
    CHECK(indices != nullptr);
    const uint16_t idx[6] = {0, 1, 2, 2, 1, 0};
    memcpy(indices->map().data(), idx, sizeof(idx));
    indices->unmap();
    g::ICommandBuffer* c = r.gd->create_command_buffer();
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(instanced);
    c->bind_vertex_buffer(s.vertices);
    c->bind_index_buffer(indices, g::IndexType::Uint16, 2);
    c->draw_indexed(3, 1, -1, 4, 1);
    c->end_render_pass();
    CHECK(r.gd->submit(c));
    const GdPartRecord part = r.gd->last_part();
    const ConstByteView bcl = r.gd->cpu_view(part.bcl_start, part.bcl_end - part.bcl_start);
    bool setup = false, base = false, list = false;
    uint64_t state = 0;
    for (const Packet& p : packets(v, bcl, cl::ListKind::Binning)) {
      const ConstByteView at = bcl.subview(p.offset, bcl.size() - p.offset);
      if (p.layout == cl::kIndexBufferSetup) {
        CHECK(field(p.layout, at, cl::index_buffer_setup::kAddress) == r.gd->gpu_address(indices) + 2);
        setup = true;
      } else if (p.layout == cl::kBaseVertexBaseInstance) {
        CHECK(field(p.layout, at, cl::base_vertex_base_instance::kBaseVertex) == 0xFFFFFFFFu);
        CHECK(field(p.layout, at, cl::base_vertex_base_instance::kBaseInstance) == 0);
        base = true;
      } else if (p.layout == cl::kIndexedInstancedPrimList) {
        namespace f = cl::indexed_instanced_prim_list;
        CHECK(field(p.layout, at, f::kInstanceLength) == 3 && field(p.layout, at, f::kNumberOfInstances) == 4);
        CHECK(field(p.layout, at, f::kIndexOffset) == 2);   // the first index (1) in bytes
        list = true;
      } else if (p.layout == cl::kGlShaderState) {
        state = field(p.layout, at, cl::gl_shader_state::kAddress);
      }
    }
    CHECK(setup && base && list && state != 0);
    // The per-instance colour starts at instance 1 (first_instance * stride) and steps every second instance.
    const uint16_t record = v >= 71 ? (r.device.features().draw_index_record ? cl::kGlShaderStateRecordDrawIndexV71 : cl::kGlShaderStateRecordV71)
                                    : cl::kGlShaderStateRecordV42;
    const uint32_t ab = cl::layout_bytes(cl::kGlShaderStateAttributeRecord);
    const ConstByteView rec = r.gd->cpu_view(uint32_t(state), cl::layout_bytes(record) + 2 * ab);
    if (!rec.empty()) {
      const ConstByteView a1 = rec.subview(cl::layout_bytes(record) + ab, ab);
      namespace ar = cl::gl_shader_state_attribute_record;
      CHECK(field(cl::kGlShaderStateAttributeRecord, a1, ar::kAddress) == r.gd->gpu_address(s.vertices) + 32 + 16);
      CHECK(field(cl::kGlShaderStateAttributeRecord, a1, ar::kInstanceDivisor) == 2);
      CHECK(field(cl::kGlShaderStateAttributeRecord, a1, ar::kMaximumIndex) == 1);   // elements 1 and 2 from the moved start
    }
    // An index range past the buffer, an index buffer of no device, no index buffer at all.
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(instanced);
    c->bind_vertex_buffer(s.vertices);
    c->bind_index_buffer(indices, g::IndexType::Uint16, 0);
    c->draw_indexed(7);
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::BadDraw);
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(instanced);
    c->bind_vertex_buffer(s.vertices);
    c->draw_indexed(3);
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::BadDraw);
    CHECK(r.clean());
  }
}

void test_state() {
  for (uint32_t v : kVersions) {
    Rig r(v);
    Scene s = make_scene(r);
    g::ImageDesc dd;
    dd.extent = {64, 32};
    dd.format = g::Format::D32Float;
    dd.usage = g::kImageDepthAttachment;
    g::IImage* depth = r.gd->create_image(dd);
    CHECK(depth != nullptr);
    g::GraphicsPipelineDesc d = pipeline_desc(s.vs, s.fs);
    d.depth_test = d.depth_write = true;
    d.depth_compare = g::CompareOp::Greater;
    d.cull_mode = g::CullMode::Back;
    d.front_face = g::FrontFace::Clockwise;
    d.blend.custom = true;
    d.blend.enable = true;
    d.blend.src_color = g::BlendFactor::ConstantAlpha;
    d.blend.dst_color = g::BlendFactor::InvSrcColor;
    d.blend.color_op = g::BlendOp::ReverseSubtract;
    d.blend.src_alpha = g::BlendFactor::One;
    d.blend.dst_alpha = g::BlendFactor::Zero;
    d.blend.alpha_op = g::BlendOp::Max;
    d.blend.write_mask = 0x5;   // red and blue
    d.blend.constant[3] = 0.5f;
    g::IPipeline* p = r.gd->create_graphics_pipeline(d);
    CHECK(p != nullptr);
    g::ICommandBuffer* c = r.gd->create_command_buffer();
    c->begin();
    g::RenderPassBegin pass = clear_pass(s.target);
    pass.depth = depth;
    pass.clear_depth = true;
    pass.clear_depth_value = 0.0f;
    c->begin_render_pass(pass);
    c->bind_pipeline(p);
    c->bind_vertex_buffer(s.vertices);
    c->set_viewport({8, 4, 32, 16, 0.25f, 0.75f});
    c->set_scissor({10, 0, 100, 10});
    c->draw(3);
    c->end_render_pass();
    CHECK(r.gd->submit(c));
    const GdPartRecord part = r.gd->last_part();
    const ConstByteView bcl = r.gd->cpu_view(part.bcl_start, part.bcl_end - part.bcl_start);
    bool cfg = false, blend = false, masks = false, constant = false, clip = false;
    for (const Packet& pk : packets(v, bcl, cl::ListKind::Binning)) {
      const ConstByteView at = bcl.subview(pk.offset, bcl.size() - pk.offset);
      if (pk.layout == cl::kCfgBitsV42 || pk.layout == cl::kCfgBitsV71) {
        namespace f = cl::cfg_bits_v42;
        namespace f7 = cl::cfg_bits_v71;
        const bool v71 = pk.layout == cl::kCfgBitsV71;
        CHECK(field(pk.layout, at, sel(v71, f7::kDepthTestFunction, f::kDepthTestFunction)) == cl::compare_function::kGreater);
        CHECK(field(pk.layout, at, sel(v71, f7::kZUpdatesEnable, f::kZUpdatesEnable)) == 1);
        CHECK(field(pk.layout, at, sel(v71, f7::kClockwisePrimitives, f::kClockwisePrimitives)) == 1);
        CHECK(field(pk.layout, at, sel(v71, f7::kEnableForwardFacingPrimitive, f::kEnableForwardFacingPrimitive)) == 1);
        CHECK(field(pk.layout, at, sel(v71, f7::kEnableReverseFacingPrimitive, f::kEnableReverseFacingPrimitive)) == 0);
        CHECK(field(pk.layout, at, sel(v71, f7::kBlendEnable, f::kBlendEnable)) == 1);
        if (!v71) CHECK(field(pk.layout, at, f::kEarlyZEnable) == 1 && field(pk.layout, at, f::kEarlyZUpdatesEnable) == 1);
        cfg = true;
      } else if (pk.layout == cl::kBlendCfgV42 || pk.layout == cl::kBlendCfgV71) {
        namespace b = cl::blend_cfg_v42;
        namespace b7 = cl::blend_cfg_v71;
        const bool v71 = pk.layout == cl::kBlendCfgV71;
        CHECK(field(pk.layout, at, sel(v71, b7::kColorBlendSrcFactor, b::kColorBlendSrcFactor)) == cl::blend_factor::kConstAlpha);
        CHECK(field(pk.layout, at, sel(v71, b7::kColorBlendDstFactor, b::kColorBlendDstFactor)) == cl::blend_factor::kInvSrcColor);
        CHECK(field(pk.layout, at, sel(v71, b7::kColorBlendMode, b::kColorBlendMode)) == cl::blend_mode::kRsub);
        CHECK(field(pk.layout, at, sel(v71, b7::kAlphaBlendMode, b::kAlphaBlendMode)) == cl::blend_mode::kMax);
        CHECK(field(pk.layout, at, sel(v71, b7::kRenderTargetMask, b::kRenderTargetMask)) == 1);
        blend = true;
      } else if (pk.layout == cl::kColorWriteMasks) {
        CHECK(field(pk.layout, at, cl::color_write_masks::kMask) == 0xA);   // green and alpha disabled
        masks = true;
      } else if (pk.layout == cl::kBlendConstantColor) {
        CHECK(field(pk.layout, at, cl::blend_constant_color::kAlphaF16) == vc6test::f16(0.5f) ||
              field(pk.layout, at, cl::blend_constant_color::kAlphaF16) == fbits(0.5f));
        constant = true;
      } else if (pk.layout == cl::kClipWindow) {
        namespace w = cl::clip_window;   // the scissor (10..110 x 0..10) within the viewport (8..40 x 4..20)
        CHECK(field(pk.layout, at, w::kClipWindowLeftPixelCoordinate) == 10 && field(pk.layout, at, w::kClipWindowBottomPixelCoordinate) == 4);
        CHECK(field(pk.layout, at, w::kClipWindowWidthInPixels) == 30 && field(pk.layout, at, w::kClipWindowHeightInPixels) == 6);
        clip = true;
      }
    }
    CHECK(cfg && blend && masks && constant && clip);
    // A draw whose scissor misses the target draws nothing (the pass still clears).
    c->begin();
    c->begin_render_pass(pass);
    c->bind_pipeline(p);
    c->bind_vertex_buffer(s.vertices);
    c->set_scissor({100, 100, 10, 10});
    c->draw(3);
    c->end_render_pass();
    CHECK(r.gd->submit(c) && r.gd->last_part().draws == 0);
    CHECK(r.clean());
  }
}

void test_texture() {
  for (uint32_t v : kVersions) {
    Rig r(v);
    Scene s = make_scene(r, 64, 32, kFsTex);
    g::ImageDesc td;
    td.extent = {16, 16};
    td.usage = g::kImageSampled;
    td.mip_levels = 5;
    g::IImage* tex = r.gd->create_image(td);
    CHECK(tex != nullptr);
    g::ICommandBuffer* c = r.gd->create_command_buffer();
    g::SamplerDesc sampler;
    sampler.filter = g::Filter::Linear;
    sampler.address_u = g::AddressMode::MirrorRepeat;
    sampler.address_v = g::AddressMode::ClampToBorder;
    sampler.border = g::BorderColor::OpaqueWhite;
    sampler.mip_filter = g::MipFilter::Linear;
    sampler.max_lod = 2.5f;
    const float constant[4] = {0.0f, 0.25f, 0.0f, 0.0f};
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(s.pipeline);
    c->bind_vertex_buffer(s.vertices);
    c->bind_texture(0, tex, sampler);
    c->push_constants(constant, sizeof(constant));
    c->draw(3);
    c->end_render_pass();
    const bool ok = r.gd->submit(c);
    CHECK(ok);
    if (!ok) printf("  %u: %s (line %u)\n", v, gd_failure_name(r.gd->failure()), r.gd->last_submit_failure());
    const GdPartRecord part = r.gd->last_part();
    const ConstByteView bcl = r.gd->cpu_view(part.bcl_start, part.bcl_end - part.bcl_start);
    const float add[4] = {0.125f, 0.375f, 0.125f, 0.125f};   // the sample plus CONST[0]
    if (ok) check_shaders(r, v, s.pipeline, bcl, 64, 32, add);
    // The TMU state: find the sampler and texture state the fragment uniforms point at (P0 / P1), decode them.
    uint64_t state_address = 0;
    for (const Packet& p : packets(v, bcl, cl::ListKind::Binning))
      if (p.layout == cl::kGlShaderState) state_address = field(p.layout, bcl.subview(p.offset, bcl.size() - p.offset), cl::gl_shader_state::kAddress);
    const uint16_t record = v >= 71 ? (r.device.features().draw_index_record ? cl::kGlShaderStateRecordDrawIndexV71 : cl::kGlShaderStateRecordV71)
                                    : cl::kGlShaderStateRecordV42;
    const ConstByteView rec = r.gd->cpu_view(uint32_t(state_address), cl::layout_bytes(record));
    bool found_texture = false, found_sampler = false;
    if (!rec.empty()) {
      const uint64_t fs_uniforms = field(record, rec, cl::gl_shader_state_record_v42::kFragmentShaderUniformsAddress);
      const ConstByteView u = r.gd->cpu_view(uint32_t(fs_uniforms), 16 * 4);
      for (uint64_t k = 0; k + 4 <= u.size(); k += 4) {
        const uint32_t w = word_at(u, k);
        uint8_t bytes[4] = {uint8_t(w), uint8_t(w >> 8), uint8_t(w >> 16), uint8_t(w >> 24)};
        uint64_t address = 0;
        const uint16_t tex_layout = v >= 71 ? cl::kTextureShaderStateV71 : cl::kTextureShaderStateV42;
        if (!found_texture && cl::field_value(cl::kTmuConfigParameter0, ConstByteView(bytes, 4), cl::tmu_config_parameter_0::kTextureStateAddress, &address)) {
          // (the address field spans the whole word, over the return words: the state is 32-byte aligned)
          const ConstByteView t = r.gd->cpu_view(uint32_t(address) & ~0x1Fu, cl::layout_bytes(tex_layout));
          uint64_t base = 0, width = 0, max_level = 0;
          if (t.size() == cl::layout_bytes(tex_layout) && cl::field_value(tex_layout, t, sel(v >= 71, cl::texture_shader_state_v71::kTextureBasePointer, cl::texture_shader_state_v42::kTextureBasePointer), &base) &&
              base == r.gd->gpu_address(tex) + r.gd->layout(tex)->levels[0].offset) {
            CHECK(cl::field_value(tex_layout, t, sel(v >= 71, cl::texture_shader_state_v71::kImageWidth, cl::texture_shader_state_v42::kImageWidth), &width) && width == 16);
            CHECK(cl::field_value(tex_layout, t, sel(v >= 71, cl::texture_shader_state_v71::kMaxLevel, cl::texture_shader_state_v42::kMaxLevel), &max_level) && max_level == 4);
            found_texture = true;
          }
        }
        if (!found_sampler && cl::field_value(cl::kTmuConfigParameter1, ConstByteView(bytes, 4), cl::tmu_config_parameter_1::kSamplerStateAddress, &address)) {
          const ConstByteView sv = r.gd->cpu_view(uint32_t(address) & ~0x1Fu, cl::layout_bytes(cl::kSamplerState));
          namespace f = cl::sampler_state;
          uint64_t wrap_s = 0, wrap_t = 0, border = 0, max_lod = 0, mag = 1;
          if (sv.size() == cl::layout_bytes(cl::kSamplerState) && cl::field_value(cl::kSamplerState, sv, f::kWrapS, &wrap_s) && wrap_s == cl::wrap_mode::kMirror) {
            CHECK(cl::field_value(cl::kSamplerState, sv, f::kWrapT, &wrap_t) && wrap_t == cl::wrap_mode::kBorder);
            CHECK(cl::field_value(cl::kSamplerState, sv, f::kBorderColorMode, &border) && border == cl::border_color_mode::k1111);
            CHECK(cl::field_value(cl::kSamplerState, sv, f::kMaxLevelOfDetail, &max_lod) && (max_lod == 640 || max_lod == uint64_t(fbits(2.5f))));
            CHECK(cl::field_value(cl::kSamplerState, sv, f::kMagFilterNearest, &mag) && mag == 0);
            found_sampler = true;
          }
        }
      }
    }
    CHECK(found_texture && found_sampler);
    // Mip generation runs one TFU job over the image in place.
    const uint32_t before = r.gd->tfu_jobs();
    CHECK(tex->generate_mipmaps());
    CHECK(r.gd->tfu_jobs() == before + 1);
    const auto tfu = r.jobs('t');
    CHECK(tfu.size() == 1);
    if (tfu.size() == 1) {
      const uint32_t level0 = r.gd->gpu_address(tex) + uint32_t(r.gd->layout(tex)->levels[0].offset);
      CHECK(tfu[0].regs[1] == level0);   // IIA
      CHECK((tfu[0].regs[0] & 1u) == 1u);   // IOC
      // IOA: the output is level 0 (7.1 at 0x20, 4.x at 0x1c): the base of the image the levels go below
      CHECK(tfu[0].regs[v >= 71 ? 6 : 5] == level0 || (tfu[0].regs[v >= 71 ? 6 : 5] & ~0xFFFu) == (level0 & ~0xFFFu));
    }
    // A texture that is the pass's target, a unit left unbound, a texture view.
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(s.pipeline);
    c->bind_vertex_buffer(s.vertices);
    c->bind_texture(0, s.target, sampler);
    c->draw(3);
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::TextureRefused);   // (not sampled)
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(s.pipeline);
    c->bind_vertex_buffer(s.vertices);
    c->draw(3);
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::TextureRefused);
    CHECK(r.clean());
  }
}

void test_parts() {
  for (uint32_t v : kVersions) {
    Rig r(v, GdLimits{65536});
    Scene s = make_scene(r);
    g::ICommandBuffer* c = r.gd->create_command_buffer();
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(s.pipeline);
    c->bind_vertex_buffer(s.vertices);
    for (uint32_t k = 0; k < 400; ++k) c->draw(3);
    c->end_render_pass();
    const bool ok = r.gd->submit(c);
    CHECK(ok);
    if (!ok) printf("  %u: %s (line %u)\n", v, gd_failure_name(r.gd->failure()), r.gd->last_submit_failure());
    CHECK(r.gd->jobs_submitted() > 1);
    CHECK(r.gd->last_part().loaded);   // the later parts load what the earlier ones stored
    const auto renders = r.jobs('r');
    CHECK(renders.size() == r.gd->jobs_submitted());
    // The last part loads the target the earlier parts stored (the lists of earlier parts are overwritten in the arena).
    bool loads = false;
    if (!renders.empty()) {
      const ConstByteView rcl = r.gd->cpu_view(renders.back().start, renders.back().end - renders.back().start);
      const ConstByteView sub = generic_list(r, v, rcl);
      for (const Packet& p : packets(v, sub, cl::ListKind::Either))
        if (p.layout == cl::kLoadTileBufferGeneral)
          loads |= field(p.layout, sub.subview(p.offset, sub.size() - p.offset), cl::load_tile_buffer_general::kAddress) ==
                   r.gd->gpu_address(s.target) + r.gd->layout(s.target)->levels[0].offset;
    }
    CHECK(loads);
    CHECK(r.clean());
  }
}

void test_failures() {
  for (uint32_t v : kVersions) {
    Rig r(v);
    Scene s = make_scene(r);
    g::ICommandBuffer* c = r.gd->create_command_buffer();
    // Not a recording of this device; an unfinished recording.
    CHECK(!r.gd->submit(nullptr) && r.gd->failure() == GdFailure::NotRecorded);
    vc6test::HostAllocator other;
    g::CommandRecorder foreign(other);
    foreign.begin();
    CHECK(!r.gd->submit(&foreign) && r.gd->failure() == GdFailure::NotRecorded);
    // A draw outside a pass; a pass inside a pass; a recording that ends in a pass; a pass on an image of no device or a depth image.
    c->begin();
    c->bind_pipeline(s.pipeline);
    c->draw(3);
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::BadDraw);
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->begin_render_pass(clear_pass(s.target));
    CHECK(!r.gd->submit(c));
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::BadPass);
    c->begin();
    c->begin_render_pass(clear_pass(nullptr));
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::BadPass);
    g::ImageDesc small;
    small.extent = {8, 8};
    g::IImage* other_size = r.gd->create_image(small);
    c->begin();
    g::RenderPassBegin mixed = clear_pass(s.target);
    mixed.extra_colors[0] = other_size;
    c->begin_render_pass(mixed);
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::BadPass);
    // A draw without a pipeline; without its vertex buffer; with a topology the device has not.
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->draw(3);
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::BadDraw);
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(s.pipeline);
    c->draw(3);
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::BadDraw);
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(s.pipeline);
    c->bind_vertex_buffer(s.vertices);
    c->set_primitive_topology(g::PrimitiveTopology::PatchList);
    c->draw(3);
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::Unsupported);
    // More vertices than the buffer holds is fine for the hardware (Maximum Index clamps); an offset past the buffer is not.
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(s.pipeline);
    c->bind_vertex_buffer(s.vertices, 96);
    c->draw(3);
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::BadDraw);
    // Commands of features the device does not offer.
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_texture_view(0, s.target, g::SamplerDesc(), g::TextureView());
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::Unsupported);
    c->begin();
    c->resolve_image(s.target, s.target);
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::Unsupported);
    // Lines and points are drawn.
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(s.pipeline);
    c->bind_vertex_buffer(s.vertices);
    c->set_primitive_topology(g::PrimitiveTopology::LineList);
    c->draw(2);
    c->set_primitive_topology(g::PrimitiveTopology::PointList);
    c->draw(3);
    c->end_render_pass();
    CHECK(r.gd->submit(c) && r.gd->last_part().draws == 2);
    // A hung render job: the device resets the core, the submission fails, and the next one runs.
    r.board.gpu.hang_render = true;
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::JobFailed);
    r.board.gpu.hang_render = false;
    CHECK(r.gd->submit(c));
    // Objects of no device are not destroyed or used; destroying them twice does nothing.
    r.gd->destroy_pipeline(s.pipeline);
    r.gd->destroy_pipeline(s.pipeline);
    c->begin();
    c->begin_render_pass(clear_pass(s.target));
    c->bind_pipeline(s.pipeline);
    c->end_render_pass();
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::BadDraw);
    r.gd->destroy_command_buffer(c);
    CHECK(!r.gd->submit(c) && r.gd->failure() == GdFailure::NotRecorded);
    r.gd->destroy_shader_module(s.vs);
    r.gd->destroy_shader_module(s.fs);
    r.gd->destroy_image(s.target);
    r.gd->destroy_buffer(s.vertices);
    // Allocation failure at every step of making a command buffer and an image.
    for (int64_t n = 0; n < 4; ++n) {
      r.alloc.fail_after(n);
      g::ICommandBuffer* cb = r.gd->create_command_buffer();
      r.alloc.fail_after(-1);
      if (cb) r.gd->destroy_command_buffer(cb);
    }
    CHECK(r.clean());
  }
  // An arena below the minimum is raised to it.
  {
    Rig r(42, GdLimits{1024});
    CHECK(r.gd->arena_view().size() >= 65536);
  }
  // Destroying the device returns every buffer to the device (the fake's arena would report a leak as a violation).
  {
    Rig r(71);
    Scene s = make_scene(r);
    (void)s;
    r.gd.reset();
    CHECK(r.clean());
  }
}

}  // namespace

int main() {
  test_info();
  test_buffers();
  test_images();
  test_modules_and_pipelines();
  test_triangle();
  test_indexed_instanced();
  test_state();
  test_texture();
  test_parts();
  test_failures();
  if (g_failed) {
    printf("Vc6V3dGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dGraphicsDeviceTest: passed\n");
  return 0;
}
