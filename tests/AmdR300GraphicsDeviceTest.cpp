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

// The 3D device of R300-R500 (AMD/R300/AmdR300GraphicsDevice) over a fake GPU (FakeAmdR300Gd.hpp): what it offers, the frames it
// sends (every one already passed the command-stream checker of 17.3, or submit() fails), checked against docs/Hardware/AMD/R300.md:
// the colour and depth targets and the texture at the buffers' GPU addresses, the vertex arrays at the vertex buffers', the clear quad,
// VAP_CNTL with the Direct3D clip space, the RS block routing the vertex program's GENERIC[0] to the fragment program's, the vertex
// program run by the PVS model (R300PvsModel) with the push constants and the fragment program by the US model (R300UsModel) on what
// the RS block routed; long draws split into packets, a full stream sent in the middle of a command buffer, odd 16-bit index starts,
// indexed draws with a negative vertex offset, the CPU vertex path of the IGPs (window coordinates, clipping), present(), and every
// refusal. Then the CPU clipper (AmdR300SoftVertex) by itself.
#include <stdint.h>
#include <stdio.h>
#include <math.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Gd.hpp"
#include "FakeAmdR300Pvs.hpp"
#include "FakeAmdR300Stream.hpp"
#include "FakeAmdR300Us.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300SoftVertex.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300State.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Texture.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Vertex.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace g = graphics;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kR300 = 0x4144, kR420 = 0x4A48, kRv515 = 0x7140, kRs690 = 0x791E, kRs480 = 0x5954;

AmdR300Chip chip(uint16_t id) {
  AmdR300Chip c;
  if (!AmdR300Chip::identify(id, BusFacts{}, &c)) CHECK(false);
  return c;
}
bool near(float a, float b, float eps = 1e-4f) { return fabsf(a - b) <= eps; }
uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }

// The device, its fake GPU and a parsed view of what it sent.
struct Rig {
  explicit Rig(uint16_t id, uint32_t stream_dwords = kAmdR300GdStreamDwords, uint64_t upload = kAmdR300GdUploadBytes)
      : gpu(chip(id)), device(arena, gpu, stream_dwords, upload) {
    CHECK(device.initialize());
  }
  DmaArena arena;
  FakeR300GdBackend gpu;
  AmdR300GraphicsDevice device;

  R300Stream last() const { return R300Stream::parse(gpu.ibs.empty() ? std::vector<uint32_t>() : gpu.ibs.back()); }
  uint64_t address(const g::IBuffer* b) const { return device.memory_of(b) ? device.memory_of(b)->gpu_address : 0; }
  uint64_t address(const g::IImage* i) const { return device.memory_of(i) ? device.memory_of(i)->gpu_address : 0; }
  g::IBuffer* buffer(const std::vector<float>& values, uint32_t usage = g::kBufferVertex) {
    g::IBuffer* b = device.create_buffer(values.size() * 4, usage);
    CHECK(b != nullptr);
    if (b) CHECK(b->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(values.data()), values.size() * 4), true));
    return b;
  }
  g::IBuffer* index16(const std::vector<uint16_t>& values) {
    g::IBuffer* b = device.create_buffer(values.size() * 2, g::kBufferIndex);
    CHECK(b != nullptr);
    if (b) CHECK(b->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(values.data()), values.size() * 2), true));
    return b;
  }
  g::IImage* image(uint32_t w, uint32_t h, g::Format format = g::Format::B8G8R8A8Unorm, uint32_t usage = g::kImageColorAttachment | g::kImagePresent,
                   bool stencil = false) {
    g::ImageDesc d;
    d.extent = {w, h};
    d.format = format;
    d.usage = usage;
    d.stencil = stencil;
    return device.create_image(d);
  }
  g::IShaderModule* shader(g::ShaderStage stage, const char* tgsi, g::VertexShaderFn fn = nullptr) {
    g::ShaderModuleDesc d;
    d.stage = stage;
    d.tgsi = tgsi;
    d.vertex_function = fn;
    g::IShaderModule* m = device.create_shader_module(d);
    if (!m) printf("  shader refused: %s\n", device.last_shader_message());
    return m;
  }
};

// The GPU address of array `k` of a 3D_LOAD_VBPNTR packet (11.3: pairs of arrays share a format word).
uint64_t vbpntr_address(const R300StreamItem& item, uint32_t k) {
  const uint32_t base = 1 + (k / 2) * 3;
  return item.params.size() > base + 1 + (k & 1) ? item.params[base + 1 + (k & 1)] : 0;
}
uint32_t vbpntr_stride(const R300StreamItem& item, uint32_t k) {
  const uint32_t fmt = item.params[1 + (k / 2) * 3];
  return (fmt >> ((k & 1) * 16 + 8)) & 0xFF;
}
// Copies: the stream may be a temporary.
std::vector<R300StreamItem> packets(const R300Stream& s, uint32_t opcode) {
  std::vector<R300StreamItem> out;
  for (const R300StreamItem& item : s.items)
    if (!item.is_register && item.opcode == opcode) out.push_back(item);
  return out;
}
// The last value of `reg` written before the last draw packet (the stream ends with the cache flush of 11.1, which resets the scissor).
uint32_t before_last_draw(const R300Stream& s, uint32_t reg) {
  uint32_t value = 0xDEADBEEF, at_draw = 0xDEADBEEF;
  for (const R300StreamItem& item : s.items) {
    if (item.is_register && item.reg == reg) value = item.value;
    if (!item.is_register && (item.opcode == packet::kDrawVbuf2 || item.opcode == packet::kDrawIndx2)) at_draw = value;
  }
  return at_draw;
}
uint32_t draw_count(const R300StreamItem& item) { return item.params.empty() ? 0 : item.params[0] >> 16; }

