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

// Host test of the A2xx 3D device (docs/Hardware/Qualcomm/AdrenoA2xx.md 11; J4) on the GPU model of tests/FakeAdrenoA2xxGpu.hpp, whose CP runs the
// jobs and walks their IBs: the device information, resources and their refusals, the pixel round trip through mip levels, pipelines (the patched
// vertex fetch, SQ_PROGRAM_CNTL, the states) and their refusals, a cleared pass with draws on A220 and A200 (every tile calls the draw IB and the
// resolve IB, the viewport and constants, the vertex fetch constant), the restore of a pass that does not clear, a depth-only pass, textures, the
// base vertex of an indexed draw, a pass split into several frames, a frame split into several jobs, the failures of submit() (each GdFailure), out of
// memory while making resources, present(), and that nothing leaks.
#include <stdio.h>
#include <string.h>
#include <optional>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA2xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxIsa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA2xxGpu;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA200 = 0x02000000u, kA220 = 0x02020000u;
constexpr uint32_t kSetConstant = 0x2d, kDrawIndx = 0x22, kIbPfd = 0x37, kImLoadImmediate = 0x2b;

uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

std::vector<uint8_t> image(uint32_t dwords, uint32_t version_index, uint32_t version) {
  std::vector<uint8_t> bytes(dwords * 4u);
  for (uint32_t i = 1; i < dwords; ++i) {
    const uint32_t v = i == version_index ? version : 0xA000u + i;
    for (uint32_t k = 0; k < 4; ++k) bytes[i * 4 + k] = static_cast<uint8_t>(v >> (8 * k));
  }
  return bytes;
}

constexpr const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
    "0: ADD TEMP[0], IN[0], CONST[0]\n1: MOV OUT[0], TEMP[0]\n2: MUL OUT[1], IN[1], CONST[1]\n3: END\n";
constexpr const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
constexpr const char* kTextured =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";
constexpr const char* kFlat = "FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
constexpr const char* kVsSampler =
    "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n0: MOV OUT[0], IN[0]\n"
    "1: TXL OUT[1], IN[0], SAMP[0], 2D\n2: END\n";
constexpr const char* kFragCoord =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], POSITION\nDCL IN[2], FACE\nDCL OUT[0], COLOR\nDCL TEMP[0]\n"
    "0: MUL TEMP[0].xy, IN[1], IN[2].xxxx\n1: MOV TEMP[0].zw, IN[0]\n2: MOV OUT[0], TEMP[0]\n3: END\n";
constexpr const char* kVsOneOutput = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n";

// One GPU, started, with its compiler and the 3D device.
struct Rig {
  DmaArena& arena;
  FakeAdrenoA2xxGpu gpu;
  FakeDriverTime time;
  std::vector<uint8_t> pm4, pfp;
  AdrenoA2xxFirmware firmware;
  AdrenoA2xxGpu core;
  AdrenoA2xxShaderBackend backend;
  std::optional<AdrenoA2xxGraphicsDevice> device;
  Rig(DmaArena& a, uint32_t dt_id, const GdLimits& limits = {})
      : arena(a), pm4(image(1 + 3 * 8, 1, 0x00220470u)), pfp(image(1 + 10, 5, 0x00220471u)), firmware(a), core(gpu.model, time, a), backend(a) {
    CHECK(firmware.adopt(ConstByteView(pm4.data(), pm4.size()), ConstByteView(pfp.data(), pfp.size())) == FirmwareError::None);
    CHECK(core.initialize(*identify_device_tree(dt_id), firmware) == GpuError::None);
    device.emplace(a, core, backend, limits);
  }
  ~Rig() {
    device.reset();   // (its memory is unmapped from the GPU, which is still running)
    core.shutdown();
  }
  AdrenoA2xxGraphicsDevice& dev() { return *device; }
  const ChipInfo& chip() const { return core.chip().info(); }
  uint32_t word(uint32_t address) {
    uint32_t v = 0;
    CHECK(gpu.read32(address, &v));
    return v;
  }
};

// --- What the CP executed ------------------------------------------------------------------------------------------------------------------------

using Packets = std::vector<FakeAdrenoA2xxGpu::Packet>;

bool has(const std::vector<uint32_t>& values, uint32_t value) {
  for (uint32_t v : values)
    if (v == value) return true;
  return false;
}
bool is_set_constant(const FakeAdrenoA2xxGpu::Packet& p, ConstantSpace space) {
  return p.type == 3 && p.opcode == kSetConstant && !p.payload.empty() && (p.payload[0] >> 16 & 0xFF) == static_cast<uint32_t>(space);
}
// Every value written to a context register through CP_SET_CONSTANT, in order.
std::vector<uint32_t> reg_writes(const Packets& packets, uint32_t reg) {
  std::vector<uint32_t> out;
  for (const auto& p : packets) {
    if (!is_set_constant(p, ConstantSpace::Register)) continue;
    const uint32_t first = 0x2000 + (p.payload[0] & 0xFFFF);
    if (reg >= first && reg - first < p.payload.size() - 1) out.push_back(p.payload[1 + reg - first]);
  }
  return out;
}
// The payload of every CP_SET_CONSTANT to one constant offset (the values after the offset dword).
std::vector<std::vector<uint32_t>> constant_writes(const Packets& packets, ConstantSpace space, uint32_t offset) {
  std::vector<std::vector<uint32_t>> out;
  for (const auto& p : packets)
    if (is_set_constant(p, space) && (p.payload[0] & 0xFFFF) == offset) out.emplace_back(p.payload.begin() + 1, p.payload.end());
  return out;
}
size_t count(const Packets& packets, uint32_t opcode) {
  size_t n = 0;
  for (const auto& p : packets) n += p.type == 3 && p.opcode == opcode;
  return n;
}
// The CP_INDIRECT_BUFFER_PFD calls of one IB.
size_t calls_to(const Packets& packets, uint32_t address) {
  size_t n = 0;
  for (const auto& p : packets) n += p.type == 3 && p.opcode == kIbPfd && p.payload.size() >= 2 && p.payload[0] == address;
  return n;
}

// --- A scene -------------------------------------------------------------------------------------------------------------------------------------

struct Scene {
  graphics::IShaderModule* vs = nullptr;
  graphics::IShaderModule* ps = nullptr;
  graphics::IPipeline* pipeline = nullptr;
  graphics::IBuffer* vertices = nullptr;
  graphics::IImage* color = nullptr;
  graphics::IImage* depth = nullptr;
};

graphics::IShaderModule* module(graphics::IGraphicsDevice& dev, graphics::ShaderStage stage, const char* text) {
  graphics::ShaderModuleDesc d;
  d.stage = stage;
  d.tgsi = text;
  return dev.create_shader_module(d);
}

graphics::GraphicsPipelineDesc pipeline_desc(graphics::IShaderModule* vs, graphics::IShaderModule* ps) {
  graphics::GraphicsPipelineDesc d;
  d.vertex_shader = vs;
  d.fragment_shader = ps;
  d.vertex_stride = 28;
  d.attributes[0] = {0, graphics::VertexFormat::Float3, 0};
  d.attributes[1] = {1, graphics::VertexFormat::Float4, 12};
  d.attribute_count = 2;
  d.varying_count = 1;
  d.cull_mode = graphics::CullMode::None;
  d.depth_test = true;
  d.depth_write = true;
  return d;
}

graphics::IImage* make_image(graphics::IGraphicsDevice& dev, uint32_t w, uint32_t h, graphics::Format format, uint32_t usage, bool stencil = false,
                             uint32_t levels = 1) {
  graphics::ImageDesc d;
  d.extent = {w, h};
  d.format = format;
  d.usage = usage;
  d.stencil = stencil;
  d.mip_levels = levels;
  return dev.create_image(d);
}

