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

// The VMware SVGA graphics device (VmwSvgaGraphicsDevice, VmwSvgaRender) over the device model: the pre-DX render command encodings and their
// refusals, the float-bit helpers, the state translations; then the whole device as the instance offers it on the three configurations - SVGA II
// with a legacy context and screen objects, SVGA II with the legacy display unit (PRESENT), SVGA3 with a guest-backed context and screen targets -:
// images, buffers, shaders and pipelines, a recorded frame replayed (render targets, clears that the model executes, render and texture states,
// constants, DRAW_PRIMITIVES with its declarations and ranges), pixels written and read back, mipmaps, present on each back end, suspend and resume
// with the contents carried across, the refusals of what DeviceInfo leaves out, and every allocation of the paths failing in turn.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <optional>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRender.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
namespace g = graphics;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const uint32_t kVs20[] = {0xFFFE0200, 0x0200001F, 0x80000000, 0x900F0000, 0x02000001, 0xC00F0000, 0x90E40000, 0x0000FFFF};
const uint32_t kPs20[] = {0xFFFF0200, 0x02000001, 0x800F0800, 0xA0E40000, 0x0000FFFF};

struct ModelWindows final : IVmwSvgaWindows {
  explicit ModelWindows(FakeVmwSvgaDevice& d) : device(d) {}
  IVmwSvgaFifoMemory* map_fifo(uint32_t bytes) override { return bytes > device.length_fifo() ? nullptr : &device.fifo(); }
  ByteView map_vram(uint32_t bytes) override { return bytes > device.vram.size() ? ByteView() : ByteView(device.vram.data(), bytes); }
  FakeVmwSvgaDevice& device;
};

// The arena, failing the allocation numbered `fail_at` (counted from 1 after arm()) and every one after it while `sticky`.
struct FailingAllocator final : allocators::IAllocator {
  explicit FailingAllocator(drivertest::DmaArena& a) : arena(a) {}
  void* allocate(uint64_t size) override { return pass() ? arena.allocate(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return pass() ? arena.allocate_aligned(size, alignment) : nullptr; }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return pass() ? arena.allocate_dma(size, alignment) : nullptr; }
  void* allocate_device(uint64_t size, uint64_t alignment) override { return pass() ? arena.allocate_device(size, alignment) : nullptr; }
  void deallocate(void* pointer) override { arena.deallocate(pointer); }
  void arm(uint32_t n) {
    calls = 0;
    fail_at = n;
  }
  void disarm() { fail_at = 0; }
  bool pass() {
    const uint32_t n = ++calls;
    return fail_at == 0 || n != fail_at;
  }
  drivertest::DmaArena& arena;
  std::atomic<uint32_t> calls{0};
  std::atomic<uint32_t> fail_at{0};
};

struct Rig {
  explicit Rig(const DeviceConfig& c) : device(c), windows(device) {
    device.arena = &arena;
    device.cb_mob_supported = true;
    config.personality = c.personality;
    config.registers = &device;
    config.windows = &windows;
    config.allocator = &failing;
    config.time = &time;
    config.os_version = 0x01020003;
    config.lines = &lines;
    config.messages = &target;
    device.interrupt_line = [this] { (void)lines.raise(svga->irq().line()); };
    svga.emplace(config);
  }
  ~Rig() {
    device.interrupt_line = nullptr;
    svga.reset();
  }
  bool no_errors() const {
    for (const auto& e : device.object_errors) printf("  model: %s\n", e.c_str());
    return device.object_errors.empty() && !device.command_error;
  }
  drivertest::DmaArena arena;
  FailingAllocator failing{arena};
  FakeVmwSvgaDevice device;
  ModelWindows windows;
  drivertest::FakeDriverTime time;
  drivertest::FakeInterruptLines lines;
  RigMessageTarget target;
  VmwSvgaDeviceConfig config;
  std::optional<VmwSvgaDevice> svga;
};

DeviceConfig legacy_unit_config() {
  DeviceConfig c;   // SVGA II with 3D and GMRs but no screen objects: the legacy display unit
  c.capabilities &= ~reg::kCapScreenObject2;
  return c;
}

std::vector<uint32_t> words_of(const VmwSvgaCommandWriter& w) {
  std::vector<uint32_t> out(w.size() / 4);
  memcpy(out.data(), w.written().data(), w.size());
  return out;
}

// ---- encodings ----