const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\n"
    "0: MOV OUT[0], IN[0]\n1: ADD OUT[1], IN[1], CONST[1]\n2: END\n";
const char* kFs =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0]\n0: MUL OUT[0], IN[0], CONST[0]\n1: END\n";
const char* kFsTex =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";

g::GraphicsPipelineDesc pipeline_desc(const g::IShaderModule* vs, const g::IShaderModule* fs) {
  g::GraphicsPipelineDesc d;
  d.vertex_shader = vs;
  d.fragment_shader = fs;
  d.vertex_stride = 32;
  d.attribute_count = 2;
  d.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  d.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
  d.varying_count = 1;
  d.cull_mode = g::CullMode::None;
  return d;
}

// Push constants: CONST[0] and CONST[1].
struct Constants {
  float rows[8] = {0.5f, 0.25f, 2.0f, 1.0f, 0.125f, 0.0f, -0.5f, 0.0f};
};

// --------------------------------------------------------------------------------------------------------------- info, resources

void test_info() {
  for (uint16_t id : {kR300, kR420, kRv515, kRs690}) {
    Rig r(id);
    const g::DeviceInfo info = r.device.info();
    CHECK(info.kind == g::DeviceKind::Gpu && info.accelerated && info.blend_constant);
    CHECK(info.features == (g::kFeatureBlendState | g::kFeatureLines | g::kFeatureMultipleTargets | g::kFeatureAddressModes));
    CHECK(info.limits.vertex_attributes == 16 && info.limits.varyings == 8 && info.limits.texture_units == 16);
    CHECK(info.limits.color_targets == 4 && info.limits.vertex_buffers == 8 && info.limits.stencil);
    CHECK(info.max_push_constant_bytes == kAmdR300GdConstantBytes);
    CHECK(r.device.max_image_dimension() == (id == kRv515 ? 4096u : 2048u));
    CHECK(r.device.ready());
  }
}

void test_resources() {
  Rig r(kR300);
  // Images: the two colour orders and depth with stencil; nothing else.
  g::IImage* bgra = r.image(65, 33);
  g::IImage* rgba = r.image(16, 16, g::Format::R8G8B8A8Unorm, g::kImageColorAttachment | g::kImageSampled);
  g::IImage* depth = r.image(65, 33, g::Format::D32Float, g::kImageDepthAttachment, true);
  CHECK(bgra && rgba && depth);
  CHECK(r.device.pitch_of(bgra) >= 65 * 4 && r.address(bgra) % 4096 == 0);
  CHECK(r.image(16, 16, g::Format::R16G16B16A16Float) == nullptr);
  CHECK(r.image(4096, 16) == nullptr);                                                      // beyond the R300's 2048
  CHECK(r.image(16, 16, g::Format::D32Float, g::kImageDepthAttachment | g::kImageSampled) == nullptr);
  g::ImageDesc mip;
  mip.extent = {16, 16};
  mip.usage = g::kImageSampled;
  mip.mip_levels = 2;
  CHECK(r.device.create_image(mip) == nullptr);
  // Pixels round trip in both orders (0xAARRGGBB in and out; R8G8B8A8 stores red first).
  std::vector<uint32_t> px(256);
  for (uint32_t i = 0; i < 256; ++i) px[i] = 0xFF000000u | i * 0x010203u;
  CHECK(rgba->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  std::vector<uint32_t> back(256);
  CHECK(rgba->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == px);
  CHECK(r.gpu.read32(r.address(rgba) + 4) == (0xFF000000u | 0x03u << 16 | 0x02u << 8 | 0x01u));   // memory: R, G, B, A
  // Buffers map onto their GTT memory.
  g::IBuffer* b = r.device.create_buffer(64, g::kBufferVertex);
  CHECK(b && b->map().size() == 64);
  CHECK(r.device.create_buffer(64, g::kBufferStorage) == nullptr);
  const uint8_t bytes[4] = {1, 2, 3, 4};
  CHECK(b->write(8, ConstByteView(bytes, 4), false) && r.gpu.read32(r.address(b) + 8) == 0x04030201u);
  CHECK(!b->write(62, ConstByteView(bytes, 4), false));
  // Shaders: TGSI on chips with a vertex engine; a vertex function on the IGPs.
  CHECK(r.shader(g::ShaderStage::Vertex, kVs) != nullptr);
  CHECK(r.shader(g::ShaderStage::Vertex, nullptr) == nullptr);
  CHECK(r.shader(g::ShaderStage::Compute, kVs) == nullptr);
  CHECK(r.shader(g::ShaderStage::Fragment, "FRAG\nDCL OUT[0], COLOR\n0: BOGUS OUT[0]\n1: END\n") == nullptr);
  const int live = r.gpu.live;
  r.device.destroy_image(bgra);
  r.device.destroy_buffer(b);
  CHECK(r.gpu.live == live - 2 && r.gpu.bad_releases == 0);
  r.device.destroy_image(bgra);   // twice: ignored
  CHECK(r.gpu.bad_releases == 0);
}

void test_pipeline_refusals() {
  Rig r(kR300);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  CHECK(r.device.create_graphics_pipeline(pipeline_desc(vs, fs)) != nullptr);
  auto refused = [&](auto change) {
    g::GraphicsPipelineDesc d = pipeline_desc(vs, fs);
    change(d);
    return r.device.create_graphics_pipeline(d) == nullptr;
  };
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.attributes[1].format = g::VertexFormat::Unorm8x4; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.attributes[1].offset = 18; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.attribute_count = 1; }));               // IN[1] fed by nothing
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.attributes[1].per_instance = true; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.fill_mode = g::FillMode::Wireframe; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.multisample = true; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.depth_bias.constant = 1.0f; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.logic_op_enable = true; }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) {
    d.blend.custom = true;
    d.blend.enable = true;
    d.blend.src_color = g::BlendFactor::Src1Color;
  }));
  CHECK(refused([](g::GraphicsPipelineDesc& d) { d.color_target_count = 5; }));
  CHECK(refused([&](g::GraphicsPipelineDesc& d) { d.fragment_shader = r.shader(g::ShaderStage::Fragment, kFsTex); }));   // texture_count 0
  CHECK(refused([&](g::GraphicsPipelineDesc& d) {
    // GENERIC[1] is not written by the vertex program.
    d.fragment_shader = r.shader(g::ShaderStage::Fragment, "FRAG\nDCL IN[0], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n");
  }));
  CHECK(refused([&](g::GraphicsPipelineDesc& d) {
    d.fragment_shader = r.shader(g::ShaderStage::Fragment, "FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n");
  }));
}