Scene make_scene(Rig& rig, uint32_t width = 64, uint32_t height = 32, bool stencil = false) {
  Scene s;
  graphics::IGraphicsDevice& dev = rig.dev();
  s.vs = module(dev, graphics::ShaderStage::Vertex, kVertex);
  s.ps = module(dev, graphics::ShaderStage::Fragment, kFragment);
  s.pipeline = dev.create_graphics_pipeline(pipeline_desc(s.vs, s.ps));
  s.vertices = dev.create_buffer(28 * 6, graphics::kBufferVertex);
  if (s.vertices) {
    ByteView bytes = s.vertices->map();
    const float tri[] = {-1, -1, 0.5f, 1, 0, 0, 1, 1, -1, 0.5f, 0, 1, 0, 1, -1, 1, 0.5f, 0, 0, 1, 1,
                         0,  0,  0.5f, 1, 1, 1, 1, 1, 1,  0.5f, 1, 1, 1, 1, 0, 1, 0.5f, 1, 1, 1, 1};
    for (uint32_t i = 0; i < sizeof(tri) / 4; ++i) {
      const uint32_t v = fbits(tri[i]);
      for (uint32_t k = 0; k < 4; ++k) bytes[i * 4 + k] = static_cast<uint8_t>(v >> (8 * k));
    }
    s.vertices->unmap();
  }
  s.color = make_image(dev, width, height, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImagePresent);
  s.depth = make_image(dev, width, height, graphics::Format::D32Float, graphics::kImageDepthAttachment, stencil);
  return s;
}

void record_pass(graphics::ICommandBuffer& cb, const Scene& s, uint32_t draws, bool clear = true) {
  graphics::RenderPassBegin pass;
  pass.color = s.color;
  pass.depth = s.depth;
  pass.clear_color = clear;
  pass.clear_color_value = {1.0f, 0.5f, 0.0f, 1.0f};
  pass.clear_depth = clear;
  pass.clear_depth_value = 1.0f;
  cb.begin_render_pass(pass);
  cb.bind_pipeline(s.pipeline);
  cb.bind_vertex_buffer(s.vertices);
  for (uint32_t i = 0; i < draws; ++i) {
    const float constants[8] = {0.25f, 0, 0, 0, 1, 1, 1, float(i)};
    cb.push_constants(constants, sizeof(constants));
    cb.draw(3, 0);
  }
  cb.end_render_pass();
}

// Runs one recording; the result of submit().
bool run(Rig& rig, void (*record)(graphics::ICommandBuffer&, const void*), const void* context) {
  graphics::ICommandBuffer* cb = rig.dev().create_command_buffer();
  CHECK(cb != nullptr);
  if (!cb) return false;
  cb->begin();
  record(*cb, context);
  const bool ok = rig.dev().submit(cb);
  rig.dev().destroy_command_buffer(cb);
  return ok;
}

// --- Tests ---------------------------------------------------------------------------------------------------------------------------------------

void test_info_and_resources(DmaArena& arena) {
  Rig rig(arena, kA220);
  AdrenoA2xxGraphicsDevice& dev = rig.dev();
  CHECK(!dev.ready() && dev.create_buffer(16, graphics::kBufferVertex) == nullptr);   // nothing before initialize()
  CHECK(dev.initialize() && dev.ready() && dev.initialize());
  CHECK(dev.helper_address() != 0 && dev.stream_address() != 0);
  const graphics::DeviceInfo info = dev.info();
  CHECK(info.kind == graphics::DeviceKind::Gpu && info.accelerated && info.max_push_constant_bytes == kGdPushConstantBytes);
  CHECK(info.features == (graphics::kFeatureLines | graphics::kFeatureBlendState) && info.blend_constant && info.features2 == 0);
  CHECK(info.limits.color_targets == 1 && info.limits.vertex_buffers == 1 && info.limits.texture_units == kGdTextureUnits && info.limits.stencil);
  CHECK(info.limits.varyings == kGdVaryings && !info.limits.sampled_depth);
  CHECK(dev.max_image_dimension() == kGdMaxDimension && dev.buffers_in_place());

  // The helper buffer holds what helper_buffer_contents() gives (the clear quad, the restore texture coordinates, the zero indices).
  {
    uint32_t want[kHelperBufferDwords] = {};
    CHECK(helper_buffer_contents(ArrayView<uint32_t>(want, kHelperBufferDwords), 0));
    for (uint32_t i = 0; i < kHelperBufferDwords; ++i) CHECK_EQ(rig.word(dev.helper_address() + i * 4), want[i]);
  }

  // A buffer is GPU memory: what the CPU writes, the GPU address reads.
  graphics::IBuffer* buffer = dev.create_buffer(100, graphics::kBufferVertex | graphics::kBufferIndex);
  CHECK(buffer && buffer->size() == 100 && buffer->map().size() == 100);
  if (buffer) {
    ByteView bytes = buffer->map();
    bytes[96] = 0x78, bytes[97] = 0x56, bytes[98] = 0x34, bytes[99] = 0x12;
    buffer->unmap();
    CHECK_EQ(rig.word(dev.gpu_address(buffer) + 96), 0x12345678u);
    buffer->unmap_range(0, 4, false);
    buffer->unmap_range(200, 4, false);   // (out of range: the whole buffer is cleaned)
  }
  CHECK(dev.create_buffer(0, graphics::kBufferVertex) == nullptr);
  CHECK(dev.create_buffer(64, graphics::kBufferStorage) == nullptr);
  CHECK(dev.create_buffer(uint64_t{1} << 32, graphics::kBufferVertex) == nullptr);   // more than the GPU window
  CHECK(dev.gpu_address(static_cast<graphics::IBuffer*>(nullptr)) == 0);

  // Images: the formats and uses the device takes.
  using graphics::Format;
  CHECK(make_image(dev, 0, 4, Format::B8G8R8A8Unorm, graphics::kImageSampled) == nullptr);
  CHECK(make_image(dev, kGdMaxDimension + 1, 4, Format::B8G8R8A8Unorm, graphics::kImageSampled) == nullptr);
  CHECK(make_image(dev, 4, 4, Format::R32Float, graphics::kImageSampled) == nullptr);
  CHECK(make_image(dev, 4, 4, Format::D32Float, graphics::kImageDepthAttachment | graphics::kImageSampled) == nullptr);
  CHECK(make_image(dev, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageDepthAttachment) == nullptr);
  CHECK(make_image(dev, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageSampled, true) == nullptr);
  CHECK(make_image(dev, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageSampled | graphics::kImageStorage) == nullptr);
  CHECK(make_image(dev, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageSampled, false, 4) == nullptr);   // 4x4 has 3 levels
  CHECK(make_image(dev, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageSampled, false, 0) == nullptr);
  {
    graphics::ImageDesc d;
    d.extent = {4, 4};
    d.format = Format::B8G8R8A8Unorm;
    d.usage = graphics::kImageColorAttachment;
    d.samples = 4;
    CHECK(dev.create_image(d) == nullptr);
    d.samples = 1;
    d.layers = 2;
    CHECK(dev.create_image(d) == nullptr);
  }

  // Pixels through every level: what is written is read back, at the level's place in the linear layout (pitch of 32 pixels).
  graphics::IImage* img = make_image(dev, 40, 10, Format::R8G8B8A8Unorm, graphics::kImageSampled | graphics::kImageColorAttachment, false, 3);
  CHECK(img && img->mip_levels() == 3 && img->format() == Format::R8G8B8A8Unorm);
  if (img) {
    std::vector<uint32_t> level0(40 * 10), level2(10 * 2), back(40 * 10);
    for (uint32_t i = 0; i < level0.size(); ++i) level0[i] = 0xFF000000u | i;
    for (uint32_t i = 0; i < level2.size(); ++i) level2[i] = 0x80000000u | i;
    CHECK(img->write_pixels(ArrayView<const uint32_t>(level0.data(), level0.size())));
    CHECK(img->write_mip_pixels(2, ArrayView<const uint32_t>(level2.data(), level2.size())));
    CHECK(img->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == level0);
    std::vector<uint32_t> back2(20);
    CHECK(img->read_mip_pixels(2, ArrayView<uint32_t>(back2.data(), back2.size())) && back2 == level2);
    // The GPU sees row 1 of level 0 at 64 pixels (40 aligned to 32) from the start.
    CHECK_EQ(rig.word(dev.gpu_address(img) + 64 * 4), level0[40]);
    CHECK(!img->write_mip_pixels(3, ArrayView<const uint32_t>(level2.data(), level2.size())));
    CHECK(!img->write_mip_pixels(2, ArrayView<const uint32_t>(level2.data(), 3)));
    CHECK(!img->read_mip_pixels(1, ArrayView<uint32_t>(back2.data(), back2.size())));   // 20 x 5 does not fit 20 pixels
  }
  graphics::IImage* depth = make_image(dev, 16, 16, Format::D32Float, graphics::kImageDepthAttachment, true);
  CHECK(depth != nullptr);
  if (depth) {
    std::vector<uint32_t> p(256);
    CHECK(!depth->read_pixels(ArrayView<uint32_t>(p.data(), p.size())));   // depth is not the CPU's to read
  }

  // Shader modules: compiled, or refused with the compiler's message.
  CHECK(module(dev, graphics::ShaderStage::Vertex, kVertex) != nullptr && strcmp(dev.last_shader_message(), "") == 0);
  CHECK(module(dev, graphics::ShaderStage::Vertex, "VERT\nDCL OUT[0], POSITION\n0: FROB OUT[0]\n1: END\n") == nullptr);
  CHECK(strlen(dev.last_shader_message()) > 0);
  CHECK(module(dev, graphics::ShaderStage::Geometry, kVertex) == nullptr);
  graphics::ShaderModuleDesc none;
  none.stage = graphics::ShaderStage::Vertex;
  CHECK(dev.create_shader_module(none) == nullptr);

  // Destroying something of another device (or twice) does nothing.
  dev.destroy_buffer(buffer);
  dev.destroy_buffer(buffer);
  dev.destroy_image(nullptr);
  dev.destroy_pipeline(nullptr);
  dev.destroy_command_buffer(nullptr);
}