void test_writers() {
  uint8_t buffer[8192];
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    const RenderState rs[2] = {{def::kRsZenable, 1}, {def::kRsBlendcolor, 0x80FF0000u}};
    CHECK(write_set_render_states(w, 7, ArrayView<const RenderState>(rs, 2)));
    CHECK(words_of(w) == std::vector<uint32_t>({cmd::k3dSetrenderstate, 20, 7, def::kRsZenable, 1, def::kRsBlendcolor, 0x80FF0000u}));
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    const RenderState bad[1] = {{def::kRsMax, 0}};
    CHECK(!write_set_render_states(w, 7, ArrayView<const RenderState>(bad, 1)));
    CHECK(!write_set_render_states(w, 7, {}));
    const TextureState ts[1] = {{1, def::kTsBindTexture, 9}};
    CHECK(write_set_texture_states(w, 7, ArrayView<const TextureState>(ts, 1)));
    const TextureState bad_stage[1] = {{reg::kNumTextureUnits, def::kTsBindTexture, 9}};
    CHECK(!write_set_texture_states(w, 7, ArrayView<const TextureState>(bad_stage, 1)));
    CHECK(words_of(w) == std::vector<uint32_t>({cmd::k3dSettexturestate, 16, 7, 1, def::kTsBindTexture, 9}));
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(write_set_render_target(w, 3, def::kRtColor0, 11, 0, 2));
    CHECK(!write_set_render_target(w, 3, def::kRtMax, 11, 0, 0));
    CHECK(write_set_viewport(w, 3, RenderRect{1, 2, 3, 4}) && write_set_scissor_rect(w, 3, RenderRect{5, 6, 7, 8}));
    CHECK(write_set_zrange(w, 3, 0, kFloatOne));
    CHECK(words_of(w) == std::vector<uint32_t>({cmd::k3dSetrendertarget, 20, 3, def::kRtColor0, 11, 0, 2, cmd::k3dSetviewport, 20, 3, 1, 2, 3, 4,
                                                cmd::k3dSetscissorrect, 20, 3, 5, 6, 7, 8, cmd::k3dSetzrange, 12, 3, 0, kFloatOne}));
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    const RenderRect r[2] = {{0, 0, 4, 4}, {8, 8, 2, 2}};
    CHECK(write_clear(w, 1, def::kClearColor | def::kClearDepth, 0xFF00FF00u, kFloatOne, 0, ArrayView<const RenderRect>(r, 2)));
    CHECK(words_of(w) == std::vector<uint32_t>({cmd::k3dClear, 52, 1, 3, 0xFF00FF00u, kFloatOne, 0, 0, 0, 4, 4, 8, 8, 2, 2}));
    CHECK(!write_clear(w, 1, 0, 0, 0, 0, ArrayView<const RenderRect>(r, 1)));     // no flag
    CHECK(!write_clear(w, 1, 8, 0, 0, 0, ArrayView<const RenderRect>(r, 1)));     // unknown flag
    CHECK(!write_clear(w, 1, def::kClearColor, 0, 0, 0, {}));                    // no rectangle
    const CopyRect cr[1] = {{1, 2, 3, 4, 5, 6}};
    VmwSvgaCommandWriter p(ByteView(buffer, sizeof(buffer)));
    CHECK(write_present(p, 42, ArrayView<const CopyRect>(cr, 1)) && !write_present(p, 42, {}));
    CHECK(words_of(p) == std::vector<uint32_t>({cmd::k3dPresent, 28, 42, 1, 2, 3, 4, 5, 6}));
  }
  {
    // DRAW_PRIMITIVES: the declarations, then the ranges; every rule of 11.2.
    VertexDecl d;
    d.type = def::kDecltypeFloat3, d.usage = def::kDeclusagePosition, d.sid = 5, d.offset = 16, d.stride = 12;
    PrimitiveRange r;
    r.prim_type = def::kPrimitiveTrianglelist, r.primitive_count = 2;
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(write_draw_primitives(w, 4, ArrayView<const VertexDecl>(&d, 1), ArrayView<const PrimitiveRange>(&r, 1)));
    CHECK(words_of(w) == std::vector<uint32_t>({cmd::k3dDrawPrimitives, 4 * (3 + 9 + 7), 4, 1, 1, def::kDecltypeFloat3, 0, def::kDeclusagePosition, 0, 5,
                                                16, 12, 0, 0, def::kPrimitiveTrianglelist, 2, def::kInvalidId, 0, 0, 0, 0}));
    PrimitiveRange indexed = r;
    indexed.index_sid = 6, indexed.index_width = 2, indexed.index_stride = 2, indexed.index_bias = -3;
    VmwSvgaCommandWriter w2(ByteView(buffer, sizeof(buffer)));
    CHECK(write_draw_primitives(w2, 4, ArrayView<const VertexDecl>(&d, 1), ArrayView<const PrimitiveRange>(&indexed, 1)));
    CHECK(words_of(w2).back() == uint32_t(-3));
    PrimitiveRange bad = indexed;
    bad.index_width = 3, bad.index_stride = 3;
    CHECK(!write_draw_primitives(w2, 4, ArrayView<const VertexDecl>(&d, 1), ArrayView<const PrimitiveRange>(&bad, 1)));
    bad = indexed;
    bad.index_stride = 4;   // (stride must equal the width)
    CHECK(!write_draw_primitives(w2, 4, ArrayView<const VertexDecl>(&d, 1), ArrayView<const PrimitiveRange>(&bad, 1)));
    bad = r;
    bad.index_width = 2;    // (a non-indexed range carries no index fields)
    CHECK(!write_draw_primitives(w2, 4, ArrayView<const VertexDecl>(&d, 1), ArrayView<const PrimitiveRange>(&bad, 1)));
    bad = r;
    bad.primitive_count = 0;
    CHECK(!write_draw_primitives(w2, 4, ArrayView<const VertexDecl>(&d, 1), ArrayView<const PrimitiveRange>(&bad, 1)));
    bad.primitive_count = 1, bad.prim_type = def::kPrimitivePredxMax + 1;
    CHECK(!write_draw_primitives(w2, 4, ArrayView<const VertexDecl>(&d, 1), ArrayView<const PrimitiveRange>(&bad, 1)));
    CHECK(!write_draw_primitives(w2, 4, {}, ArrayView<const PrimitiveRange>(&r, 1)));
    CHECK(!write_draw_primitives(w2, 4, ArrayView<const VertexDecl>(&d, 1), {}));
    std::vector<VertexDecl> many(reg::kMaxVertexArrays + 1, d);
    CHECK(!write_draw_primitives(w2, 4, ArrayView<const VertexDecl>(many.data(), many.size()), ArrayView<const PrimitiveRange>(&r, 1)));
    CHECK(write_draw_primitives(w2, 4, ArrayView<const VertexDecl>(many.data(), reg::kMaxVertexArrays), ArrayView<const PrimitiveRange>(&r, 1)));
    VertexDecl no_surface = d;
    no_surface.sid = def::kInvalidId;
    CHECK(!write_draw_primitives(w2, 4, ArrayView<const VertexDecl>(&no_surface, 1), ArrayView<const PrimitiveRange>(&r, 1)));
    // A writer too small takes nothing.
    uint8_t tiny[40];
    VmwSvgaCommandWriter small(ByteView(tiny, sizeof(tiny)));
    CHECK(!write_draw_primitives(small, 4, ArrayView<const VertexDecl>(&d, 1), ArrayView<const PrimitiveRange>(&r, 1)));
  }
}

void test_float_bits() {
  CHECK(float_bits_round(float_bits(2.5f), 0, 100) == 3 && float_bits_round(float_bits(2.49f), 0, 100) == 2);
  CHECK(float_bits_round(float_bits(-2.5f), -100, 100) == -3 && float_bits_round(float_bits(-7.0f), 0, 100) == 0);
  CHECK(float_bits_round(float_bits(1e30f), 0, 4096) == 4096 && float_bits_round(0x7FC00000u, 5, 9) == 5);   // (NaN: lo)
  CHECK(float_bits_round(0x7F800000u, 0, 77) == 77 && float_bits_round(0xFF800000u, -5, 77) == -5);          // (infinities)
  CHECK(float_bits_round(float_bits(0.4999f), 0, 10) == 0 && float_bits_round(1, 0, 10) == 0);              // (a denormal)
  CHECK(float_bits_round(float_bits(1280.0f), 0, 4096) == 1280 && float_bits_round(float_bits(0.5f), 0, 9) == 1);
  CHECK(float_bits_truncate(float_bits(2.99f), 0, 10) == 2 && float_bits_truncate(float_bits(12.0f), 0, 10) == 10);
  for (uint32_t i = 0; i <= 255; ++i) {
    const float f = float(i) / 255.0f;
    CHECK(float_bits_unorm8(float_bits(f)) == i);
  }
  CHECK(float_bits_unorm8(float_bits(-0.5f)) == 0 && float_bits_unorm8(float_bits(7.0f)) == 255 && float_bits_unorm8(0x7FC00000u) == 0);
  CHECK(float_bits_unorm8(float_bits(0.5f)) == 128 && float_bits_unorm8(0) == 0 && float_bits_unorm8(0x80000000u) == 0);
  CHECK(argb_of(g::Vec4{1, 0, 0, 1}) == 0xFFFF0000u && argb_of(g::Vec4{0, 1, 0.5f, 0}) == 0x0000FF80u);
  const float rgba[4] = {0, 0, 1, 1};
  CHECK(argb_of_rgba(rgba) == 0xFF0000FFu);
}