// ---------------------------------------------------------------------------------------------------------------------- a frame

struct Frame {
  g::IImage* color = nullptr;
  g::IImage* depth = nullptr;
  g::IBuffer* vertices = nullptr;
  g::IPipeline* pipeline = nullptr;
  g::ICommandBuffer* commands = nullptr;
};

Frame make_frame(Rig& r, uint32_t w, uint32_t h, const g::GraphicsPipelineDesc& desc, const std::vector<float>& vertices) {
  Frame f;
  f.color = r.image(w, h);
  f.depth = r.image(w, h, g::Format::D32Float, g::kImageDepthAttachment, true);
  f.vertices = r.buffer(vertices);
  f.pipeline = r.device.create_graphics_pipeline(desc);
  f.commands = r.device.create_command_buffer();
  CHECK(f.color && f.depth && f.vertices && f.pipeline && f.commands);
  return f;
}

void begin(const Frame& f, bool depth = true) {
  g::RenderPassBegin pass;
  pass.color = f.color;
  pass.depth = depth ? f.depth : nullptr;
  pass.clear_color_value = g::Vec4{0.25f, 0.5f, 0.75f, 1.0f};
  pass.clear_depth_value = 0.75f;
  pass.clear_stencil_value = 7;
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->bind_pipeline(f.pipeline);
  f.commands->bind_vertex_buffer(f.vertices, 0);
  Constants k;
  f.commands->push_constants(k.rows, sizeof(k.rows));
}

const std::vector<float> kTriangle = {
    -0.5f, -0.5f, 0.25f, 1, 0.1f, 0.2f, 0.3f, 0.4f,   // position, then the colour-ish attribute
    0.5f,  -0.5f, 0.5f,  1, 0.5f, 0.6f, 0.7f, 0.8f,
    0.0f,  0.5f,  0.75f, 1, 0.9f, 1.0f, 0.0f, 0.5f,
};