void test_pipelines(DmaArena& arena) {
  Rig rig(arena, kA220);
  AdrenoA2xxGraphicsDevice& dev = rig.dev();
  CHECK(dev.initialize());
  graphics::IShaderModule* vs = module(dev, graphics::ShaderStage::Vertex, kVertex);
  graphics::IShaderModule* ps = module(dev, graphics::ShaderStage::Fragment, kFragment);
  graphics::IShaderModule* textured = module(dev, graphics::ShaderStage::Fragment, kTextured);
  CHECK(vs && ps && textured);
  CHECK(dev.create_graphics_pipeline(pipeline_desc(vs, ps)) != nullptr);
  CHECK(dev.create_graphics_pipeline(pipeline_desc(ps, vs)) == nullptr);
  CHECK(dev.create_graphics_pipeline(pipeline_desc(vs, nullptr)) == nullptr);

  // The vertex formats: float, half, the normalised ones and BGRA8 are fetched; integers and packed words are refused.
  using graphics::VertexFormat;
  const VertexFormat taken[] = {VertexFormat::Float2, VertexFormat::Half4, VertexFormat::Unorm8x4, VertexFormat::Snorm16x2, VertexFormat::Bgra8Unorm};
  for (VertexFormat f : taken) {
    graphics::GraphicsPipelineDesc d = pipeline_desc(vs, ps);
    d.attributes[1].format = f;
    CHECK(dev.create_graphics_pipeline(d) != nullptr);
  }
  const VertexFormat refused[] = {VertexFormat::Uint8x4, VertexFormat::Sint32x2, VertexFormat::Rgb10A2Unorm};
  for (VertexFormat f : refused) {
    graphics::GraphicsPipelineDesc d = pipeline_desc(vs, ps);
    d.attributes[1].format = f;
    CHECK(dev.create_graphics_pipeline(d) == nullptr);
  }
  auto refuses = [&](auto change, graphics::IShaderModule* v, graphics::IShaderModule* p) {
    graphics::GraphicsPipelineDesc d = pipeline_desc(v, p);
    change(d);
    return dev.create_graphics_pipeline(d) == nullptr;
  };
  CHECK(refuses([](graphics::GraphicsPipelineDesc& d) { d.attribute_count = 1; }, vs, ps));                 // IN[1] has no attribute
  CHECK(refuses([](graphics::GraphicsPipelineDesc& d) { d.attributes[1].slot = 1; }, vs, ps));              // one vertex buffer
  CHECK(refuses([](graphics::GraphicsPipelineDesc& d) { d.attributes[1].per_instance = true; }, vs, ps));
  CHECK(refuses([](graphics::GraphicsPipelineDesc& d) { d.vertex_stride = 256; }, vs, ps));                 // the fetch stride is 8 bits
  CHECK(refuses([](graphics::GraphicsPipelineDesc& d) { d.color_target_count = 2; }, vs, ps));
  CHECK(refuses([](graphics::GraphicsPipelineDesc& d) { d.multisample = true; }, vs, ps));
  CHECK(refuses([](graphics::GraphicsPipelineDesc& d) { d.fill_mode = graphics::FillMode::Wireframe; }, vs, ps));
  CHECK(refuses([](graphics::GraphicsPipelineDesc& d) { d.logic_op_enable = true; }, vs, ps));
  CHECK(refuses([](graphics::GraphicsPipelineDesc& d) { d.texture_count = 17; }, vs, ps));
  CHECK(refuses([](graphics::GraphicsPipelineDesc& d) {
    d.blend.custom = true;
    d.blend.enable = true;
    d.blend.src_color = graphics::BlendFactor::Src1Color;
  }, vs, ps));
  CHECK(refuses([](graphics::GraphicsPipelineDesc&) {}, vs, textured));                                    // samples unit 0, texture_count 0
  CHECK(!refuses([](graphics::GraphicsPipelineDesc& d) { d.texture_count = 1; }, vs, textured));
  graphics::IShaderModule* flat = module(dev, graphics::ShaderStage::Fragment, kFlat);
  CHECK(flat && refuses([](graphics::GraphicsPipelineDesc&) {}, vs, flat));                                 // flat shading is refused
  graphics::IShaderModule* vs_sampler = module(dev, graphics::ShaderStage::Vertex, kVsSampler);
  if (vs_sampler) CHECK(refuses([](graphics::GraphicsPipelineDesc& d) { d.texture_count = 1; d.attribute_count = 1; }, vs_sampler, ps));
  graphics::IShaderModule* vs_one = module(dev, graphics::ShaderStage::Vertex, kVsOneOutput);
  CHECK(vs_one && refuses([](graphics::GraphicsPipelineDesc& d) { d.attribute_count = 1; }, vs_one, ps));   // GENERIC[0] is not written
}

struct PassContext {
  const Scene* scene;
  uint32_t draws;
  bool clear;
};

void record_scene(graphics::ICommandBuffer& cb, const void* c) {
  const PassContext& p = *static_cast<const PassContext*>(c);
  record_pass(cb, *p.scene, p.draws, p.clear);
}