void test_translations() {
  CHECK(svga_compare(g::CompareOp::Never) == def::kCmpNever && svga_compare(g::CompareOp::Always) == def::kCmpAlways);
  CHECK(svga_compare(g::CompareOp::LessEqual) == def::kCmpLessequal);
  CHECK(svga_stencil_op(g::StencilOp::Keep) == def::kStencilopKeep && svga_stencil_op(g::StencilOp::DecrementWrap) == def::kStencilopDecr);
  CHECK(svga_stencil_op(g::StencilOp::IncrementClamp) == def::kStencilopIncrsat);
  CHECK(svga_blend_factor(g::BlendFactor::Zero) == def::kBlendopZero && svga_blend_factor(g::BlendFactor::DstColor) == def::kBlendopDestcolor);
  CHECK(svga_blend_factor(g::BlendFactor::DstAlpha) == def::kBlendopDestalpha && svga_blend_factor(g::BlendFactor::SrcAlphaSaturate) == def::kBlendopSrcalphasat);
  CHECK(svga_blend_factor(g::BlendFactor::ConstantColor) == def::kBlendopBlendfactor && svga_blend_factor(g::BlendFactor::InvConstantAlpha) == def::kBlendopInvblendfactoralpha);
  CHECK(svga_blend_factor(g::BlendFactor::Src1Color) == 0);
  CHECK(svga_blend_equation(g::BlendOp::Add) == def::kBlendeqAdd && svga_blend_equation(g::BlendOp::Max) == def::kBlendeqMaximum);
  CHECK(svga_blend_equation(g::BlendOp::ReverseSubtract) == def::kBlendeqRevsubtract);
  CHECK(svga_cull(g::CullMode::None) == def::kFaceNone && svga_cull(g::CullMode::Back) == def::kFaceBack && svga_cull(g::CullMode::Front) == def::kFaceFront);
  CHECK(svga_winding(g::FrontFace::Clockwise) == def::kFrontwindingCw && svga_winding(g::FrontFace::CounterClockwise) == def::kFrontwindingCcw);
  CHECK(svga_address(g::AddressMode::Repeat) == def::kTexAddressWrap && svga_address(g::AddressMode::ClampToEdge) == def::kTexAddressClamp);
  CHECK(svga_address(g::AddressMode::MirrorRepeat) == def::kTexAddressMirror && svga_address(g::AddressMode::ClampToBorder) == def::kTexAddressBorder);
  CHECK(svga_address(g::AddressMode::MirrorOnce) == def::kTexAddressMirroronce);
  CHECK(svga_filter(g::Filter::Linear) == def::kTexFilterLinear && svga_mip_filter(g::MipFilter::None) == def::kTexFilterNone);
  CHECK(svga_decl_type(g::VertexFormat::Float2) == def::kDecltypeFloat2 && svga_decl_type(g::VertexFormat::Unorm8x4) == 0xFFFFFFFFu);
  uint32_t type = 0, count = 0;
  CHECK(svga_primitives(g::PrimitiveTopology::TriangleList, 7, &type, &count) && type == def::kPrimitiveTrianglelist && count == 2);
  CHECK(svga_primitives(g::PrimitiveTopology::LineList, 5, &type, &count) && type == def::kPrimitiveLinelist && count == 2);
  CHECK(svga_primitives(g::PrimitiveTopology::PointList, 5, &type, &count) && type == def::kPrimitivePointlist && count == 5);
  CHECK(!svga_primitives(g::PrimitiveTopology::PatchList, 3, &type, &count));
}

// ---- the device ----

struct Scene {
  g::IImage* color = nullptr;
  g::IImage* depth = nullptr;
  g::IImage* texture = nullptr;
  g::IBuffer* vertices = nullptr;
  g::IBuffer* indices = nullptr;
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* ps = nullptr;
  g::IPipeline* pipeline = nullptr;
  g::ICommandBuffer* commands = nullptr;
};

bool build_scene(g::IGraphicsDevice& dev, Scene& s) {
  g::ImageDesc color;
  color.extent = {64, 32};
  color.usage = g::kImageColorAttachment | g::kImagePresent;
  s.color = dev.create_image(color);
  g::ImageDesc depth;
  depth.extent = {64, 32};
  depth.format = g::Format::D32Float;
  depth.usage = g::kImageDepthAttachment;
  depth.stencil = true;
  s.depth = dev.create_image(depth);
  g::ImageDesc tex;
  tex.extent = {8, 4};
  tex.usage = g::kImageSampled;
  tex.mip_levels = 3;
  s.texture = dev.create_image(tex);
  s.vertices = dev.create_buffer(3 * 20, g::kBufferVertex);
  s.indices = dev.create_buffer(6, g::kBufferIndex);
  g::ShaderModuleDesc vs;
  vs.stage = g::ShaderStage::Vertex;
  vs.d3d9_tokens = kVs20;
  vs.d3d9_token_count = sizeof(kVs20) / 4;
  s.vs = dev.create_shader_module(vs);
  g::ShaderModuleDesc ps;
  ps.stage = g::ShaderStage::Fragment;
  ps.d3d9_tokens = kPs20;
  ps.d3d9_token_count = sizeof(kPs20) / 4;
  s.ps = dev.create_shader_module(ps);
  if (!s.color || !s.depth || !s.texture || !s.vertices || !s.indices || !s.vs || !s.ps) return false;
  g::GraphicsPipelineDesc p;
  p.vertex_shader = s.vs;
  p.fragment_shader = s.ps;
  p.vertex_stride = 20;
  p.attributes[0] = {0, g::VertexFormat::Float3, 0};
  p.attributes[1] = {2, g::VertexFormat::Float2, 12};
  p.attribute_count = 2;
  p.texture_count = 1;
  p.depth_test = true;
  p.depth_write = true;
  p.depth_compare = g::CompareOp::Less;
  p.cull_mode = g::CullMode::None;
  p.blend.custom = true;
  p.blend.enable = true;
  p.blend.src_color = g::BlendFactor::SrcAlpha;
  p.blend.dst_color = g::BlendFactor::InvSrcAlpha;
  p.blend.src_alpha = g::BlendFactor::One;
  p.blend.dst_alpha = g::BlendFactor::Zero;
  p.blend.write_mask = 0x7;
  p.blend.constant[0] = 1.0f;
  p.blend.constant[3] = 1.0f;
  p.stencil.enable = true;
  p.stencil.compare = g::CompareOp::Equal;
  p.stencil.pass_op = g::StencilOp::IncrementClamp;
  p.stencil.reference = 3;
  s.pipeline = dev.create_graphics_pipeline(p);
  s.commands = dev.create_command_buffer();
  if (!s.pipeline || !s.commands) return false;
  // Vertex and index data.
  ByteView v = s.vertices->map();
  for (uint32_t i = 0; i < v.size(); ++i) v[i] = uint8_t(i + 1);
  s.vertices->unmap();
  ByteView ix = s.indices->map();
  const uint8_t idx[6] = {0, 0, 1, 0, 2, 0};
  for (uint32_t i = 0; i < 6; ++i) ix[i] = idx[i];
  s.indices->unmap();
  return true;
}