void test_frame(uint16_t id) {
  Rig r(id);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs);
  desc.depth_test = true;
  desc.depth_write = true;
  Frame f = make_frame(r, 64, 32, desc, kTriangle);
  begin(f);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands));
  if (r.device.failure() != AmdR300GdFailure::None) printf("  failure %s line %u\n", amd_r300_gd_failure_name(r.device.failure()), r.device.last_submit_failure());
  CHECK(r.gpu.ibs.size() == 1 && r.device.batches() == 1 && r.device.submits() == 1);
  const R300Stream s = r.last();
  CHECK(s.ok);
  // Targets at their buffers (the checker linked the relocations, 17.2).
  CHECK(s.last(state_reg::kRb3dColorOffset0) == r.address(f.color));
  CHECK(s.last(state_reg::kZbDepthOffset) == r.address(f.depth));
  CHECK((s.last(state_reg::kRb3dColorPitch0) & 0x3FFE) == r.device.pitch_of(f.color) / 4);
  // The Direct3D clip space of 11.5 on the vertex program.
  CHECK((s.last(state_reg::kVapCntl) & (1u << 22)) != 0);
  // Two draws: the clear quad (6 vertices from the upload area) and the triangle (from the vertex buffer).
  const auto draws = packets(s, packet::kDrawVbuf2);
  const auto arrays = packets(s, packet::kLoadVbpntr);
  CHECK(draws.size() == 2 && arrays.size() == 2);
  if (draws.size() == 2 && arrays.size() == 2) {
    CHECK(draw_count(draws[0]) == 6 && draw_count(draws[1]) == 3);
    const uint64_t quad = vbpntr_address(arrays[0], 0);
    CHECK(near(r.gpu.readf(quad + 8), 0.75f) && near(r.gpu.readf(quad + 12), 1.0f));   // z = the clear depth
    CHECK(near(r.gpu.readf(quad), -1.0f) && near(r.gpu.readf(quad + 2 * 16), 1.0f) && near(r.gpu.readf(quad + 2 * 16 + 4), 1.0f));
    CHECK(vbpntr_address(arrays[1], 0) == r.address(f.vertices) && vbpntr_address(arrays[1], 1) == r.address(f.vertices) + 16);
    CHECK(vbpntr_stride(arrays[1], 0) == 8 && vbpntr_stride(arrays[1], 1) == 8);
  }
  // The vertex program on the PVS model with the pushed constants: OUT[1] = IN[1] + CONST[1].
  R300PvsModel pvs(chip(id).r500_group());
  pvs.apply(s);
  std::vector<R300PvsModel::Vec> in(16);
  for (int k = 0; k < 4; ++k) in[0].v[k] = kTriangle[k], in[1].v[k] = kTriangle[4 + k];
  const std::vector<R300PvsModel::Vec> out = pvs.run(in, 2);
  CHECK(pvs.ok && out.size() == 2);
  Constants c;
  if (out.size() == 2) {
    for (int k = 0; k < 4; ++k) CHECK(near(out[0].v[k], kTriangle[k]) && near(out[1].v[k], kTriangle[4 + k] + c.rows[4 + k]));
  }
  // The RS block: texture-coordinate set 0 written to the fragment program's GENERIC[0] temporary; then the US model on it.
  const bool r500 = chip(id).r500_group();
  const uint32_t inst = s.last(r500 ? vertex_reg::kR500RsInst0 : vertex_reg::kR300RsInst0);
  const bool write = r500 ? (inst >> 4 & 1) : (inst >> 3 & 1);
  const uint32_t temp = r500 ? (inst >> 5) & 0x7F : (inst >> 6) & 0x1F;
  CHECK(write);
  std::vector<R300UsVec> temps(64);
  const float v[4] = {0.5f, 0.25f, 1.0f, 0.75f};
  for (int k = 0; k < 4; ++k) temps[temp].v[k] = v[k];
  const auto no_texture = [](uint32_t, const R300UsVec&, uint32_t) { return R300UsVec{}; };
  if (!r500) {
    R300UsModel us;
    us.apply(s);
    const R300UsModel::Result px = us.run(temps, no_texture);
    CHECK(us.ok);
    for (int k = 0; k < 4; ++k) CHECK(near(px.color[0].v[k], v[k] * c.rows[k], 1e-3f));
  } else {
    R500UsModel us;
    us.apply(s);
    const R500UsModel::Result px = us.run(temps, no_texture);
    CHECK(us.ok);
    for (int k = 0; k < 4; ++k) CHECK(near(px.color[0].v[k], v[k] * c.rows[k], 1e-3f));
  }
  // The viewport: the whole 64 x 32 target, y down (11.5).
  CHECK(s.last(state_reg::kVportXscale) == fb(32.0f) && s.last(state_reg::kVportXscale + 4) == fb(32.0f));
  CHECK(s.last(state_reg::kVportXscale + 8) == fb(16.0f) && s.last(state_reg::kVportXscale + 12) == fb(16.0f));
  // A command buffer can be submitted again.
  CHECK(r.device.submit(f.commands) && r.gpu.ibs.size() == 2);
}

void test_texture() {
  Rig r(kR420);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFsTex);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs);
  desc.texture_count = 1;
  Frame f = make_frame(r, 32, 32, desc, kTriangle);
  g::IImage* tex = r.image(30, 20, g::Format::R8G8B8A8Unorm, g::kImageSampled);
  CHECK(tex != nullptr);
  // Unbound: refused.
  begin(f, false);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::TextureRefused);
  // Bound with a clamp-to-border sampler.
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Linear;
  sampler.address_u = g::AddressMode::ClampToBorder;
  sampler.border = g::BorderColor::OpaqueWhite;
  begin(f, false);
  f.commands->bind_texture(0, tex, sampler);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands));
  const R300Stream s = r.last();
  CHECK((s.last(tex_reg::kOffset) & ~0x1Fu) == r.address(tex));
  CHECK(s.last(tex_reg::kEnable) == 1u && s.last(tex_reg::kBorderColor) == 0xFFFFFFFFu);
  CHECK((s.last(tex_reg::kFilter0) & 7u) == static_cast<uint32_t>(TexWrap::ClampToBorder));
  // A non-power-of-two width reads with the explicit pitch (TX_FORMAT2).
  CHECK((s.last(tex_reg::kFormat0) & tex_reg::kPitchEnable) != 0);
  // Anisotropy is not offered.
  sampler.max_anisotropy = 4;
  begin(f, false);
  f.commands->bind_texture(0, tex, sampler);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::TextureRefused);
  // A target sampled in its own pass is refused.
  g::IImage* both = r.image(32, 32, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImageSampled);
  g::RenderPassBegin pass;
  pass.color = both;
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->bind_pipeline(f.pipeline);
  f.commands->bind_vertex_buffer(f.vertices, 0);
  f.commands->bind_texture(0, both, g::SamplerDesc());
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::TextureRefused);
}