void test_cleared_pass(DmaArena& arena, uint32_t dt_id, uint32_t width, uint32_t height) {
  Rig rig(arena, dt_id);
  AdrenoA2xxGraphicsDevice& dev = rig.dev();
  CHECK(dev.initialize());
  const Scene s = make_scene(rig, width, height);
  CHECK(s.pipeline && s.vertices && s.color && s.depth);
  if (!s.pipeline || !s.color || !s.depth) return;
  BinPlan plan;
  CHECK(plan_bins(0, 0, width, height, 4, 4, rig.chip().a20x, rig.chip().gmem_bytes, plan) == BinError::None);
  const uint32_t tiles = plan.tiles();

  rig.gpu.packets.clear();
  const PassContext ctx{&s, 2, true};
  CHECK(run(rig, record_scene, &ctx));
  CHECK_EQ(static_cast<uint32_t>(dev.failure()), 0);
  CHECK_EQ(dev.jobs_submitted(), 1);
  CHECK_EQ(dev.frames_run(), 1);
  const Packets& pk = rig.gpu.packets;
  // Every tile calls the draw IB once and the resolve IB once.
  CHECK_EQ(calls_to(pk, dev.stream_address() + kGdDrawOffset), tiles);
  CHECK_EQ(calls_to(pk, dev.stream_address() + kGdResolveOffset), tiles);
  // A cleared pass restores nothing: no texture constant 0 (the restore's source) is written.
  CHECK(constant_writes(pk, ConstantSpace::Fetch, texture_constant_offset(0)).empty());
  // The draws: two per tile with their programs (the user's vertex program after the clear's), the clears' draws besides.
  CHECK(count(pk, kDrawIndx) >= size_t{tiles} * 3);
  CHECK(count(pk, kImLoadImmediate) >= size_t{tiles} * 4);
  // The viewport over the whole pass: x scale w/2, offset w/2 (the clears and the resolve write viewports of their own as well).
  CHECK(has(reg_writes(pk, reg::kPaClVportXscale), fbits(float(width) / 2)));
  CHECK(has(reg_writes(pk, reg::kPaClVportXoffset), fbits(float(width) / 2)));
  CHECK(has(reg_writes(pk, reg::kPaClVportYscale), fbits(float(height) / 2)));   // (+Y down: no flip)
  // The vertex stream at the buffer (slot 20, sub-slot 0): address | 3 (the fetch constant's type), and the size in dwords.
  const auto vc = constant_writes(pk, ConstantSpace::Fetch, vertex_constant_offset(kFirstVertexStreamSlot, 0));
  CHECK(!vc.empty() && vc.back().size() == 2 && (vc.back()[0] & ~3u) == dev.gpu_address(s.vertices));
  // The push constants: row 0 = (0.25, 0, 0, 0), row 1 = (1, 1, 1, i): the last draw's.
  bool constants_seen = false;
  for (const auto& p : pk) {
    if (!is_set_constant(p, ConstantSpace::Alu) || (p.payload[0] & 0xFFFF) != alu_constant_offset(kVsConstantBase, 0) || p.payload.size() < 9) continue;
    constants_seen |= p.payload[1] == fbits(0.25f) && p.payload[5] == fbits(1.0f) && p.payload[8] == fbits(1.0f);
  }
  CHECK(constants_seen);
  // The colour and depth surfaces of the frame: RB_COLOR_INFO with B8G8R8A8 and the depth at its GMEM base.
  CHECK(!reg_writes(pk, reg::kRbColorInfo).empty() && !reg_writes(pk, reg::kRbDepthInfo).empty());
  // SQ_PROGRAM_CNTL of the pipeline: VS and PS resources, pixel export mode 2, one parameter exported.
  bool cntl = false;
  for (uint32_t v : reg_writes(pk, reg::kSqProgramCntl))
    cntl |= reg::kSqProgramCntl_PsExportMode.take(v) == 2 && reg::kSqProgramCntl_VsExportCount.take(v) == 0 && (v & (3u << 16)) == (3u << 16);
  CHECK(cntl);

  // The pass again without a clear: the colour and the depth are restored first (texture constant 0 is the restore source).
  rig.gpu.packets.clear();
  const PassContext again{&s, 1, false};
  CHECK(run(rig, record_scene, &again));
  CHECK_EQ(dev.jobs_submitted(), 2);
  const auto restores = constant_writes(rig.gpu.packets, ConstantSpace::Fetch, texture_constant_offset(0));
  CHECK(restores.size() >= tiles);

  // A pass with neither clears nor draws runs nothing.
  const PassContext empty{&s, 0, false};
  CHECK(run(rig, record_scene, &empty));
  CHECK_EQ(dev.jobs_submitted(), 2);
}

struct BaseVertexContext {
  const Scene* scene;
  graphics::IBuffer* indices;
  int32_t vertex_offset;
};
void record_indexed(graphics::ICommandBuffer& cb, const void* c) {
  const BaseVertexContext& b = *static_cast<const BaseVertexContext*>(c);
  graphics::RenderPassBegin pass;
  pass.color = b.scene->color;
  pass.clear_color = true;
  cb.begin_render_pass(pass);
  cb.bind_pipeline(b.scene->pipeline);
  cb.bind_vertex_buffer(b.scene->vertices);
  cb.bind_index_buffer(b.indices, graphics::IndexType::Uint16);
  cb.draw_indexed(3, 0, b.vertex_offset);
  cb.end_render_pass();
}

// A pixel shader reading gl_FragCoord and FACE: the pipeline sets PARAM_GEN and SC_OUTPUT_SCREEN_XY, PARAM_GEN_POS = the interpolated inputs (R3
// after GENERIC[0] at location 2); a pipeline without them sets neither. On A20x every tile writes PS C64 = the tile origin the program adds.
void test_param_input(DmaArena& arena, uint32_t dt_id) {
  Rig rig(arena, dt_id);
  AdrenoA2xxGraphicsDevice& dev = rig.dev();
  CHECK(dev.initialize());
  Scene s = make_scene(rig, 640, 480);
  graphics::IShaderModule* ps = module(dev, graphics::ShaderStage::Fragment, kFragCoord);
  CHECK(ps != nullptr);
  if (!ps) return;
  s.pipeline = dev.create_graphics_pipeline(pipeline_desc(s.vs, ps));
  CHECK(s.pipeline != nullptr);
  if (!s.pipeline) return;
  const PassContext ctx{&s, 1, true};
  CHECK(run(rig, record_scene, &ctx));
  const Packets& pk = rig.gpu.packets;
  bool cntl = false, misc = false;
  for (uint32_t v : reg_writes(pk, reg::kSqProgramCntl)) cntl |= reg::kSqProgramCntl_ParamGen.take(v) == 1 && reg::kSqProgramCntl_PsExportMode.take(v) == 2;
  for (uint32_t v : reg_writes(pk, reg::kSqContextMisc))
    misc |= reg::kSqContextMisc_ScOutputScreenXy.take(v) == 1 && reg::kSqContextMisc_ParamGenPos.take(v) == 3;
  CHECK(cntl && misc);
  // The tile origin for the A20x fragment position: PS C64 per tile (the GMEM path of a 640 x 480 frame has several tiles).
  const auto c64 = constant_writes(pk, ConstantSpace::Alu, alu_constant_offset(kPsConstantBase, kPsTileOffsetRow));
  if (rig.chip().a20x) CHECK(c64.size() > 1);
  else CHECK(c64.empty());

  // The plain pipeline: neither bit.
  rig.gpu.packets.clear();
  Scene plain = make_scene(rig, 64, 32);
  const PassContext plain_ctx{&plain, 1, true};
  CHECK(run(rig, record_scene, &plain_ctx));
  bool any = false;
  for (uint32_t v : reg_writes(rig.gpu.packets, reg::kSqProgramCntl)) any |= reg::kSqProgramCntl_ParamGen.take(v) == 1;
  for (uint32_t v : reg_writes(rig.gpu.packets, reg::kSqContextMisc)) any |= reg::kSqContextMisc_ScOutputScreenXy.take(v) == 1;
  CHECK(!any);
}