void record_frame(Scene& s, const g::Vec4& clear) {
  g::ICommandBuffer& c = *s.commands;
  c.begin();
  g::RenderPassBegin pass;
  pass.color = s.color;
  pass.depth = s.depth;
  pass.clear_color_value = clear;
  pass.clear_depth_value = 1.0f;
  pass.clear_stencil_value = 2;
  c.begin_render_pass(pass);
  c.bind_pipeline(s.pipeline);
  c.bind_vertex_buffer(s.vertices, 0);
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Linear;
  sampler.address_u = g::AddressMode::ClampToBorder;
  sampler.border = g::BorderColor::OpaqueWhite;
  sampler.mip_filter = g::MipFilter::Linear;
  sampler.min_lod = 1.0f;
  c.bind_texture(0, s.texture, sampler);
  const float constants[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  c.push_constants(constants, sizeof(constants));
  g::Viewport vp;
  vp.x = 2, vp.y = 1, vp.width = 60.4f, vp.height = 30.6f, vp.min_depth = 0.25f, vp.max_depth = 0.75f;
  c.set_viewport(vp);
  c.set_scissor(g::Rect2D{-4, 2, 40, 100});
  c.draw(3, 0);
  c.bind_index_buffer(s.indices, g::IndexType::Uint16, 0);
  c.draw_indexed(3, 0, 1);
  c.set_primitive_topology(g::PrimitiveTopology::LineList);
  c.draw(2, 1);
  c.end_render_pass();
  (void)c.end();
}

void destroy_scene(g::IGraphicsDevice& dev, Scene& s) {
  dev.destroy_command_buffer(s.commands);
  dev.destroy_pipeline(s.pipeline);
  dev.destroy_shader_module(s.vs);
  dev.destroy_shader_module(s.ps);
  dev.destroy_buffer(s.vertices);
  dev.destroy_buffer(s.indices);
  dev.destroy_image(s.texture);
  dev.destroy_image(s.depth);
  dev.destroy_image(s.color);
  s = Scene{};
}

FakeVmwSvgaDevice::Context3d* the_context(FakeVmwSvgaDevice& d, bool gb) {
  auto& table = gb ? d.gb_contexts : d.legacy_contexts;
  return table.size() == 1 ? &table.begin()->second : nullptr;
}

// One frame on a configuration, checked against the model; then pixels, mipmaps, present and suspend/resume.
void run_device(const DeviceConfig& config, bool gb, DisplayBackend backend) {
  Rig rig(config);
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start() && d.three_d() && d.info().backend == backend);
  VmwSvgaGraphicsDevice* gd = d.graphics_device();
  CHECK(gd != nullptr && gd->guest_backed() == gb && d.graphics_device() == gd);
  if (gd == nullptr) return;
  const g::DeviceInfo info = gd->info();
  CHECK(info.kind == g::DeviceKind::VirtualGpu && info.accelerated && info.limits.stencil && info.blend_constant);
  CHECK(info.features == (g::kFeatureLines | g::kFeatureBlendState | g::kFeatureAddressModes | g::kFeatureMultipleTargets) && info.features2 == 0 && info.features3 == 0);
  CHECK(info.features4 == g::kFeature4ColorTargetGaps && info.limits.color_targets == def::kMaxRtColor);
  FakeVmwSvgaDevice::Context3d* ctx = the_context(rig.device, gb);
  CHECK(ctx != nullptr);
  if (ctx == nullptr) return;
  // c31 = (1, -1, 1, 1) of the vertex shaders.
  const uint32_t c31 = def::kShadertypeVs << 16 | def::kConstTypeFloat << 12 | VmwSvgaGraphicsDevice::kFlipRegister;
  CHECK(ctx->constants.count(c31) && ctx->constants[c31] == std::vector<uint32_t>({kFloatOne, kFloatMinusOne, kFloatOne, kFloatOne}));

  Scene s;
  CHECK(build_scene(*gd, s));
  record_frame(s, g::Vec4{1.0f, 0.0f, 0.0f, 1.0f});
  CHECK(gd->submit(s.commands));
  const uint32_t color_sid = static_cast<VmwSvgaGfxImage*>(s.color)->sid();
  const uint32_t depth_sid = static_cast<VmwSvgaGfxImage*>(s.depth)->sid();
  const uint32_t texture_sid = static_cast<VmwSvgaGfxImage*>(s.texture)->sid();
  // The model ran the clear: every pixel of the target is red.
  CHECK(rig.device.pixel_at(color_sid, 0, 0) == 0xFFFF0000u && rig.device.pixel_at(color_sid, 63, 31) == 0xFFFF0000u);
  CHECK(ctx->clears.size() == 1 && ctx->clears[0][0] == (def::kClearColor | def::kClearDepth | def::kClearStencil) && ctx->clears[0][2] == kFloatOne &&
        ctx->clears[0][3] == 2);
  CHECK(ctx->render_targets[def::kRtColor0][0] == color_sid && ctx->render_targets[def::kRtDepth][0] == depth_sid &&
        ctx->render_targets[def::kRtStencil][0] == depth_sid);
  CHECK(ctx->draws.size() == 3);
  if (ctx->draws.size() == 3) {
    const auto& d0 = ctx->draws[0];
    CHECK(d0.decls.size() == 2 && d0.ranges.size() == 1);
    CHECK(d0.decls[0][0] == def::kDecltypeFloat3 && d0.decls[0][2] == def::kDeclusagePosition && d0.decls[0][5] == 0 && d0.decls[0][6] == 20);
    CHECK(d0.decls[1][0] == def::kDecltypeFloat2 && d0.decls[1][2] == def::kDeclusageTexcoord && d0.decls[1][3] == 0 && d0.decls[1][5] == 12);
    CHECK(d0.ranges[0] == std::vector<uint32_t>({def::kPrimitiveTrianglelist, 1, def::kInvalidId, 0, 0, 0, 0}));
    CHECK(d0.states.at(def::kRsZenable) == 1 && d0.states.at(def::kRsZfunc) == def::kCmpLess && d0.states.at(def::kRsCullmode) == def::kFaceNone);
    CHECK(d0.states.at(def::kRsBlendenable) == 1 && d0.states.at(def::kRsSrcblend) == def::kBlendopSrcalpha &&
          d0.states.at(def::kRsDstblendalpha) == def::kBlendopZero && d0.states.at(def::kRsColorwriteenable) == 7);
    CHECK(d0.states.at(def::kRsBlendcolor) == 0xFFFF0000u && d0.states.at(def::kRsStencilenable) == 1 &&
          d0.states.at(def::kRsStencilfunc) == def::kCmpEqual && d0.states.at(def::kRsStencilpass) == def::kStencilopIncrsat &&
          d0.states.at(def::kRsStencilref) == 3 && d0.states.at(def::kRsScissortestenable) == 1);
    CHECK(d0.textures.at(uint64_t{0} << 32 | def::kTsBindTexture) == texture_sid &&
          d0.textures.at(def::kTsAddressu) == def::kTexAddressBorder && d0.textures.at(def::kTsBordercolor) == 0xFFFFFFFFu &&
          d0.textures.at(def::kTsMipfilter) == def::kTexFilterLinear && d0.textures.at(def::kTsTextureMipmapLevel) == 1);
    const uint32_t vs_c0 = def::kShadertypeVs << 16 | 0, ps_c1 = def::kShadertypePs << 16 | 1;
    CHECK(d0.constants.count(vs_c0) && d0.constants.at(vs_c0)[0] == float_bits(1.0f) && d0.constants.at(ps_c1)[3] == float_bits(8.0f));
    CHECK(d0.selected.at(def::kShadertypeVs) != def::kInvalidId && d0.selected.at(def::kShadertypePs) != def::kInvalidId);
    // Indexed: the index array, its width and the bias.
    const auto& d1 = ctx->draws[1];
    CHECK(d1.ranges[0][2] != def::kInvalidId && d1.ranges[0][4] == 2 && d1.ranges[0][5] == 2 && d1.ranges[0][6] == 1 && d1.decls[0][5] == 0);
    // Lines from vertex 1: the arrays start one vertex in.
    const auto& d2 = ctx->draws[2];
    CHECK(d2.ranges[0][0] == def::kPrimitiveLinelist && d2.ranges[0][1] == 1 && d2.decls[0][5] == 20 && d2.decls[1][5] == 32);
  }
  CHECK(ctx->viewport == std::vector<uint32_t>({2, 1, 60, 31}) && ctx->zrange == std::vector<uint32_t>({float_bits(0.25f), float_bits(0.75f)}));
  CHECK(ctx->scissor == std::vector<uint32_t>({0, 2, 36, 30}));

  // Pixels: written, read back; a rectangle; texture levels and their generation.
  std::vector<uint32_t> pixels(64 * 32), back(64 * 32, 0);
  for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xFF000000u | i * 2654435761u >> 8;
  CHECK(s.color->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  CHECK(s.color->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == pixels);
  CHECK(rig.device.pixel_at(color_sid, 5, 3) == pixels[3 * 64 + 5]);
  const uint32_t patch[6] = {1, 2, 3, 0, 4, 5};   // 2 x 2 at (10, 20), pitch 3
  CHECK(s.color->write_rect(g::Rect2D{10, 20, 2, 2}, ArrayView<const uint32_t>(patch, 6), 3));
  CHECK(!s.color->write_rect(g::Rect2D{63, 20, 2, 2}, ArrayView<const uint32_t>(patch, 6), 3));   // (outside)
  CHECK(!s.color->write_rect(g::Rect2D{10, 20, 2, 2}, ArrayView<const uint32_t>(patch, 4), 3));   // (too short)
  CHECK(s.color->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back[20 * 64 + 10] == 1 && back[21 * 64 + 11] == 4 && back[20 * 64 + 12] == pixels[20 * 64 + 12]);
  CHECK(!s.depth->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));   // (depth: no pixels)
  std::vector<uint32_t> level0(8 * 4, 0xFF204060u);
  level0[0] = 0xFF2040FFu;
  CHECK(s.texture->write_pixels(ArrayView<const uint32_t>(level0.data(), level0.size())) && s.texture->generate_mipmaps());
  std::vector<uint32_t> level1(4 * 2, 0), level2(2 * 1, 0);
  CHECK(s.texture->read_mip_pixels(1, ArrayView<uint32_t>(level1.data(), level1.size())) && level1[1] == 0xFF204060u && level1[0] == 0xFF204088u);
  CHECK(s.texture->read_mip_pixels(2, ArrayView<uint32_t>(level2.data(), level2.size())) && level2[1] == 0xFF204060u);
  CHECK(!s.texture->read_mip_pixels(3, ArrayView<uint32_t>(level2.data(), level2.size())));

  // Present by the back end.
  CHECK(s.color->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  CHECK(gd->present(s.color));
  if (backend == DisplayBackend::ScreenObjects) {
    CHECK(rig.device.screens.count(0) && rig.device.screens[0].image[3 * rig.device.screens[0].width + 5] == (pixels[3 * 64 + 5] & 0xFFFFFF));
    CHECK(!executed_with(rig.device, cmd::k3dBlitSurfaceToScreen).empty());
  } else {
    CHECK(rig.device.targets.count(0) && (rig.device.targets[0].image[3 * rig.device.targets[0].width + 5] & 0xFFFFFF) == (pixels[3 * 64 + 5] & 0xFFFFFF));
  }
  CHECK(!gd->present(s.depth) && !gd->present(s.texture));   // (not presentable)

  // Suspend: the objects are evicted (the device would otherwise refuse), resume brings them and their contents back.
  CHECK(d.suspend() && d.state() == VmwSvgaDevice::State::Suspended && gd->evicted());
  CHECK(!s.color->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));   // (nothing to read from while evicted)
  CHECK(d.graphics_device() == gd);
  CHECK(d.resume() && !gd->evicted() && !gd->lost());
  std::fill(back.begin(), back.end(), 0);
  CHECK(s.color->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == pixels);
  CHECK(s.texture->read_mip_pixels(1, ArrayView<uint32_t>(level1.data(), level1.size())) && level1[1] == 0xFF204060u);
  ByteView v = s.vertices->map();
  CHECK(v.size() == 60 && v[0] == 1 && v[59] == 60);
  ctx = the_context(rig.device, gb);
  CHECK(ctx != nullptr && ctx->constants.count(c31));
  record_frame(s, g::Vec4{0.0f, 0.0f, 1.0f, 1.0f});
  CHECK(gd->submit(s.commands));
  CHECK(rig.device.pixel_at(static_cast<VmwSvgaGfxImage*>(s.color)->sid(), 7, 7) == 0xFF0000FFu);
  CHECK(ctx != nullptr && ctx->draws.size() == 3);

  destroy_scene(*gd, s);
  CHECK(gd->objects() == 0 && gd->handles() == 0);
  CHECK(rig.no_errors());
  d.stop();
  CHECK(gd->lost() && rig.device.legacy_contexts.empty() && rig.device.gb_contexts.empty() && rig.device.host_surfaces.empty());
  CHECK(rig.no_errors());
  // Started again: a new graphics device (the old one held nothing).
  CHECK(d.start() && d.graphics_device() != nullptr && !d.graphics_device()->lost());
  d.stop();
  rig.svga.reset();
  CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
}