void test_rgba_target_and_blend() {
  Rig r(kR300);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs);
  desc.blend.custom = true;
  desc.blend.enable = true;
  desc.blend.src_color = g::BlendFactor::ConstantColor;
  desc.blend.dst_color = g::BlendFactor::InvSrcAlpha;
  desc.blend.write_mask = 0x1 | 0x8;   // red and alpha
  desc.blend.constant[0] = 1.0f;       // red
  Frame f = make_frame(r, 16, 16, desc, kTriangle);
  g::IImage* rgba = r.image(16, 16, g::Format::R8G8B8A8Unorm);
  g::RenderPassBegin pass;
  pass.color = rgba;
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->bind_pipeline(f.pipeline);
  f.commands->bind_vertex_buffer(f.vertices, 0);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands));
  const R300Stream s = r.last();
  // US_OUT_FMT_0 sources C0..C3 = red, green, blue, alpha (11.13) and the write mask unchanged (bit 0 = C0 = red).
  const uint32_t out_fmt = s.last(0x46A4);
  CHECK(((out_fmt >> 8) & 3) == 1 && ((out_fmt >> 10) & 3) == 2 && ((out_fmt >> 12) & 3) == 3 && ((out_fmt >> 14) & 3) == 0);
  CHECK((s.last(0x4E0C) & 0xF) == 0x9);
  // The blend constant's red goes to the component stored first: the register's blue byte (ARGB8888).
  CHECK(s.last(state_reg::kRb3dBlendColor) == 0x000000FFu);
  // On a B8G8R8A8 target red is C2: mask bits 2 and 3.
  begin(f, false);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands));
  CHECK((r.last().last(0x4E0C) & 0xF) == 0xC && r.last().last(state_reg::kRb3dBlendColor) == 0x00FF0000u);
}

void test_long_and_indexed_draws() {
  Rig r(kR300);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  const uint32_t n = 70002;   // 23334 triangles
  std::vector<float> many(uint64_t{n} * 8, 0.0f);
  Frame f = make_frame(r, 16, 16, pipeline_desc(vs, fs), many);
  begin(f, false);
  f.commands->draw(n, 0);
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands));
  {
    const auto draws = packets(r.last(), packet::kDrawVbuf2);
    const auto arrays = packets(r.last(), packet::kLoadVbpntr);
    CHECK(draws.size() == 3 && arrays.size() == 3);
    if (draws.size() == 3 && arrays.size() == 3) {
      CHECK(draw_count(draws[1]) == 65532 && draw_count(draws[2]) == n - 65532);
      CHECK(vbpntr_address(arrays[2], 0) == r.address(f.vertices) + 65532ull * 32);
    }
  }
  // Past the end of the buffer: refused by the device before the checker sees it.
  begin(f, false);
  f.commands->draw(3, n - 2);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::StateRefused);

  // Indexed: a triangle list from an odd 16-bit position sends its first triangle inline (11.4).
  g::IBuffer* indices = r.index16({0, 1, 2, 2, 1, 0, 1, 2, 0});
  begin(f, false);
  f.commands->bind_index_buffer(indices, g::IndexType::Uint16, 0);
  f.commands->draw_indexed(6, 1, 0);
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands));
  {
    const auto inline_draws = packets(r.last(), packet::kDrawIndx2);
    const auto from_memory = packets(r.last(), packet::kIndxBuffer);
    CHECK(inline_draws.size() == 2 && from_memory.size() == 1);
    if (inline_draws.size() == 2) CHECK(inline_draws[0].params.size() == 3 && inline_draws[0].params[1] == (2u << 16 | 1u));
    // The highest index every array can take: the last whole vertex of the buffer.
    CHECK(r.last().last(state_reg::kVapVfMaxVtxIndx) == n - 1);
  }
  // Lines from an odd position go through a copy in the upload area.
  begin(f, false);
  f.commands->set_primitive_topology(g::PrimitiveTopology::LineList);
  f.commands->bind_index_buffer(indices, g::IndexType::Uint16, 0);
  f.commands->draw_indexed(4, 1, 0);
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands));
  {
    const auto from_memory = packets(r.last(), packet::kIndxBuffer);
    CHECK(from_memory.size() == 1 && from_memory[0].params.size() >= 2 && from_memory[0].params[1] != r.address(indices) + 2);
    if (from_memory.size() == 1 && from_memory[0].params.size() >= 2) {
      const uint64_t copy = from_memory[0].params[1];
      CHECK(r.gpu.read32(copy) == (2u << 16 | 1u) && r.gpu.read32(copy + 4) == (1u << 16 | 2u));
    }
  }
  // A negative vertex offset: the indices are rebased so that no array starts before its buffer.
  begin(f, false);
  f.commands->bind_index_buffer(indices, g::IndexType::Uint16, 0);
  f.commands->draw_indexed(3, 1, -1);   // indices 1 2 2: vertices 0 1 1, rebased by the smallest index
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands));
  {
    const auto arrays = packets(r.last(), packet::kLoadVbpntr);
    CHECK(!arrays.empty() && vbpntr_address(arrays.back(), 0) == r.address(f.vertices));   // smallest index 1, offset -1
  }
  // Indices past the buffer's end: refused.
  begin(f, false);
  f.commands->bind_index_buffer(indices, g::IndexType::Uint16, 0);
  f.commands->draw_indexed(9, 1, 0);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::StateRefused);
}