void test_indexed_and_states(DmaArena& arena) {
  Rig rig(arena, kA220);
  AdrenoA2xxGraphicsDevice& dev = rig.dev();
  CHECK(dev.initialize());
  const Scene s = make_scene(rig);
  graphics::IBuffer* indices = dev.create_buffer(6, graphics::kBufferIndex);
  CHECK(s.pipeline && indices);
  if (!s.pipeline || !indices) return;
  ByteView ib = indices->map();
  ib[0] = 0, ib[1] = 0, ib[2] = 1, ib[3] = 0, ib[4] = 2, ib[5] = 0;
  indices->unmap();

  // A base vertex moves the stream: vertex_offset x stride from the buffer's start; the draw reads the index buffer.
  rig.gpu.packets.clear();
  const BaseVertexContext moved{&s, indices, 2};
  CHECK(run(rig, record_indexed, &moved));
  const auto vc = constant_writes(rig.gpu.packets, ConstantSpace::Fetch, vertex_constant_offset(kFirstVertexStreamSlot, 0));
  CHECK(!vc.empty() && (vc.back()[0] & ~3u) == dev.gpu_address(s.vertices) + 2 * 28);
  bool dma_draw = false;
  for (const auto& p : rig.gpu.packets)
    if (p.type == 3 && p.opcode == kDrawIndx && p.payload.size() >= 4) dma_draw |= has(p.payload, dev.gpu_address(indices));
  CHECK(dma_draw);
  // One that moves the stream before the buffer is refused.
  const BaseVertexContext before{&s, indices, -1};
  CHECK(!run(rig, record_indexed, &before) && dev.failure() == GdFailure::Unsupported);
  // Indices past the index buffer.
  graphics::IBuffer* small = dev.create_buffer(4, graphics::kBufferIndex);
  const BaseVertexContext past{&s, small, 0};
  CHECK(small && !run(rig, record_indexed, &past) && dev.failure() == GdFailure::BadDraw);

  // A pipeline with blending, culling, stencil and a scissor: the states reach their registers.
  graphics::GraphicsPipelineDesc d = pipeline_desc(module(dev, graphics::ShaderStage::Vertex, kVertex), module(dev, graphics::ShaderStage::Fragment, kFragment));
  d.cull_mode = graphics::CullMode::Back;
  d.front_face = graphics::FrontFace::Clockwise;
  d.blend.custom = true;
  d.blend.enable = true;
  d.blend.src_color = graphics::BlendFactor::SrcAlpha;
  d.blend.dst_color = graphics::BlendFactor::InvSrcAlpha;
  d.blend.color_op = graphics::BlendOp::ReverseSubtract;
  d.blend.src_alpha = graphics::BlendFactor::One;
  d.blend.dst_alpha = graphics::BlendFactor::Zero;
  d.blend.constant[0] = 1.0f;
  d.blend.constant[1] = 0.5f;
  d.blend.write_mask = 0xF;
  d.stencil.enable = true;
  d.stencil.compare = graphics::CompareOp::Equal;
  d.stencil.pass_op = graphics::StencilOp::Replace;
  d.stencil.reference = 7;
  graphics::IPipeline* states = dev.create_graphics_pipeline(d);
  CHECK(states != nullptr);
  Scene st = make_scene(rig, 64, 32, true);
  st.pipeline = states;
  struct Ctx {
    const Scene* s;
  } ctx{&st};
  rig.gpu.packets.clear();
  CHECK(run(rig, [](graphics::ICommandBuffer& cb, const void* c) {
    const Scene& sc = *static_cast<const Ctx*>(c)->s;
    graphics::RenderPassBegin pass;
    pass.color = sc.color;
    pass.depth = sc.depth;
    pass.clear_color = pass.clear_depth = pass.clear_stencil = true;
    cb.begin_render_pass(pass);
    cb.bind_pipeline(sc.pipeline);
    cb.bind_vertex_buffer(sc.vertices);
    cb.set_scissor({8, 4, 16, 8});
    graphics::Viewport v;
    v.x = 0, v.y = 0, v.width = 32, v.height = 16, v.min_depth = 0, v.max_depth = 1;
    cb.set_viewport(v);
    cb.draw(3, 0);
    cb.end_render_pass();
  }, &ctx));
  const Packets& pk = rig.gpu.packets;
  bool culls = false;
  for (uint32_t m : reg_writes(pk, reg::kPaSuScModeCntl))
    culls |= reg::kPaSuScModeCntl_CullBack.take(m) == 1 && reg::kPaSuScModeCntl_Face.take(m) == 1 && reg::kPaSuScModeCntl_CullFront.take(m) == 0;
  CHECK(culls);   // CULL_BACK and FACE (a clockwise front)
  CHECK(has(reg_writes(pk, reg::kPaClVportXscale), fbits(16.0f)));
  const std::vector<uint32_t> blend = reg_writes(pk, reg::kRbBlendControl);
  CHECK(!blend.empty());
  if (!blend.empty()) {
    CHECK_EQ(reg::kRbBlendControl_ColorSrcblend.take(blend.back()), reg::e::adreno_rb_blend_factor::kFactorSrcAlpha);
    CHECK_EQ(reg::kRbBlendControl_ColorDestblend.take(blend.back()), reg::e::adreno_rb_blend_factor::kFactorOneMinusSrcAlpha);
    CHECK_EQ(reg::kRbBlendControl_ColorCombFcn.take(blend.back()), reg::e::a2xx_rb_blend_opcode::kBlend2DstMinusSrc);
  }
  const std::vector<uint32_t> red = reg_writes(pk, reg::kRbBlendRed);
  CHECK(!red.empty() && red.back() == 255);
  const std::vector<uint32_t> green = reg_writes(pk, reg::kRbBlendGreen);
  CHECK(!green.empty() && green.back() == 128);
  const std::vector<uint32_t> br = reg_writes(pk, reg::kPaScWindowScissorBr);
  CHECK(!br.empty());
}

void test_textures_and_depth_only(DmaArena& arena) {
  Rig rig(arena, kA220);
  AdrenoA2xxGraphicsDevice& dev = rig.dev();
  CHECK(dev.initialize());
  Scene s = make_scene(rig);
  graphics::GraphicsPipelineDesc d = pipeline_desc(s.vs, module(dev, graphics::ShaderStage::Fragment, kTextured));
  d.texture_count = 1;
  s.pipeline = dev.create_graphics_pipeline(d);
  graphics::IImage* tex = make_image(dev, 16, 16, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled, false, 5);
  CHECK(s.pipeline && tex);
  if (!s.pipeline || !tex) return;
  struct Ctx {
    const Scene* s;
    graphics::IImage* tex;
    graphics::AddressMode mode;
    bool bind;
  };
  auto record = [](graphics::ICommandBuffer& cb, const void* c) {
    const Ctx& x = *static_cast<const Ctx*>(c);
    graphics::RenderPassBegin pass;
    pass.color = x.s->color;
    pass.clear_color = true;
    cb.begin_render_pass(pass);
    cb.bind_pipeline(x.s->pipeline);
    cb.bind_vertex_buffer(x.s->vertices);
    graphics::SamplerDesc sampler;
    sampler.filter = graphics::Filter::Linear;
    sampler.mip_filter = graphics::MipFilter::Linear;
    sampler.address_u = x.mode;
    sampler.max_lod = 3.0f;
    if (x.bind) cb.bind_texture(0, x.tex, sampler);
    cb.draw(3, 0);
    cb.end_render_pass();
  };
  rig.gpu.packets.clear();
  const Ctx good{&s, tex, graphics::AddressMode::Repeat, true};
  CHECK(run(rig, record, &good));
  const auto tc = constant_writes(rig.gpu.packets, ConstantSpace::Fetch, texture_constant_offset(0));
  bool found = false;
  for (const auto& w : tc) found |= w.size() == 6 && (w[1] & 0xFFFFF000u) == dev.gpu_address(tex);
  CHECK(found);
  const Ctx unbound{&s, tex, graphics::AddressMode::Repeat, false};
  CHECK(!run(rig, record, &unbound) && dev.failure() == GdFailure::TextureRefused);
  const Ctx border{&s, tex, graphics::AddressMode::ClampToBorder, true};
  CHECK(!run(rig, record, &border) && dev.failure() == GdFailure::TextureRefused);
  const Ctx target{&s, s.color, graphics::AddressMode::Repeat, true};   // not sampled, and the pass's target
  CHECK(!run(rig, record, &target) && dev.failure() == GdFailure::TextureRefused);

  // A depth-only pass: the colour half is the dummy surface, never stored (one resolve of the depth per tile).
  Scene depth_only = make_scene(rig);
  depth_only.color = nullptr;
  rig.gpu.packets.clear();
  const PassContext ctx{&depth_only, 1, true};
  CHECK(run(rig, record_scene, &ctx));
  CHECK_EQ(static_cast<uint32_t>(dev.failure()), 0);
}