// The legacy display unit has no 3D (Svga.md 7.3): no graphics device.
void test_legacy_unit_has_none() {
  Rig rig(legacy_unit_config());
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start() && d.info().backend == DisplayBackend::LegacyUnit && !d.three_d() && d.graphics_device() == nullptr);
  d.stop();
}

// What DeviceInfo leaves out is refused, and a failed call leaves nothing behind.
void test_refusals() {
  Rig rig{DeviceConfig{}};
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start());
  VmwSvgaGraphicsDevice* gd = d.graphics_device();
  CHECK(gd != nullptr);
  if (gd == nullptr) return;
  g::ImageDesc i;
  i.extent = {16, 16};
  i.format = g::Format::R8G8B8A8Unorm;
  CHECK(gd->create_image(i) == nullptr);
  i.format = g::Format::B8G8R8A8Unorm;
  i.extent = {4097, 16};
  CHECK(gd->create_image(i) == nullptr);
  i.extent = {16, 16};
  i.samples = 4;
  CHECK(gd->create_image(i) == nullptr);
  i.samples = 1;
  i.stencil = true;   // (a stencil plane on a colour image)
  CHECK(gd->create_image(i) == nullptr);
  i.stencil = false;
  i.mip_levels = 2;   // (levels on a render target)
  CHECK(gd->create_image(i) == nullptr);
  i.mip_levels = 6;
  i.usage = g::kImageSampled;
  CHECK(gd->create_image(i) == nullptr);   // (more than 16 x 16 has)
  i.mip_levels = 1;
  i.usage = g::kImageStorage;
  CHECK(gd->create_image(i) == nullptr);
  i.usage = g::kImageDepthAttachment | g::kImageSampled;
  i.format = g::Format::D32Float;
  CHECK(gd->create_image(i) == nullptr);   // (no sampled depth)
  CHECK(gd->create_buffer(0, g::kBufferVertex) == nullptr && gd->create_buffer(16, g::kBufferStorage) == nullptr);
  g::ShaderModuleDesc bad;
  bad.stage = g::ShaderStage::Vertex;
  const uint32_t no_end[2] = {0xFFFE0200, 0x02000001};
  bad.d3d9_tokens = no_end;
  bad.d3d9_token_count = 2;
  CHECK(gd->create_shader_module(bad) == nullptr);
  bad.d3d9_tokens = kPs20;   // (a pixel shader as a vertex shader)
  bad.d3d9_token_count = sizeof(kPs20) / 4;
  CHECK(gd->create_shader_module(bad) == nullptr);
  bad.stage = g::ShaderStage::Compute;
  CHECK(gd->create_shader_module(bad) == nullptr);
  CHECK(gd->objects() == 0 && rig.device.host_shaders.empty());

  Scene s;
  CHECK(build_scene(*gd, s));
  g::GraphicsPipelineDesc p;
  p.vertex_shader = s.vs;
  p.fragment_shader = s.ps;
  p.attribute_count = 1;
  p.attributes[0] = {0, g::VertexFormat::Unorm8x4, 0};
  CHECK(gd->create_graphics_pipeline(p) == nullptr);   // (kFeatureVertexFormats)
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  p.attributes[0].per_instance = true;
  CHECK(gd->create_graphics_pipeline(p) == nullptr);   // (kFeatureInstancing)
  p.attributes[0].per_instance = false;
  p.multisample = true;
  CHECK(gd->create_graphics_pipeline(p) == nullptr);
  p.multisample = false;
  p.blend.custom = true;
  p.blend.enable = true;
  p.blend.src_color = g::BlendFactor::Src1Alpha;
  CHECK(gd->create_graphics_pipeline(p) == nullptr);   // (dual source)
  p.blend.src_color = g::BlendFactor::One;
  p.fragment_shader = s.vs;
  CHECK(gd->create_graphics_pipeline(p) == nullptr);   // (stages swapped)
  p.fragment_shader = s.ps;
  p.color_target_count = def::kMaxRtColor + 1;
  CHECK(gd->create_graphics_pipeline(p) == nullptr);
  p.color_target_count = 0;
  CHECK(gd->create_graphics_pipeline(p) == nullptr);
  p.color_target_count = 1;
  g::IPipeline* plain = gd->create_graphics_pipeline(p);
  CHECK(plain != nullptr);

  // Recordings the device cannot run.
  g::ICommandBuffer& c = *s.commands;
  auto submit_fails = [&](auto&& record) {
    c.begin();
    record();
    (void)c.end();
    const size_t before = rig.device.legacy_contexts.begin()->second.draws.size();
    const bool ok = gd->submit(&c);
    return !ok && gd->last_submit_failure() != 0 && rig.device.legacy_contexts.begin()->second.draws.size() == before;
  };
  g::RenderPassBegin pass;
  pass.color = s.color;
  CHECK(submit_fails([&] { c.begin_render_pass(pass); }));   // (a pass left open)
  CHECK(submit_fails([&] {
    c.begin_render_pass(pass);
    c.bind_vertex_buffer(s.vertices);
    c.draw(3);   // (no pipeline)
    c.end_render_pass();
  }));
  CHECK(submit_fails([&] {
    c.begin_render_pass(pass);
    c.bind_pipeline(plain);
    c.bind_vertex_buffer(s.vertices);
    c.draw(3, 0, 2);   // (instances)
    c.end_render_pass();
  }));
  CHECK(submit_fails([&] {
    c.begin_render_pass(pass);
    c.set_primitive_topology(g::PrimitiveTopology::PatchList);
    c.end_render_pass();
  }));
  CHECK(submit_fails([&] {
    c.begin_render_pass(pass);
    c.bind_pipeline(s.pipeline);   // (stencil test on a pass without a stencil plane)
    c.end_render_pass();
  }));
  CHECK(submit_fails([&] {
    c.begin_render_pass(pass);
    c.bind_pipeline(s.pipeline);
    c.bind_texture(0, s.color, g::SamplerDesc{});   // (not sampled)
    c.end_render_pass();
  }));
  g::RenderPassBegin depth_as_color;
  depth_as_color.color = s.depth;
  CHECK(submit_fails([&] {
    c.begin_render_pass(depth_as_color);
    c.end_render_pass();
  }));
  CHECK(submit_fails([&] {
    c.begin_render_pass(pass);
    c.begin_occlusion_query(0);   // (kFeatureOcclusionQueries)
    c.end_occlusion_query();
    c.end_render_pass();
  }));
  CHECK(!gd->submit(nullptr));
  // A pipeline that samples a texture needs it bound.
  CHECK(submit_fails([&] {
    g::RenderPassBegin with_depth = pass;
    with_depth.depth = s.depth;
    c.begin_render_pass(with_depth);
    c.bind_pipeline(s.pipeline);
    c.bind_vertex_buffer(s.vertices);
    c.draw(3);
    c.end_render_pass();
  }));
  // Too few vertices for a triangle draws nothing and is no error.
  c.begin();
  c.begin_render_pass(pass);
  c.bind_pipeline(plain);
  c.bind_vertex_buffer(s.vertices);
  c.draw(2);
  c.end_render_pass();
  (void)c.end();
  CHECK(gd->submit(&c) && rig.device.legacy_contexts.begin()->second.draws.empty());
  gd->destroy_pipeline(plain);
  destroy_scene(*gd, s);
  CHECK(rig.no_errors());
  // A lost device refuses everything; its objects can still be destroyed.
  Scene t;
  CHECK(build_scene(*gd, t));
  d.stop();
  CHECK(gd->lost() && !gd->submit(t.commands) && !gd->present(t.color) && gd->create_buffer(16, g::kBufferVertex) == nullptr);
  CHECK(d.graphics_device() == gd);   // (stopped: the lost device stays until it is let go)
  destroy_scene(*gd, t);
  CHECK(gd->handles() == 0);
  CHECK(rig.no_errors());
}