void test_flush_in_the_middle() {
  Rig r(kRv515, 2 * kAmdR300GdDrawReserve);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  Frame f = make_frame(r, 16, 16, pipeline_desc(vs, fs), kTriangle);
  g::IPipeline* other = r.device.create_graphics_pipeline(pipeline_desc(vs, fs));
  begin(f, true);
  for (int i = 0; i < 400; ++i) {
    f.commands->bind_pipeline(i % 2 ? other : f.pipeline);   // every draw writes the whole state again
    f.commands->draw(3, 0);
  }
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands));
  CHECK(r.gpu.ibs.size() >= 2 && r.device.batches() == r.gpu.ibs.size());
  size_t total = 0;
  for (const std::vector<uint32_t>& ib : r.gpu.ibs) {
    const R300Stream s = R300Stream::parse(ib);
    CHECK(s.ok && ib.size() <= 2 * kAmdR300GdDrawReserve);
    total += packets(s, packet::kDrawVbuf2).size();
    // Each part has its targets again.
    CHECK(s.last(state_reg::kRb3dColorOffset0) == r.address(f.color));
  }
  CHECK(total == 401);   // the clear and 400 draws
}

void test_cpu_vertices() {
  for (uint16_t id : {kRs690, kRs480}) {
    Rig r(id);
    // The IGPs run the vertex function: position from attribute 0, varying 0 from attribute 1 plus CONST[1].
    const g::VertexShaderFn fn = [](const g::Vec4* a, const uint8_t* constants, g::ShaderIo* out) {
      float k[4];
      for (int i = 0; i < 4; ++i) k[i] = __builtin_bit_cast(float, uint32_t{constants[16 + 4 * i]} | uint32_t{constants[17 + 4 * i]} << 8 |
                                                                        uint32_t{constants[18 + 4 * i]} << 16 | uint32_t{constants[19 + 4 * i]} << 24);
      out->position = a[0];
      out->varying[0] = g::Vec4{a[1].x + k[0], a[1].y + k[1], a[1].z + k[2], a[1].w + k[3]};
    };
    CHECK(r.shader(g::ShaderStage::Vertex, kVs) == nullptr);   // no vertex engine: TGSI alone is refused
    g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, nullptr, fn);
    g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
    Frame f = make_frame(r, 64, 32, pipeline_desc(vs, fs), kTriangle);
    begin(f);
    f.commands->draw(3, 0);
    f.commands->end_render_pass();
    CHECK(r.device.submit(f.commands));
    const R300Stream s = r.last();
    CHECK(s.ok && s.last(vertex_reg::kVapCntlStatus) == vap_cntl_status(true, 0));
    const auto draws = packets(s, packet::kDrawVbuf2);
    const auto arrays = packets(s, packet::kLoadVbpntr);
    CHECK(draws.size() == 2 && arrays.size() == 2);
    if (draws.size() == 2 && arrays.size() == 2) {
      CHECK(draw_count(draws[1]) == 3 && (arrays[1].params[0] & 0x1F) == 2);
      const uint64_t v0 = vbpntr_address(arrays[1], 0);
      CHECK(vbpntr_address(arrays[1], 1) == v0 + 16 && vbpntr_stride(arrays[1], 0) == 8);
      // (-0.5, -0.5, 0.25, 1) in a 64 x 32 viewport: (16, 8), depth 0.25, 1/w = 1; varying = attribute + CONST[1].
      CHECK(near(r.gpu.readf(v0), 16) && near(r.gpu.readf(v0 + 4), 8) && near(r.gpu.readf(v0 + 8), 0.25f) && near(r.gpu.readf(v0 + 12), 1));
      Constants c;
      for (int k = 0; k < 4; ++k) CHECK(near(r.gpu.readf(v0 + 16 + 4 * k), kTriangle[4 + k] + c.rows[4 + k]));
      // The clear quad in window coordinates: the target's corners.
      const uint64_t q = vbpntr_address(arrays[0], 0);
      CHECK(near(r.gpu.readf(q), 0) && near(r.gpu.readf(q + 2 * 16), 64) && near(r.gpu.readf(q + 2 * 16 + 4), 32));
    }
    // A triangle crossing the near plane (z < 0) is clipped to a quadrilateral: two triangles.
    std::vector<float> crossing = kTriangle;
    crossing[2] = -0.5f;
    g::IBuffer* cb = r.buffer(crossing);
    begin(f);
    f.commands->bind_vertex_buffer(cb, 0);
    f.commands->draw(3, 0);
    f.commands->end_render_pass();
    CHECK(r.device.submit(f.commands));
    const auto clipped = packets(r.last(), packet::kDrawVbuf2);
    CHECK(clipped.size() == 2 && draw_count(clipped.back()) == 6);
    // Wholly outside: no draw packet beyond the clear.
    std::vector<float> outside = kTriangle;
    for (int v = 0; v < 3; ++v) outside[v * 8] = 3.0f;
    g::IBuffer* ob = r.buffer(outside);
    begin(f);
    f.commands->bind_vertex_buffer(ob, 0);
    f.commands->draw(3, 0);
    f.commands->end_render_pass();
    CHECK(r.device.submit(f.commands) && packets(r.last(), packet::kDrawVbuf2).size() == 1);
    // A vertex outside its buffer is refused, as on the GPU path.
    begin(f);
    f.commands->draw(3, 1);
    f.commands->end_render_pass();
    CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::StateRefused);
    // Many triangles: batches of whole primitives.
    std::vector<float> lots;
    for (int t = 0; t < 30000; ++t) lots.insert(lots.end(), kTriangle.begin(), kTriangle.end());
    g::IBuffer* lb = r.buffer(lots);
    const size_t before = r.gpu.ibs.size();
    begin(f, false);
    f.commands->bind_vertex_buffer(lb, 0);
    f.commands->draw(90000, 0);
    f.commands->end_render_pass();
    CHECK(r.device.submit(f.commands));
    // Every vertex of every part of that submit (the parts after `before`; earlier parts went out when the upload area filled).
    uint64_t all = 0;
    for (size_t i = before; i < r.gpu.ibs.size(); ++i) {
      for (const R300StreamItem& d : packets(R300Stream::parse(r.gpu.ibs[i]), packet::kDrawVbuf2)) {
        all += draw_count(d);
        CHECK(draw_count(d) % 3 == 0 && draw_count(d) <= 65535);
      }
    }
    CHECK(all == 90000 + 6);   // and the clear quad
  }
}