void test_frames_and_jobs(DmaArena& arena) {
  Rig rig(arena, kA220);
  AdrenoA2xxGraphicsDevice& dev = rig.dev();
  CHECK(dev.initialize());
  const Scene s = make_scene(rig);
  CHECK(s.pipeline != nullptr);
  if (!s.pipeline) return;
  // Enough draws (each with its push constants) to fill the draw IB: the pass runs as several frames, the later ones restoring the targets.
  const PassContext many{&s, 3000, true};
  rig.gpu.packets.clear();
  CHECK(run(rig, record_scene, &many));
  CHECK_EQ(static_cast<uint32_t>(dev.failure()), 0);
  CHECK(dev.frames_run() >= 2);
  CHECK_EQ(dev.jobs_submitted(), dev.frames_run());
  CHECK(!constant_writes(rig.gpu.packets, ConstantSpace::Fetch, texture_constant_offset(0)).empty());

  // A large target has many tiles: each tile's packets go into the main IB, which is split into several jobs when it fills (its own arena: the
  // targets take 32 MiB).
  DmaArena large(uint64_t{256} << 20);
  Rig big(large, kA220);
  CHECK(big.dev().initialize());
  const Scene b = make_scene(big, 2048, 2048);
  CHECK(b.pipeline && b.color && b.depth);
  if (!b.color || !b.depth) return;
  BinPlan plan;
  CHECK(plan_bins(0, 0, 2048, 2048, 4, 4, false, big.chip().gmem_bytes, plan) == BinError::None);
  const PassContext one{&b, 1, false};
  big.gpu.packets.clear();
  CHECK(run(big, record_scene, &one));
  CHECK_EQ(static_cast<uint32_t>(big.dev().failure()), 0);
  CHECK_EQ(big.dev().frames_run(), 1);
  CHECK(big.dev().jobs_submitted() >= 1);
  CHECK_EQ(calls_to(big.gpu.packets, big.dev().stream_address() + kGdDrawOffset), plan.tiles());
  printf("2048x2048: %u tiles in %llu jobs\n", plan.tiles(), (unsigned long long)big.dev().jobs_submitted());
}

// Small limits: a pass of a few draws runs as several frames, a frame's tiles as several jobs (by the texture-coordinate area and by the main IB).
void test_small_limits(DmaArena& arena) {
  for (uint32_t which = 0; which < 2; ++which) {
    GdLimits limits;
    limits.draw_ib_dwords = 1200;
    if (which == 0) limits.texcoord_tiles = 2;
    else limits.main_ib_dwords = 700;
    Rig rig(arena, kA220, limits);
    AdrenoA2xxGraphicsDevice& dev = rig.dev();
    CHECK(dev.initialize());
    const Scene s = make_scene(rig, 640, 480);
    CHECK(s.pipeline && s.color && s.depth);
    if (!s.pipeline || !s.color || !s.depth) return;
    BinPlan plan;
    CHECK(plan_bins(0, 0, 640, 480, 4, 4, false, rig.chip().gmem_bytes, plan) == BinError::None);
    const uint32_t tiles = plan.tiles();
    CHECK(tiles >= 4);
    // One frame of one draw, restoring (no clear): split by tiles.
    rig.gpu.packets.clear();
    const PassContext one{&s, 1, false};
    CHECK(run(rig, record_scene, &one));
    CHECK_EQ(static_cast<uint32_t>(dev.failure()), 0);
    CHECK_EQ(dev.frames_run(), 1);
    CHECK(dev.jobs_submitted() >= 2);
    if (which == 0) CHECK_EQ(dev.jobs_submitted(), (tiles + 1) / 2);
    CHECK_EQ(calls_to(rig.gpu.packets, dev.stream_address() + kGdDrawOffset), tiles);
    printf("limits %u: %u tiles in %llu jobs\n", which, tiles, (unsigned long long)dev.jobs_submitted());
    // Many draws: several frames, every tile of each frame calls that frame's draw IB.
    const uint64_t jobs = dev.jobs_submitted();
    rig.gpu.packets.clear();
    const PassContext many{&s, 40, true};
    CHECK(run(rig, record_scene, &many));
    CHECK_EQ(static_cast<uint32_t>(dev.failure()), 0);
    CHECK(dev.frames_run() >= 3);
    CHECK(dev.jobs_submitted() > jobs);
    CHECK_EQ(calls_to(rig.gpu.packets, dev.stream_address() + kGdDrawOffset), (dev.frames_run() - 1) * tiles);
  }
  // A limit no draw fits: refused, not drawn in part.
  GdLimits tiny;
  tiny.draw_ib_dwords = 16;
  Rig rig(arena, kA220, tiny);
  CHECK(rig.dev().initialize());
  const Scene s = make_scene(rig);
  const PassContext one{&s, 1, false};
  CHECK(!run(rig, record_scene, &one) && rig.dev().failure() == GdFailure::StateRefused);
}

void test_failures(DmaArena& arena) {
  Rig rig(arena, kA220);
  AdrenoA2xxGraphicsDevice& dev = rig.dev();
  CHECK(!dev.submit(nullptr) && dev.failure() == GdFailure::NotRecorded);   // (not initialised either)
  CHECK(dev.initialize());
  const Scene s = make_scene(rig);
  CHECK(s.pipeline != nullptr);
  CHECK(!dev.submit(nullptr) && dev.failure() == GdFailure::NotRecorded);
  CHECK(dev.last_submit_failure() != 0);
  CHECK(strcmp(gd_failure_name(GdFailure::BadDraw), "bad draw") == 0);

  struct Ctx {
    const Scene* s;
    int which;
  };
  auto record = [](graphics::ICommandBuffer& cb, const void* c) {
    const Ctx& x = *static_cast<const Ctx*>(c);
    const Scene& sc = *x.s;
    graphics::RenderPassBegin pass;
    pass.color = sc.color;
    pass.depth = sc.depth;
    switch (x.which) {
      case 0: cb.bind_pipeline(sc.pipeline); cb.draw(3, 0); return;   // a draw outside a pass
      case 1: pass.color = pass.depth = nullptr; cb.begin_render_pass(pass); cb.end_render_pass(); return;
      case 2: cb.begin_render_pass(pass); return;                      // never ended
      case 3: cb.begin_render_pass(pass); cb.bind_pipeline(sc.pipeline); cb.bind_vertex_buffer(sc.vertices); cb.draw(7, 0); cb.end_render_pass(); return;
      case 4: cb.begin_render_pass(pass); cb.bind_pipeline(sc.pipeline); cb.bind_vertex_buffer(sc.vertices); cb.draw(3, 0, 2); cb.end_render_pass(); return;
      case 5: cb.begin_render_pass(pass); cb.bind_pipeline(sc.pipeline); cb.draw(3, 0); cb.end_render_pass(); return;   // no vertex buffer
      case 6: pass.depth = sc.color; cb.begin_render_pass(pass); cb.end_render_pass(); return;                          // colour image as depth
      case 7: cb.begin_render_pass(pass); cb.begin_render_pass(pass); return;
      case 8: cb.dispatch(1, 1, 1); return;
      default: return;
    }
  };
  const GdFailure want[] = {GdFailure::BadDraw, GdFailure::BadPass, GdFailure::BadPass, GdFailure::BadDraw, GdFailure::Unsupported,
                            GdFailure::BadDraw, GdFailure::BadPass, GdFailure::BadPass, GdFailure::Unsupported};
  for (int i = 0; i < 9; ++i) {
    const Ctx c{&s, i};
    const bool ok = run(rig, record, &c);
    CHECK(!ok);
    if (dev.failure() != want[i]) printf("case %d: %s\n", i, gd_failure_name(dev.failure()));
    CHECK(dev.failure() == want[i]);
  }
  // Images of different sizes in one pass.
  Scene mixed = s;
  mixed.depth = make_image(dev, 32, 32, graphics::Format::D32Float, graphics::kImageDepthAttachment);
  const PassContext m{&mixed, 1, true};
  CHECK(!run(rig, record_scene, &m) && dev.failure() == GdFailure::BadPass);

  // The CP stops: the job does not finish (the GPU is recovered).
  rig.gpu.consume = false;
  const PassContext p{&s, 1, true};
  CHECK(!run(rig, record_scene, &p));
  CHECK(dev.failure() == GdFailure::JobFailed || dev.failure() == GdFailure::SubmitRefused);
  rig.gpu.consume = true;
}