// Colour target gaps (kFeature4ColorTargetGaps): a leading gap and an interior gap keep the target positions (invalid render targets),
// clear every bound colour target, and draw into them; a depth-only pass has no colour targets at all.
void test_color_target_gaps() {
  Rig rig{DeviceConfig{}};
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start());
  VmwSvgaGraphicsDevice* gd = d.graphics_device();
  CHECK(gd != nullptr);
  if (gd == nullptr) return;
  const g::DeviceInfo info = gd->info();
  CHECK((info.features & g::kFeatureMultipleTargets) != 0 && (info.features4 & g::kFeature4ColorTargetGaps) != 0 && info.limits.color_targets == def::kMaxRtColor);
  g::ImageDesc cd;
  cd.extent = {64, 32};
  cd.usage = g::kImageColorAttachment;
  g::IImage* a = gd->create_image(cd);
  g::IImage* b = gd->create_image(cd);
  g::ImageDesc dd;
  dd.extent = {64, 32};
  dd.format = g::Format::D32Float;
  dd.usage = g::kImageDepthAttachment;
  g::IImage* depth = gd->create_image(dd);
  g::IBuffer* vb = gd->create_buffer(3 * 12, g::kBufferVertex);
  if (vb) {
    ByteView v = vb->map();
    const float tri[9] = {-1, -1, 0.5f, 3, -1, 0.5f, -1, 3, 0.5f};
    memcpy(v.data(), tri, sizeof tri);
    vb->unmap();
  }
  g::ShaderModuleDesc vsd, psd;
  vsd.stage = g::ShaderStage::Vertex, vsd.d3d9_tokens = kVs20, vsd.d3d9_token_count = sizeof(kVs20) / 4;
  psd.stage = g::ShaderStage::Fragment, psd.d3d9_tokens = kPs20, psd.d3d9_token_count = sizeof(kPs20) / 4;
  g::IShaderModule* vs = gd->create_shader_module(vsd);
  g::IShaderModule* ps = gd->create_shader_module(psd);
  g::GraphicsPipelineDesc pd;
  pd.vertex_shader = vs, pd.fragment_shader = ps, pd.vertex_stride = 12, pd.attribute_count = 1;
  pd.attributes[0] = {0, g::VertexFormat::Float3, 0};
  pd.cull_mode = g::CullMode::None;
  pd.color_target_count = 4;
  g::IPipeline* pipe = vs && ps ? gd->create_graphics_pipeline(pd) : nullptr;
  g::ICommandBuffer* cb = gd->create_command_buffer();
  CHECK(a && b && depth && vb && vs && ps && pipe && cb);
  if (a && b && depth && vb && vs && ps && pipe && cb) {
    const uint32_t a_sid = static_cast<VmwSvgaGfxImage*>(a)->sid(), b_sid = static_cast<VmwSvgaGfxImage*>(b)->sid(), d_sid = static_cast<VmwSvgaGfxImage*>(depth)->sid();
    cb->begin();
    g::RenderPassBegin pass;
    pass.color = nullptr;                 // target 0: a gap
    pass.extra_colors[0] = a;             // target 1
    pass.extra_colors[1] = nullptr;       // target 2: a gap
    pass.extra_colors[2] = b;             // target 3
    pass.color_target_count = 4;
    pass.depth = depth;
    pass.clear_color_value = {1, 0, 0, 1};
    pass.clear_depth_value = 1.0f;
    pass.clear_stencil_value = 0;
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipe);
    cb->bind_vertex_buffer(vb, 0);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(cb->end() && gd->submit(cb));
    FakeVmwSvgaDevice::Context3d* ctx = the_context(rig.device, false);
    CHECK(ctx != nullptr);
    if (ctx != nullptr) {
      CHECK(ctx->render_targets[def::kRtColor0][0] == def::kInvalidId && ctx->render_targets[def::kRtColor1][0] == a_sid &&
            ctx->render_targets[def::kRtColor2][0] == def::kInvalidId && ctx->render_targets[def::kRtColor3][0] == b_sid);
      CHECK(ctx->render_targets[def::kRtColor4][0] == def::kInvalidId && ctx->render_targets[def::kRtDepth][0] == d_sid);
      CHECK(ctx->clears.size() == 1 && (ctx->clears[0][0] & def::kClearColor) != 0);
      CHECK(ctx->draws.size() == 1 && ctx->draws[0].targets == ctx->render_targets);
    }
    // The model cleared every bound colour target: a and b are red.
    CHECK(rig.device.pixel_at(a_sid, 1, 1) == 0xFFFF0000u && rig.device.pixel_at(b_sid, 63, 31) == 0xFFFF0000u);
    // A depth-only pass: no colour target bound, the colour clear is skipped.
    cb->begin();
    g::RenderPassBegin only_depth;
    only_depth.color = nullptr;
    only_depth.depth = depth;
    only_depth.clear_color = true;
    only_depth.clear_depth = true;
    cb->begin_render_pass(only_depth);
    cb->end_render_pass();
    CHECK(cb->end() && gd->submit(cb));
    ctx = the_context(rig.device, false);
    CHECK(ctx != nullptr && ctx->render_targets[def::kRtColor0][0] == def::kInvalidId && ctx->render_targets[def::kRtDepth][0] == d_sid);
    CHECK(ctx != nullptr && ctx->clears.size() == 2 && (ctx->clears[1][0] & def::kClearColor) == 0 && (ctx->clears[1][0] & def::kClearDepth) != 0);
  }
  if (cb) gd->destroy_command_buffer(cb);
  if (pipe) gd->destroy_pipeline(pipe);
  if (ps) gd->destroy_shader_module(ps);
  if (vs) gd->destroy_shader_module(vs);
  if (vb) gd->destroy_buffer(vb);
  if (depth) gd->destroy_image(depth);
  if (b) gd->destroy_image(b);
  if (a) gd->destroy_image(a);
  CHECK(gd->handles() == 0 && rig.no_errors());
  d.stop();
  rig.svga.reset();
  CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
}