void test_failures_and_present() {
  Rig r(kR300);
  g::IShaderModule* vs = r.shader(g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = r.shader(g::ShaderStage::Fragment, kFs);
  Frame f = make_frame(r, 16, 16, pipeline_desc(vs, fs), kTriangle);
  // A draw outside a pass, without a pipeline, a pass left open, an unsupported command.
  f.commands->begin();
  f.commands->draw(3, 0);
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::BadDraw);
  g::RenderPassBegin pass;
  pass.color = f.color;
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->draw(3, 0);
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::BadDraw);
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::BadPass);
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->end_render_pass();
  f.commands->dispatch(1, 1, 1);
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::Unsupported);
  // Targets of different sizes.
  g::IImage* small = r.image(8, 8);
  pass.extra_colors[0] = small;
  pass.color_target_count = 2;
  f.commands->begin();
  f.commands->begin_render_pass(pass);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::BadPass);
  // Instancing.
  begin(f, false);
  f.commands->draw(3, 0, 2);
  f.commands->end_render_pass();
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::Unsupported);
  // A GPU that stops or fails.
  begin(f, false);
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  r.gpu.execute_ok = false;
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::GpuFailed);
  r.gpu.execute_ok = true;
  r.gpu.run = false;
  CHECK(!r.device.submit(f.commands) && r.device.failure() == AmdR300GdFailure::NotRunning);
  r.gpu.run = true;
  CHECK(r.device.submit(f.commands));
  // An empty scissor draws nothing (only the clear).
  begin(f, false);
  f.commands->set_scissor(g::Rect2D{20, 20, 4, 4});
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands) && packets(r.last(), packet::kDrawVbuf2).size() == 1);
  // A scissor inside the target.
  begin(f, false);
  f.commands->set_scissor(g::Rect2D{2, 3, 5, 6});
  f.commands->draw(3, 0);
  f.commands->end_render_pass();
  CHECK(r.device.submit(f.commands));
  uint32_t tl = 0, br = 0;
  CHECK(encode_scissor(chip(kR300), ScissorRect{2, 3, 7, 9}, &tl, &br));
  CHECK(before_last_draw(r.last(), state_reg::kScScissorsTl) == tl && before_last_draw(r.last(), state_reg::kScScissorsBr) == br);
  // Present: no display, then the display's size.
  CHECK(!r.device.present(f.color) && r.device.failure() == AmdR300GdFailure::NotRunning);
  FakeR300Display display(8, 32);
  r.gpu.display_ = &display;
  std::vector<uint32_t> px(256, 0xFF123456u);
  CHECK(f.color->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  CHECK(r.device.present(f.color) && display.blits == 1 && display.last_w == 8 && display.last_h == 16 && display.pixels[0] == 0xFF123456u);
  CHECK(!r.device.present(f.depth));
  // A device whose memory runs out at the start.
  DmaArena arena;
  FakeR300GdBackend gpu(chip(kR300));
  gpu.fail_allocations = 1;
  AmdR300GraphicsDevice none(arena, gpu);
  CHECK(!none.initialize() && !none.ready() && gpu.live == 0);
  CHECK(none.initialize() && none.ready());
}

// ---------------------------------------------------------------------------------------------------------- the CPU clipper