void test_out_of_memory(DmaArena& arena) {
  // Each allocation of initialize() failing in turn: false, nothing kept, and a later try works.
  for (uint32_t n = 0; n < 8; ++n) {
    Rig rig(arena, kA200);
    const uint64_t device = arena.live_device_allocations();
    arena.fail_after(n, true);
    const bool ok = rig.dev().initialize();
    arena.fail_after(0xFFFFFFFFu, true);
    if (!ok) {
      CHECK(!rig.dev().ready() && arena.live_device_allocations() == device);
      CHECK(rig.dev().initialize());
    }
  }
  Rig rig(arena, kA220);
  CHECK(rig.dev().initialize());
  arena.fail_after(0, true);
  CHECK(rig.dev().create_buffer(64, graphics::kBufferVertex) == nullptr);
  CHECK(make_image(rig.dev(), 8, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled) == nullptr);
  arena.fail_after(0xFFFFFFFFu, true);
}

void test_present(DmaArena& arena) {
  Rig rig(arena, kA220);
  AdrenoA2xxGraphicsDevice& dev = rig.dev();
  CHECK(dev.initialize());
  graphics::IImage* shown = make_image(dev, 16, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImagePresent);
  graphics::IImage* hidden = make_image(dev, 16, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
  CHECK(shown && hidden);
  if (!shown) return;
  std::vector<uint32_t> pixels(16 * 8);
  for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xFF102030u + i;
  CHECK(shown->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  CHECK(!dev.present(shown));   // no display yet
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
    uint32_t width() const override { return 16; }
    uint32_t height() const override { return 8; }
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
  dev.set_display(&screen);
  CHECK(dev.present(shown) && screen.presents == 1 && screen.got == pixels);
  CHECK(!dev.present(hidden) && !dev.present(nullptr));
  dev.set_display(nullptr);
}


// --- A20x hardware binning (M1) ---------------------------------------------------------------------------------------------------------------

constexpr uint32_t kDrawIndxBin = 0x34, kSetBinBase = 0x4b, kNop = 0x10;

// The CP_DRAW_INDX_BIN packets that read bin data (not the DMA workaround's dummy draws).
std::vector<std::vector<uint32_t>> bin_draws(const Packets& packets) {
  std::vector<std::vector<uint32_t>> out;
  for (const auto& p : packets)
    if (p.type == 3 && p.opcode == kDrawIndxBin && p.payload.size() >= 4 && p.payload[1] != kA20xDummyInitiator) out.push_back(p.payload);
  return out;
}
// The user draws drawn with CP_DRAW_INDX inside the draw IB (the clears' and resolves' RECTLISTs excluded: primitive 8).
size_t plain_triangle_draws(const Packets& packets) {
  size_t n = 0;
  for (const auto& p : packets) n += p.type == 3 && p.opcode == kDrawIndx && p.payload.size() >= 2 && (p.payload[1] & 0x3F) == 4;
  return n;
}

void test_binning(DmaArena& arena) {
  constexpr uint32_t kWidth = 640, kHeight = 480;
  BinPlan plan;
  PipePlan pipes;
  {
    // The frame plan the device makes for a cleared pass of colour and depth on A200.
    Rig rig(arena, kA200);
    CHECK(plan_bins(0, 0, kWidth, kHeight, 4, 4, true, rig.chip().gmem_bytes, plan) == BinError::None);
    CHECK(plan.tiles() > 2 && plan_pipes(plan, pipes));
  }
  const uint32_t tiles = plan.tiles();

  {
    Rig rig(arena, kA200);
    AdrenoA2xxGraphicsDevice& dev = rig.dev();
    CHECK(dev.initialize());
    CHECK(dev.bin_stream_address() != 0 && dev.bin_stream_address() % 4096 == 0);
    const Scene s = make_scene(rig, kWidth, kHeight);
    CHECK(s.pipeline && s.color && s.depth);
    if (!s.pipeline || !s.color || !s.depth) return;
    rig.gpu.packets.clear();
    const PassContext ctx{&s, 2, true};
    CHECK(run(rig, record_scene, &ctx));
    CHECK_EQ(static_cast<uint32_t>(dev.failure()), 0);
    CHECK_EQ(dev.frames_run(), 1);
    CHECK_EQ(dev.frames_binned(), 1);
    const Packets& pk = rig.gpu.packets;
    // The binning pass once, between VGT_VERTEX_REUSE_BLOCK_CNTL = 0 and = 2.
    CHECK_EQ(calls_to(pk, dev.stream_address() + kGdBinOffset), 1);
    const std::vector<uint32_t> reuse = reg_writes(pk, reg::kVgtVertexReuseBlockCntl);
    CHECK(has(reuse, 0) && has(reuse, 2));
    size_t pass_at = pk.size(), tile_ib_at = pk.size();
    for (size_t i = 0; i < pk.size(); ++i) {
      if (pass_at == pk.size() && pk[i].opcode == kIbPfd && pk[i].payload[0] == dev.stream_address() + kGdBinOffset) pass_at = i;
      if (tile_ib_at == pk.size() && pk[i].opcode == kIbPfd && pk[i].payload[0] == dev.stream_address() + kGdDrawOffset) tile_ib_at = i;
    }
    CHECK(pass_at < tile_ib_at);
    // The stream constants (absolute C3 onward) and the mappings (VS C67 onward), one per pipe.
    const auto streams = constant_writes(pk, ConstantSpace::Alu, 0x0C);
    CHECK(streams.size() == 1 && streams[0].size() == 4 * pipes.pipes());
    if (streams.size() == 1 && streams[0].size() >= 4) {
      CHECK_EQ(streams[0][0], (dev.bin_stream_address() >> 2) | 0x40000000u);
      CHECK_EQ(streams[0][2], 0x4B00D000u);
      CHECK_EQ(streams[0][3], 0x4B000000u | 0x10000u);
    }
    const auto mapping = constant_writes(pk, ConstantSpace::Alu, 0x18C);
    CHECK(mapping.size() == 1 && mapping[0].size() == 8 * pipes.pipes());
    // Each binning draw: C64 = the vertices before it (0, then 3), FACE_KILL, the binning program (GEN_INDEX_VTX, position only).
    const auto c64 = constant_writes(pk, ConstantSpace::Alu, 0x180);
    CHECK(c64.size() == 2 && c64[0][0] == 0 && c64[1][0] == fbits(3.0f));
    CHECK(has(reg_writes(pk, reg::kPaSuScModeCntl), 1u << 30));
    bool bin_cntl = false;
    for (uint32_t v : reg_writes(pk, reg::kSqProgramCntl)) bin_cntl |= reg::kSqProgramCntl_GenIndexVtx.take(v) == 1 && reg::kSqProgramCntl_VsExportMode.take(v) == 0;
    CHECK(bin_cntl);
    // The tile draws read bin data at their stream offsets 0 and 3; none is drawn without it.
    const auto draws = bin_draws(pk);
    CHECK_EQ(draws.size(), size_t{2} * tiles);
    for (size_t i = 0; i < draws.size(); ++i) {
      CHECK((draws[i][1] & (3u << 14)) == (3u << 14));
      CHECK_EQ(draws[i][2], (i % 2) * 3);
      CHECK_EQ(draws[i][3], 3);
    }
    CHECK_EQ(plain_triangle_draws(pk), 2);   // the binning pass's own two draws
    // Per tile: its code and its pipe's stream.
    const std::vector<uint32_t> codes = reg_writes(pk, reg::kVgtCurrentBinIdMin);
    CHECK(has(codes, 0) && has(codes, (1u << 3) | 1u));
    size_t bases = 0;
    for (const auto& p : pk) {
      if (p.type != 3 || p.opcode != kSetBinBase || p.payload.empty() || p.payload[0] == 0) continue;
      ++bases;
      const uint32_t offset = p.payload[0] - dev.bin_stream_address();
      CHECK(p.payload[0] >= dev.bin_stream_address() && offset % kGdBinStreamBytes == 0 && offset / kGdBinStreamBytes < pipes.pipes());
    }
    CHECK_EQ(bases, tiles);
    CHECK_EQ(rig.gpu.bin_draw_faults, 0);

    // The same pass in a frame of one tile does not bin.
    const Scene small = make_scene(rig, 64, 32);
    rig.gpu.packets.clear();
    const PassContext one{&small, 2, true};
    CHECK(run(rig, record_scene, &one));
    CHECK_EQ(dev.frames_binned(), 1);
    CHECK(bin_draws(rig.gpu.packets).empty());
    CHECK_EQ(calls_to(rig.gpu.packets, dev.stream_address() + kGdBinOffset), 0);
  }

  // Binning off: plain CP_DRAW_INDX, no binning pass.
  {
    GdLimits limits;
    limits.binning = false;
    Rig rig(arena, kA200, limits);
    AdrenoA2xxGraphicsDevice& dev = rig.dev();
    CHECK(dev.initialize());
    CHECK_EQ(dev.bin_stream_address(), 0);
    const Scene s = make_scene(rig, kWidth, kHeight);
    rig.gpu.packets.clear();
    const PassContext ctx{&s, 2, true};
    CHECK(run(rig, record_scene, &ctx));
    CHECK_EQ(dev.frames_binned(), 0);
    CHECK(bin_draws(rig.gpu.packets).empty());
    CHECK_EQ(plain_triangle_draws(rig.gpu.packets), size_t{2} * tiles);
    CHECK(!has(reg_writes(rig.gpu.packets, reg::kVgtVertexReuseBlockCntl), 0));
  }

  // A binning IB too small for one entry: the frame does not bin, and its CP_DRAW_INDX_BIN packets are rewritten into NOP + CP_DRAW_INDX.
  {
    GdLimits limits;
    limits.bin_ib_dwords = 40;
    Rig rig(arena, kA200, limits);
    AdrenoA2xxGraphicsDevice& dev = rig.dev();
    CHECK(dev.initialize());
    const Scene s = make_scene(rig, kWidth, kHeight);
    rig.gpu.packets.clear();
    const PassContext ctx{&s, 2, true};
    CHECK(run(rig, record_scene, &ctx));
    CHECK_EQ(static_cast<uint32_t>(dev.failure()), 0);
    CHECK_EQ(dev.frames_binned(), 0);
    CHECK(bin_draws(rig.gpu.packets).empty());
    CHECK_EQ(plain_triangle_draws(rig.gpu.packets), size_t{2} * tiles);
    size_t nops = 0;
    for (const auto& p : rig.gpu.packets) nops += p.type == 3 && p.opcode == kNop && p.payload.size() == 1 && p.payload[0] == 0 && p.in_ib;
    // The first draw was recorded with bin data and rewritten; binning had ended for the frame before the second, drawn plain from the start.
    CHECK_EQ(nops, size_t{tiles});
    CHECK_EQ(calls_to(rig.gpu.packets, dev.stream_address() + kGdBinOffset), 0);
  }

  // Streams of 4 vertices: the first draw (3) is binned, the second no longer fits and is drawn without bin data in the binned frame.
  {
    GdLimits limits;
    limits.bin_vertices = 4;
    Rig rig(arena, kA200, limits);
    AdrenoA2xxGraphicsDevice& dev = rig.dev();
    CHECK(dev.initialize());
    const Scene s = make_scene(rig, kWidth, kHeight);
    rig.gpu.packets.clear();
    const PassContext ctx{&s, 2, true};
    CHECK(run(rig, record_scene, &ctx));
    CHECK_EQ(dev.frames_binned(), 1);
    CHECK_EQ(bin_draws(rig.gpu.packets).size(), size_t{tiles});
    CHECK_EQ(plain_triangle_draws(rig.gpu.packets), size_t{tiles} + 1);   // the plain draw per tile, and the binning pass's one draw
    CHECK_EQ(constant_writes(rig.gpu.packets, ConstantSpace::Alu, 0x180).size(), 1);
  }

  // A vertex shader whose constant rows reach the pipe constants has no binning variant: the frame does not bin.
  {
    Rig rig(arena, kA200);
    AdrenoA2xxGraphicsDevice& dev = rig.dev();
    CHECK(dev.initialize());
    Scene s = make_scene(rig, kWidth, kHeight);
    graphics::IShaderModule* wide = module(dev, graphics::ShaderStage::Vertex,
                                           "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..63]\n"
                                           "0: ADD OUT[0], IN[0], CONST[63]\n1: MOV OUT[1], IN[1]\n2: END\n");
    CHECK(wide != nullptr);
    s.pipeline = dev.create_graphics_pipeline(pipeline_desc(wide, s.ps));
    CHECK(s.pipeline != nullptr);
    rig.gpu.packets.clear();
    const PassContext ctx{&s, 2, true};
    CHECK(run(rig, record_scene, &ctx));
    CHECK_EQ(static_cast<uint32_t>(dev.failure()), 0);
    CHECK_EQ(dev.frames_binned(), 0);
    CHECK(bin_draws(rig.gpu.packets).empty());
  }

  // A220 never bins (Mesa renders A22x without it; its binning registers are not described).
  {
    Rig rig(arena, kA220);
    AdrenoA2xxGraphicsDevice& dev = rig.dev();
    CHECK(dev.initialize());
    CHECK_EQ(dev.bin_stream_address(), 0);
    const Scene s = make_scene(rig, kWidth, kHeight);
    rig.gpu.packets.clear();
    const PassContext ctx{&s, 2, true};
    CHECK(run(rig, record_scene, &ctx));
    CHECK_EQ(dev.frames_binned(), 0);
    CHECK(bin_draws(rig.gpu.packets).empty());
  }

  // Many draws in a binned pass: frames split by the draw IB each bin on their own (C64 starts at 0 again in each).
  {
    GdLimits limits;
    limits.draw_ib_dwords = 1200;
    Rig rig(arena, kA200, limits);
    AdrenoA2xxGraphicsDevice& dev = rig.dev();
    CHECK(dev.initialize());
    const Scene s = make_scene(rig, kWidth, kHeight);
    rig.gpu.packets.clear();
    const PassContext many{&s, 40, true};
    CHECK(run(rig, record_scene, &many));
    CHECK_EQ(static_cast<uint32_t>(dev.failure()), 0);
    CHECK(dev.frames_run() >= 2);
    CHECK_EQ(dev.frames_binned(), dev.frames_run());
    size_t zero_offsets = 0;
    for (const auto& v : constant_writes(rig.gpu.packets, ConstantSpace::Alu, 0x180)) zero_offsets += v[0] == 0;
    CHECK_EQ(zero_offsets, dev.frames_run());
    CHECK_EQ(bin_draws(rig.gpu.packets).size(), size_t{40} * tiles);
  }
}
}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_info_and_resources(arena);
  test_pipelines(arena);
  test_cleared_pass(arena, kA220, 64, 32);
  test_cleared_pass(arena, kA200, 64, 32);
  test_cleared_pass(arena, kA220, 640, 480);
  test_cleared_pass(arena, kA200, 640, 480);
  test_param_input(arena, kA220);
  test_param_input(arena, kA200);
  test_indexed_and_states(arena);
  test_textures_and_depth_only(arena);
  test_frames_and_jobs(arena);
  test_small_limits(arena);
  test_binning(arena);
  test_failures(arena);
  test_out_of_memory(arena);
  test_present(arena);
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoA2xxGraphicsDeviceTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxGraphicsDeviceTest: all checks passed\n");
  return 0;
}