// Every allocation of the device's paths failing in turn: the call fails cleanly, and a later one works.
void test_allocation_failures() {
  for (bool gb : {false, true}) {
    Rig rig(gb ? svga3_gb_config() : DeviceConfig{});
    VmwSvgaDevice& d = *rig.svga;
    CHECK(d.start());
    // The graphics device itself (its context and staging area).
    for (uint32_t n = 1; n < 64; ++n) {
      rig.failing.arm(n);
      VmwSvgaGraphicsDevice* gd = d.graphics_device();
      rig.failing.disarm();
      if (gd != nullptr) break;
    }
    VmwSvgaGraphicsDevice* gd = d.graphics_device();
    CHECK(gd != nullptr);
    if (gd == nullptr) return;
    const size_t gb_before = rig.device.gb_surfaces.size(), host_before = rig.device.host_surfaces.size();
    uint32_t completed = 0;
    for (uint32_t n = 1; n < 400 && completed == 0; ++n) {
      Scene s;
      rig.failing.arm(n);
      const bool built = build_scene(*gd, s);
      bool frame = false;
      if (built) {
        record_frame(s, g::Vec4{0, 1, 0, 1});
        frame = gd->submit(s.commands) && gd->present(s.color);
      }
      rig.failing.disarm();
      if (built && frame) completed = n;
      // Whatever was made goes again (the build may have stopped part-way).
      if (s.commands) gd->destroy_command_buffer(s.commands);
      if (s.pipeline) gd->destroy_pipeline(s.pipeline);
      if (s.vs) gd->destroy_shader_module(s.vs);
      if (s.ps) gd->destroy_shader_module(s.ps);
      if (s.vertices) gd->destroy_buffer(s.vertices);
      if (s.indices) gd->destroy_buffer(s.indices);
      if (s.texture) gd->destroy_image(s.texture);
      if (s.depth) gd->destroy_image(s.depth);
      if (s.color) gd->destroy_image(s.color);
      CHECK(gd->handles() == 0);
    }
    CHECK(completed != 0);
    CHECK(rig.device.host_surfaces.size() == host_before && rig.device.gb_surfaces.size() == gb_before);
    // Suspend with an allocation failing: refused or done, never half.
    Scene s;
    CHECK(build_scene(*gd, s));
    for (uint32_t n = 1; n < 64; ++n) {
      rig.failing.arm(n);
      const bool suspended = d.suspend();
      rig.failing.disarm();
      if (suspended || d.state() == VmwSvgaDevice::State::Suspended) {   // (a take-down step that did not finish still suspends)
        CHECK(d.resume());
        break;
      }
      CHECK(d.state() == VmwSvgaDevice::State::Running && !gd->evicted() && !gd->lost());
    }
    CHECK(!gd->lost() && gd->submit(s.commands));   // (an empty recording runs)
    destroy_scene(*gd, s);
    CHECK(rig.no_errors());
    d.stop();
    rig.svga.reset();
    CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
  }
}