#if defined(AMD_R300_SOFT_VERTEX)
SoftVertex sv(float x, float y, float z, float w, float a = 0) {
  SoftVertex v;
  v.clip[0] = x, v.clip[1] = y, v.clip[2] = z, v.clip[3] = w;
  v.varying[0][0] = a;
  return v;
}

void test_soft_clip() {
  SoftVertex out[kSoftMaxClipped];
  const SoftVertex inside[3] = {sv(0, 0, 0.5f, 1), sv(0.5f, 0, 0.5f, 1), sv(0, 0.5f, 0.5f, 1)};
  CHECK(soft_clip_triangle(ArrayView<const SoftVertex>(inside, 3), 1, ArrayView<SoftVertex>(out, kSoftMaxClipped)) == 3);
  const SoftVertex gone[3] = {sv(2, 0, 0.5f, 1), sv(3, 0, 0.5f, 1), sv(2, 1, 0.5f, 1)};
  CHECK(soft_clip_triangle(ArrayView<const SoftVertex>(gone, 3), 1, ArrayView<SoftVertex>(out, kSoftMaxClipped)) == 0);
  // One corner past x = w: a quadrilateral, the varying interpolated along the cut edges.
  const SoftVertex cut[3] = {sv(0, 0, 0.5f, 1, 0), sv(2, 0, 0.5f, 1, 1), sv(0, 0.5f, 0.5f, 1, 0)};
  const uint32_t n = soft_clip_triangle(ArrayView<const SoftVertex>(cut, 3), 1, ArrayView<SoftVertex>(out, kSoftMaxClipped));
  CHECK(n == 4);
  bool found = false;
  for (uint32_t i = 0; i < n; ++i) {
    CHECK(out[i].clip[0] <= out[i].clip[3] + 1e-6f);
    found |= near(out[i].clip[0], 1) && near(out[i].clip[1], 0) && near(out[i].varying[0][0], 0.5f);
  }
  CHECK(found);
  // Near plane z = 0 (Direct3D clip space).
  const SoftVertex near_cut[3] = {sv(0, 0, -1, 1), sv(0.5f, 0, 1, 1), sv(0, 0.5f, 1, 1)};
  CHECK(soft_clip_triangle(ArrayView<const SoftVertex>(near_cut, 3), 0, ArrayView<SoftVertex>(out, kSoftMaxClipped)) == 4);
  // Bad arguments.
  CHECK(soft_clip_triangle(ArrayView<const SoftVertex>(inside, 2), 0, ArrayView<SoftVertex>(out, kSoftMaxClipped)) == 0);
  CHECK(soft_clip_triangle(ArrayView<const SoftVertex>(inside, 3), 0, ArrayView<SoftVertex>(out, 3)) == 0);
  CHECK(soft_clip_triangle(ArrayView<const SoftVertex>(inside, 3), 9, ArrayView<SoftVertex>(out, kSoftMaxClipped)) == 0);
  // Lines.
  const SoftVertex line[2] = {sv(-2, 0, 0.5f, 1, 0), sv(0, 0, 0.5f, 1, 1)};
  CHECK(soft_clip_line(ArrayView<const SoftVertex>(line, 2), 1, ArrayView<SoftVertex>(out, 2)));
  CHECK(near(out[0].clip[0], -1) && near(out[0].varying[0][0], 0.5f) && near(out[1].clip[0], 0));
  const SoftVertex far_line[2] = {sv(-2, 0, 0.5f, 1), sv(-3, 0, 0.5f, 1)};
  CHECK(!soft_clip_line(ArrayView<const SoftVertex>(far_line, 2), 0, ArrayView<SoftVertex>(out, 2)));
  CHECK(soft_inside(inside[0]) && !soft_inside(gone[0]));
  // Window coordinates: x / w * scale + offset, z likewise, then 1 / w and the varyings.
  SoftViewport vp;
  vp.scale[0] = 32, vp.scale[1] = 16, vp.scale[2] = 1;
  vp.offset[0] = 32, vp.offset[1] = 16, vp.offset[2] = 0;
  uint32_t words[8];
  CHECK(soft_window_vertex(sv(1, -1, 1, 2, 0.75f), vp, 1, ArrayView<uint32_t>(words, 8)));
  CHECK(words[0] == fb(48) && words[1] == fb(8) && words[2] == fb(0.5f) && words[3] == fb(0.5f) && words[4] == fb(0.75f));
  CHECK(!soft_window_vertex(sv(1, 1, 1, 1), vp, 1, ArrayView<uint32_t>(words, 7)));
  CHECK(!soft_window_vertex(sv(1, 1, 1, 0), vp, 0, ArrayView<uint32_t>(words, 4)));   // w = 0 never reaches the window
}
#endif

}  // namespace

int main() {
  test_info();
  test_resources();
  test_pipeline_refusals();
  for (uint16_t id : {kR300, kR420, kRv515}) test_frame(id);
  test_texture();
  test_rgba_target_and_blend();
  test_long_and_indexed_draws();
  test_flush_in_the_middle();
#if defined(AMD_R300_SOFT_VERTEX)
  test_cpu_vertices();
  test_soft_clip();
#endif
  test_failures_and_present();
  if (g_failed) {
    printf("AmdR300GraphicsDeviceTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR300GraphicsDeviceTest: all passed\n");
  return 0;
}