// A buffer larger than the legacy staging area moves in pieces; an image taller than one band in several bands.
void test_large_transfers() {
  Rig rig{DeviceConfig{}};
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start());
  VmwSvgaGraphicsDevice* gd = d.graphics_device();
  CHECK(gd != nullptr && !gd->guest_backed());
  if (gd == nullptr) return;
  const uint32_t bytes = VmwSvgaGraphicsDevice::kStagingBytes * 2 + 100;
  g::IBuffer* b = gd->create_buffer(bytes, g::kBufferVertex);
  CHECK(b != nullptr);
  ByteView v = b->map();
  for (uint32_t i = 0; i < bytes; ++i) v[i] = uint8_t(i * 7);
  b->unmap();
  CHECK(b->size() == bytes && rig.device.host_surfaces.size() == 1);
  const uint32_t sid = rig.device.host_surfaces.begin()->first;
  const auto& image = rig.device.host_surfaces[sid].images[0];
  CHECK(image.size() == bytes && image[0] == 0 && image[bytes - 1] == uint8_t((bytes - 1) * 7) && image[70000] == uint8_t(70000 * 7));
  g::ImageDesc tall;
  tall.extent = {1024, 64};   // 256 KiB: four bands
  tall.usage = g::kImageColorAttachment;
  g::IImage* im = gd->create_image(tall);
  CHECK(im != nullptr);
  std::vector<uint32_t> px(1024 * 64), back(1024 * 64);
  for (uint32_t i = 0; i < px.size(); ++i) px[i] = i;
  CHECK(im->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())) && im->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == px);
  gd->destroy_image(im);
  gd->destroy_buffer(b);
  CHECK(rig.device.host_surfaces.empty() && rig.no_errors());
}

}  // namespace

int main() {
  test_writers();
  test_float_bits();
  test_translations();
  run_device(DeviceConfig{}, false, DisplayBackend::ScreenObjects);
  test_legacy_unit_has_none();
  run_device(svga3_gb_config(), true, DisplayBackend::ScreenTargets);
  test_refusals();
  test_color_target_gaps();
  test_allocation_failures();
  test_large_transfers();
  if (g_failed) {
    printf("VmwSvgaGraphicsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvgaGraphicsTest: all passed\n");
  return 0;
}
