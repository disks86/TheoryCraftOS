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

// The unit's IGraphicsDevice (Vc4V3dGraphicsDevice) drawing through the interface onto Vc4V3dDevice and the V3D block model (FakeVc4V3dBoard), with
// no thread (tests/KernelStubs.cpp with src/Kernel/Sync.cpp: completions come from wait()'s polling and the fake clock). Every job the device
// builds passes the job validator of 10.6 inside Vc4V3dDevice::submit; the test then reads the streams it handed over (the binning list, the shader
// records with their buffer indices, the uniform streams, the staging data and the surfaces) and the lists the block ran.
//
// Covers: DeviceInfo; buffers, images (T/LT layouts and mip chains through read/write_pixels) and their refusals; the built-in modules and the
// refusal of TGSI; pipeline refusals; a clear-only pass; a coloured draw with depth (packets of 10.3, the record of 11.2, the uniforms of 11.5,
// the CPU vertex transform); culling and winding; a textured draw with blending (P0/P1 relocated by the validator, the texture's buffer index);
// sampler refusals; indexed draws with 16-bit and 32-bit indices, rebased and expanded; GFXH-515's split; HW-2116's job limit continuing a pass in
// a second job that loads its target; the scissor; lines and points; a hung job; the failures of each command; memory running out at every
// allocation of a submit.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeVc4V3dBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dShaders.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;
using drivertest::FakeVc4V3dBlock;
using drivertest::FakeVc4V3dBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t bits(float f) { return __builtin_bit_cast(uint32_t, f); }
uint32_t le32(ConstByteView v, uint64_t at) { return uint32_t(v[at]) | uint32_t(v[at + 1]) << 8 | uint32_t(v[at + 2]) << 16 | uint32_t(v[at + 3]) << 24; }

struct Packet {
  uint8_t code;
  ConstByteView payload;
};
std::vector<Packet> packets_of(ConstByteView list) {
  std::vector<Packet> out;
  uint64_t at = 0;
  while (at < list.size()) {
    const uint8_t code = list[at];
    const uint8_t length = packet_length(code);
    if (length == 0 || list.size() - at < length) {
      out.push_back({0xff, ConstByteView()});
      break;
    }
    out.push_back({code, list.subview(at + 1, length - 1u)});
    at += length;
  }
  return out;
}
std::vector<uint8_t> codes_of(ConstByteView list) {
  std::vector<uint8_t> out;
  for (const Packet& p : packets_of(list)) out.push_back(p.code);
  return out;
}
uint64_t field(const Packet& p, packet::Field f) {
  bool ok = true;
  const uint64_t v = packet_field_get(p.payload, f, &ok);
  return ok ? v : ~0ull;
}
uint32_t count_code(ConstByteView list, uint8_t code) {
  uint32_t n = 0;
  for (uint8_t c : codes_of(list)) n += c == code;
  return n;
}

bool clean(const FakeVc4V3dBoard& board) {
  const std::vector<std::string> v = board.block.violations();
  for (const std::string& line : v) printf("  violation: %s\n", line.c_str());
  return v.empty();
}

struct ColoredVertex {
  float position[3];
  float color[4];
};
struct TexturedVertex {
  float position[3];
  float uv[2];
};

graphics::ShaderModuleDesc colored_module(graphics::ShaderStage stage) {
  graphics::ShaderModuleDesc d;
  d.stage = stage;
  d.qpu_program = stage == graphics::ShaderStage::Vertex ? graphics::QpuProgram::ColoredVertex : graphics::QpuProgram::ColoredFragment;
  d.tgsi = "(text the device does not read)";
  return d;
}
graphics::ShaderModuleDesc textured_module(graphics::ShaderStage stage) {
  graphics::ShaderModuleDesc d;
  d.stage = stage;
  d.eu_program = stage == graphics::ShaderStage::Vertex ? graphics::EuProgram::TexturedVertex : graphics::EuProgram::TexturedFragment;
  return d;
}

constexpr float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

// The board, the device and the graphics device on it.
struct Rig {
  std::unique_ptr<FakeVc4V3dBoard> board = std::make_unique<FakeVc4V3dBoard>();
  Vc4V3dDevice device;
  std::unique_ptr<Vc4V3dGraphicsDevice> gd;

  Rig() {
    board->block.completion = FakeVc4V3dBlock::Completion::Clock;
    CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
    gd = std::make_unique<Vc4V3dGraphicsDevice>(board->arena, device);
    CHECK(gd->initialize());
  }
  ~Rig() {
    gd.reset();
    device.stop();
  }
  graphics::IShaderModule* module(const graphics::ShaderModuleDesc& d) { return gd->create_shader_module(d); }
  graphics::IPipeline* colored_pipeline(bool depth_test = false, bool blend = false, graphics::CullMode cull = graphics::CullMode::None) {
    graphics::GraphicsPipelineDesc p;
    p.vertex_shader = module(colored_module(graphics::ShaderStage::Vertex));
    p.fragment_shader = module(colored_module(graphics::ShaderStage::Fragment));
    p.vertex_stride = sizeof(ColoredVertex);
    p.attributes[0] = {0, graphics::VertexFormat::Float3, 0};
    p.attributes[1] = {1, graphics::VertexFormat::Float4, 12};
    p.attribute_count = 2;
    p.varying_count = 1;
    p.cull_mode = cull;
    p.depth_test = p.depth_write = depth_test;
    p.alpha_blend = blend;
    return gd->create_graphics_pipeline(p);
  }
  graphics::IImage* color_image(uint32_t w, uint32_t h, uint32_t usage = graphics::kImageColorAttachment) {
    graphics::ImageDesc d;
    d.extent = {w, h};
    d.format = graphics::Format::B8G8R8A8Unorm;
    d.usage = usage;
    return gd->create_image(d);
  }
  graphics::IImage* depth_image(uint32_t w, uint32_t h) {
    graphics::ImageDesc d;
    d.extent = {w, h};
    d.format = graphics::Format::D32Float;
    d.usage = graphics::kImageDepthAttachment;
    return gd->create_image(d);
  }
  graphics::IBuffer* buffer_with(const void* data, uint64_t bytes, uint32_t usage = graphics::kBufferVertex) {
    graphics::IBuffer* b = gd->create_buffer(bytes, usage);
    if (!b) return nullptr;
    memcpy(b->map().data(), data, bytes);
    b->unmap();
    return b;
  }
  // The index of a buffer in the last job's list.
  uint32_t index_of(const Vc4V3dBuffer* buffer) const {
    const ArrayView<Vc4V3dBuffer* const> list = gd->last_job_buffers();
    for (uint64_t i = 0; i < list.size(); ++i)
      if (list[i] == buffer) return static_cast<uint32_t>(i);
    return UINT32_MAX;
  }
};

graphics::RenderPassBegin pass_of(graphics::IImage* color, graphics::IImage* depth = nullptr) {
  graphics::RenderPassBegin p;
  p.color = color;
  p.depth = depth;
  p.clear_color_value = {1.0f, 0.0f, 0.0f, 1.0f};
  p.clear_depth_value = 1.0f;
  return p;
}

void test_info_and_resources() {
  Rig rig;
  const graphics::DeviceInfo info = rig.gd->info();
  CHECK(info.kind == graphics::DeviceKind::Gpu && info.accelerated && info.max_push_constant_bytes == 64);
  CHECK(info.features == graphics::kFeatureLines && info.features2 == 0 && info.features3 == 0 && !info.blend_constant);
  CHECK(info.limits.vertex_attributes == 2 && info.limits.varyings == 1 && info.limits.texture_units == 1 && info.limits.color_targets == 1);
  CHECK(!info.limits.stencil && !info.limits.sampled_depth && !info.limits.depth_bias);
  CHECK(rig.gd->max_image_dimension() == 2048);
  // Every program was validated into a shader buffer.
  for (uint32_t i = 0; i < Vc4V3dGraphicsDevice::kShaderCount; ++i) CHECK(rig.gd->shader_buffer(i) && rig.gd->shader_buffer(i)->shader());

  // Buffers: vertex and index data only.
  CHECK(rig.gd->create_buffer(0, graphics::kBufferVertex) == nullptr);
  CHECK(rig.gd->create_buffer(64, graphics::kBufferStorage) == nullptr);
  CHECK(rig.gd->create_buffer(64, graphics::kBufferConstant) == nullptr);
  graphics::IBuffer* b = rig.gd->create_buffer(100, graphics::kBufferVertex | graphics::kBufferIndex);
  CHECK(b && b->size() == 100 && b->map().size() == 100);
  rig.gd->destroy_buffer(b);

  // Images: the formats, sizes and uses refused.
  graphics::ImageDesc d;
  d.extent = {64, 64};
  d.format = graphics::Format::R16G16B16A16Float;
  CHECK(rig.gd->create_image(d) == nullptr);
  d.format = graphics::Format::B8G8R8A8Unorm;
  d.extent = {4096, 16};
  CHECK(rig.gd->create_image(d) == nullptr);
  d.extent = {100, 64};
  d.mip_levels = 2;
  d.usage = graphics::kImageSampled;
  CHECK(rig.gd->create_image(d) == nullptr);   // more than one level needs power-of-two sides
  d.mip_levels = 1;
  d.samples = 4;
  CHECK(rig.gd->create_image(d) == nullptr);
  d.samples = 1;
  d.usage = graphics::kImageStorage | graphics::kImageSampled;
  CHECK(rig.gd->create_image(d) == nullptr);
  d.format = graphics::Format::D32Float;
  d.usage = graphics::kImageDepthAttachment | graphics::kImageSampled;
  CHECK(rig.gd->create_image(d) == nullptr);
  d.usage = graphics::kImageDepthAttachment;
  d.stencil = true;
  CHECK(rig.gd->create_image(d) == nullptr);   // limits.stencil is false

  // A 100 x 70 colour image is laid out T (section 9); every pixel lands at its T offset of level 0, and reads back.
  graphics::IImage* image = rig.color_image(100, 70, graphics::kImageSampled | graphics::kImageColorAttachment);
  CHECK(image != nullptr);
  if (!image) return;
  std::vector<uint32_t> pixels(100 * 70);
  for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xff000000u | i * 2654435761u >> 8;
  CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  CHECK(!image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size() - 1)));
  Vc4V3dBuffer* gpu = rig.gd->image_buffer(image);
  CHECK(gpu != nullptr);
  TextureShape shape;
  shape.width = 100, shape.height = 70;
  const Optional<MipChain> chain = mip_chain(shape);
  CHECK(chain.has_value() && chain.value().layouts[0] == Layout::T);
  bool placed = true;
  for (uint32_t y = 0; y < 70; y += 7)
    for (uint32_t x = 0; x < 100; x += 3) {
      const Optional<uint64_t> at = t_offset(4, 100, x, y);
      placed &= at.has_value() && le32(gpu->view(), chain.value().offsets[0] + at.value()) == pixels[y * 100 + x];
    }
  CHECK(placed);
  std::vector<uint32_t> back(100 * 70);
  CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == pixels);
  rig.gd->destroy_image(image);

  // A mip chain of 64 x 64 (T), 32 x 32 (LT), 16 x 16: each level written and read alone, level 0 on 4 KiB.
  d = graphics::ImageDesc();
  d.extent = {64, 64};
  d.usage = graphics::kImageSampled;
  d.mip_levels = 3;
  graphics::IImage* mips = rig.gd->create_image(d);
  CHECK(mips && mips->mip_levels() == 3);
  if (mips) {
    for (uint32_t level = 0; level < 3; ++level) {
      const uint32_t side = 64 >> level;
      std::vector<uint32_t> in(side * side, 0x11111111u * (level + 1)), out(side * side);
      CHECK(mips->write_mip_pixels(level, ArrayView<const uint32_t>(in.data(), in.size())));
      CHECK(mips->read_mip_pixels(level, ArrayView<uint32_t>(out.data(), out.size())) && out == in);
    }
    std::vector<uint32_t> level0(64 * 64);
    CHECK(mips->read_pixels(ArrayView<uint32_t>(level0.data(), level0.size())) && level0[0] == 0x11111111u);   // untouched by the other levels
    CHECK(!mips->write_mip_pixels(3, ArrayView<const uint32_t>(level0.data(), 1)));
    CHECK((rig.gd->image_buffer(mips)->bus() & 0xfff) == 0);
  }
  // A depth image cannot be read by the CPU.
  graphics::IImage* depth = rig.depth_image(64, 64);
  std::vector<uint32_t> none(64 * 64);
  CHECK(depth && !depth->read_pixels(ArrayView<uint32_t>(none.data(), none.size())));
  CHECK(!rig.gd->present(depth));   // (no display, and a depth image)
  CHECK(rig.gd->image_buffer(nullptr) == nullptr);
}

void test_modules_and_pipelines() {
  Rig rig;
  using graphics::ShaderStage;
  CHECK(rig.module(colored_module(ShaderStage::Vertex)) && rig.module(colored_module(ShaderStage::Fragment)));
  CHECK(rig.module(textured_module(ShaderStage::Vertex)) && rig.module(textured_module(ShaderStage::Fragment)));
  // A TGSI text alone, a program for the other stage, a module asking for what the programs do not have.
  graphics::ShaderModuleDesc tgsi;
  tgsi.stage = ShaderStage::Fragment;
  tgsi.tgsi = "FRAG\nEND\n";
  CHECK(rig.module(tgsi) == nullptr && strstr(rig.gd->last_shader_message(), "TGSI") != nullptr);
  graphics::ShaderModuleDesc wrong = colored_module(ShaderStage::Vertex);
  wrong.stage = ShaderStage::Fragment;
  CHECK(rig.module(wrong) == nullptr);
  graphics::ShaderModuleDesc sized = colored_module(ShaderStage::Vertex);
  sized.writes_point_size = true;
  CHECK(rig.module(sized) == nullptr);
  graphics::ShaderModuleDesc compute;
  compute.stage = ShaderStage::Compute;
  compute.qpu_program = graphics::QpuProgram::ColoredVertex;
  CHECK(rig.module(compute) == nullptr);

  CHECK(rig.colored_pipeline() != nullptr);
  graphics::GraphicsPipelineDesc p;
  p.vertex_shader = rig.module(colored_module(ShaderStage::Vertex));
  p.fragment_shader = rig.module(textured_module(ShaderStage::Fragment));
  p.vertex_stride = 28;
  p.attributes[0] = {0, graphics::VertexFormat::Float3, 0};
  p.attribute_count = 1;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);   // the programs of different pairs
  p.fragment_shader = rig.module(colored_module(ShaderStage::Fragment));
  CHECK(rig.gd->create_graphics_pipeline(p) != nullptr);   // (the colour defaults to 0, 0, 0, 1)
  p.texture_count = 1;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);   // the coloured pair samples nothing
  p.texture_count = 0;
  p.stencil.enable = true;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);
  p.stencil.enable = false;
  p.blend.custom = p.blend.enable = true;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);   // kFeatureBlendState is not offered
  p.blend = graphics::BlendState();
  p.attributes[0].format = graphics::VertexFormat::Unorm8x4;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);   // kFeatureVertexFormats is not offered
  p.attributes[0].format = graphics::VertexFormat::Float3;
  p.attributes[0].location = 2;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);
  p.attributes[0].location = 0;
  p.attributes[0].slot = 1;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);
  p.attributes[0].slot = 0;
  p.fill_mode = graphics::FillMode::Wireframe;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);
  p.fill_mode = graphics::FillMode::Solid;
  p.points.enable = true;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);
  p.points.enable = false;
  p.color_target_count = 2;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);
  p.color_target_count = 1;
  p.attribute_count = 0;
  CHECK(rig.gd->create_graphics_pipeline(p) == nullptr);   // no position
}

void test_clear_pass() {
  Rig rig;
  graphics::IImage* image = rig.color_image(100, 70);
  graphics::ICommandBuffer* cb = rig.gd->create_command_buffer();
  cb->begin();
  graphics::RenderPassBegin pass = pass_of(image);
  pass.clear_color_value = {0.0f, 0.5f, 1.0f, 1.0f};
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(cb->end());
  CHECK(rig.gd->submit(cb) && rig.gd->failure() == GdFailure::None);
  CHECK(rig.gd->jobs_submitted() == 1);
  const Vc4V3dSubmit& s = rig.gd->last_submit();
  CHECK(s.bin_cl.empty() && s.shader_rec_count == 0);
  CHECK(s.flags == kSubmitUseClearColor && s.clear_color[0] == 0xff0080ffu && s.clear_color[1] == 0xff0080ffu);
  CHECK(s.width == 100 && s.height == 70 && s.max_x_tile == 1 && s.max_y_tile == 1);
  CHECK(s.color_write.hindex == 0 && s.color_read.hindex == kNoSurface && s.zs_write.hindex == kNoSurface);
  CHECK(s.color_write.bits == (kRenderColorRgba8888 << kRenderColorFormatShift | static_cast<uint32_t>(Layout::T) << kRenderMemoryFormatShift));
  CHECK(rig.gd->last_job_buffers().size() == 2 && rig.gd->last_job_buffers()[1] == rig.gd->image_buffer(image));
  // Only a rendering list ran.
  const std::vector<FakeVc4V3dBlock::List> lists = rig.board->block.lists();
  CHECK(lists.size() == 1 && lists[0].thread == 1);
  // A pass that neither clears nor draws runs nothing.
  cb->begin();
  pass.clear_color = false;
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(rig.gd->submit(cb) && rig.gd->jobs_submitted() == 1);
  CHECK(clean(*rig.board));
}

// A coloured triangle with depth: the packets, the record, the uniforms, the staged vertices, the surfaces.
void test_colored_draw() {
  Rig rig;
  graphics::IImage* color = rig.color_image(128, 64);
  graphics::IImage* depth = rig.depth_image(128, 64);
  graphics::IPipeline* pipeline = rig.colored_pipeline(true);
  CHECK(color && depth && pipeline);
  const ColoredVertex vertices[3] = {{{-0.5f, -0.5f, 0.25f}, {1, 0, 0, 1}}, {{0.5f, -0.5f, 0.5f}, {0, 1, 0, 1}}, {{0, 0.5f, 0.75f}, {0, 0, 1, 0.5f}}};
  graphics::IBuffer* vb = rig.buffer_with(vertices, sizeof vertices);
  // A matrix that scales by 2 and moves x by 0.25 (columns: m[12] is the x translation).
  float matrix[16];
  memcpy(matrix, kIdentity, sizeof matrix);
  matrix[0] = 2.0f, matrix[5] = 2.0f, matrix[12] = 0.25f;
  graphics::ICommandBuffer* cb = rig.gd->create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(color, depth));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(matrix, sizeof matrix);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(rig.gd->submit(cb));
  if (rig.gd->failure() != GdFailure::None) printf("  failure %s at line %u\n", gd_failure_name(rig.gd->failure()), rig.gd->last_submit_failure());
  CHECK(rig.gd->jobs_submitted() == 1);

  // 10.3: the binning configuration over 2 x 1 tiles, the state, one record and one array draw, the semaphore and the flush.
  const ConstByteView bcl = rig.gd->last_bin_list();
  const std::vector<uint8_t> expected = {packet::kTileBinningModeConfig, packet::kStartTileBinning, packet::kPrimitiveListFormat, packet::kConfigurationBits,
                                         packet::kClipWindow, packet::kPointSize, packet::kLineWidth, packet::kClipperXyScaling, packet::kClipperZScaling,
                                         packet::kViewportOffset, packet::kGlShaderState, packet::kGlArrayPrimitive, packet::kIncrementSemaphore, packet::kFlush};
  CHECK(codes_of(bcl) == expected);
  const std::vector<Packet> ps = packets_of(bcl);
  if (ps.size() == expected.size()) {
    CHECK(field(ps[0], packet::kTileBinningModeConfig_WidthInTiles) == 2 && field(ps[0], packet::kTileBinningModeConfig_HeightInTiles) == 1);
    CHECK(field(ps[2], packet::Field{0, 8}) == 0x12);   // 16-bit index, triangles list
    RasterState raster;
    raster.depth_test = raster.depth_write = true;
    raster.depth_func = CompareFunction::LessEqual;
    CHECK(field(ps[3], packet::Field{0, 24}) == configuration_bits(raster));
    CHECK(field(ps[4], packet::Field{0, 16}) == 0 && field(ps[4], packet::Field{16, 16}) == 0 && field(ps[4], packet::Field{32, 16}) == 128 &&
          field(ps[4], packet::Field{48, 16}) == 64);
    CHECK(field(ps[7], packet::Field{0, 32}) == bits(64.0f * 16) && field(ps[7], packet::Field{32, 32}) == bits(32.0f * 16));
    CHECK(field(ps[8], packet::Field{0, 32}) == bits(1.0f) && field(ps[8], packet::Field{32, 32}) == bits(0.0f));
    CHECK(field(ps[9], packet::Field{0, 16}) == 64 * 16 && field(ps[9], packet::Field{16, 16}) == 32 * 16);
    CHECK(field(ps[10], packet::Field{0, 32}) == 2);   // two attribute records, the address filled in by the validator
    CHECK(field(ps[11], packet::kGlArrayPrimitive_PrimitiveMode) == 4 && field(ps[11], packet::kGlArrayPrimitive_Length) == 3 &&
          field(ps[11], packet::kGlArrayPrimitive_IndexOfFirstVertex) == 0);
  }

  // The record: buffer indices FS, VS, CS, then the two attributes in the staging buffer (index 0).
  const ConstByteView rec = rig.gd->last_shader_records();
  CHECK(rec.size() == 5 * 4 + 36 + 2 * 8);
  if (rec.size() == 5 * 4 + 36 + 2 * 8) {
    CHECK(le32(rec, 0) == rig.index_of(rig.gd->shader_buffer(Vc4V3dGraphicsDevice::fragment_shader_index(GdProgram::Colored, true, false))));
    CHECK(le32(rec, 4) == rig.index_of(rig.gd->shader_buffer(1)) && le32(rec, 8) == rig.index_of(rig.gd->shader_buffer(0)));
    CHECK(le32(rec, 12) == 0 && le32(rec, 16) == 0);
    const ConstByteView record = rec.subview(20);
    CHECK(packet_field_get(record, packet::kShaderRecord_FragmentShaderIsSingleThreaded) == 1);
    CHECK(packet_field_get(record, packet::kShaderRecord_EnableClipping) == 1);
    CHECK(packet_field_get(record, packet::kShaderRecord_FragmentShaderNumberOfVaryings) == 4);
    CHECK(packet_field_get(record, packet::kShaderRecord_VertexShaderAttributeArraySelectBits) == 3);
    CHECK(packet_field_get(record, packet::kShaderRecord_VertexShaderTotalAttributesSize) == 32);
    CHECK(packet_field_get(record, packet::kShaderRecord_CoordinateShaderAttributeArraySelectBits) == 1);
    CHECK(packet_field_get(record, packet::kShaderRecord_CoordinateShaderTotalAttributesSize) == 16);
    const ConstByteView a0 = record.subview(36, 8), a1 = record.subview(44, 8);
    CHECK(packet_field_get(a0, packet::kAttributeRecord_Address) == 0 && packet_field_get(a0, packet::kAttributeRecord_NumberOfBytesMinus1) == 15 &&
          packet_field_get(a0, packet::kAttributeRecord_Stride) == 32);
    CHECK(packet_field_get(a1, packet::kAttributeRecord_Address) == 16 && packet_field_get(a1, packet::kAttributeRecord_NumberOfBytesMinus1) == 15 &&
          packet_field_get(a1, packet::kAttributeRecord_VertexShaderVpmOffset) == 16);
  }
  // Uniforms: none for the colour fragment shader; x_scale, y_scale, z_scale, z_offset for the vertex and then the coordinate shader.
  const ConstByteView uni = rig.gd->last_uniforms();
  CHECK(uni.size() == 32);
  if (uni.size() == 32)
    for (uint32_t stage = 0; stage < 2; ++stage)
      CHECK(le32(uni, 16 * stage) == bits(64.0f * 16) && le32(uni, 16 * stage + 4) == bits(32.0f * 16) && le32(uni, 16 * stage + 8) == bits(1.0f) &&
            le32(uni, 16 * stage + 12) == 0);
  // The staged vertices: M * (x, y, z, 1), then the colour.
  const ConstByteView st = rig.gd->last_staging();
  CHECK(st.size() == 3 * 32);
  if (st.size() == 3 * 32) {
    for (uint32_t v = 0; v < 3; ++v) {
      const float x = vertices[v].position[0] * 2.0f + 0.25f, y = vertices[v].position[1] * 2.0f;
      CHECK(le32(st, 32 * v) == bits(x) && le32(st, 32 * v + 4) == bits(y) && le32(st, 32 * v + 8) == bits(vertices[v].position[2]) &&
            le32(st, 32 * v + 12) == bits(1.0f));
      for (uint32_t c = 0; c < 4; ++c) CHECK(le32(st, 32 * v + 16 + 4 * c) == bits(vertices[v].color[c]));
    }
  }
  // The surfaces: colour stored T, Z/stencil cleared and stored, nothing loaded.
  const Vc4V3dSubmit& s = rig.gd->last_submit();
  CHECK(s.flags == kSubmitUseClearColor && s.clear_color[0] == 0xffff0000u && s.clear_z == 0xffffff);
  CHECK(s.color_write.hindex == rig.index_of(rig.gd->image_buffer(color)) && s.zs_write.hindex == rig.index_of(rig.gd->image_buffer(depth)));
  CHECK(s.zs_write.bits == (kGeneralBufferZStencil | static_cast<uint32_t>(Layout::T) << 4) && s.zs_read.hindex == kNoSurface &&
        s.color_read.hindex == kNoSurface);
  // The block ran the validated binning list (its configuration rewritten onto a slot) and a rendering list.
  const std::vector<FakeVc4V3dBlock::List> lists = rig.board->block.lists();
  CHECK(lists.size() == 2 && lists[0].thread == 0 && lists[1].thread == 1);
  if (lists.size() == 2) {
    const std::vector<uint8_t> ran = codes_of(ConstByteView(lists[0].bytes.data(), lists[0].bytes.size()));
    CHECK(ran == expected);
  }
  CHECK(clean(*rig.board));

  // A second submit of the same pass without clears loads both targets.
  cb->begin();
  graphics::RenderPassBegin keep = pass_of(color, depth);
  keep.clear_color = keep.clear_depth = false;
  cb->begin_render_pass(keep);
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(kIdentity, sizeof kIdentity);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(rig.gd->submit(cb));
  const Vc4V3dSubmit& s2 = rig.gd->last_submit();
  CHECK(s2.flags == 0 && s2.color_read.hindex == s2.color_write.hindex && s2.zs_read.hindex == s2.zs_write.hindex);
  CHECK(s2.color_read.bits == (kGeneralBufferColor | static_cast<uint32_t>(Layout::T) << 4));
}

// Culling, winding, depth off, blending, lines, points, the viewport and the scissor.
void test_state() {
  Rig rig;
  graphics::IImage* color = rig.color_image(64, 64);
  const ColoredVertex vertices[4] = {{{0, 0, 0}, {1, 1, 1, 1}}, {{1, 0, 0}, {1, 1, 1, 1}}, {{0, 1, 0}, {1, 1, 1, 1}}, {{1, 1, 0}, {1, 1, 1, 1}}};
  graphics::IBuffer* vb = rig.buffer_with(vertices, sizeof vertices);
  graphics::GraphicsPipelineDesc desc;
  desc.vertex_shader = rig.module(colored_module(graphics::ShaderStage::Vertex));
  desc.fragment_shader = rig.module(colored_module(graphics::ShaderStage::Fragment));
  desc.vertex_stride = sizeof(ColoredVertex);
  desc.attributes[0] = {0, graphics::VertexFormat::Float3, 0};
  desc.attributes[1] = {1, graphics::VertexFormat::Float4, 12};
  desc.attribute_count = 2;
  desc.cull_mode = graphics::CullMode::Front;
  desc.front_face = graphics::FrontFace::Clockwise;
  desc.depth_test = true;   // (no depth image in the pass: the test is off)
  desc.alpha_blend = true;
  graphics::IPipeline* pipeline = rig.gd->create_graphics_pipeline(desc);
  graphics::ICommandBuffer* cb = rig.gd->create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(color));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(kIdentity, sizeof kIdentity);
  graphics::Viewport viewport;
  viewport.x = 16, viewport.y = 8, viewport.width = 32, viewport.height = 16, viewport.min_depth = 0.25f, viewport.max_depth = 0.75f;
  cb->set_viewport(viewport);
  cb->set_scissor({4, 6, 20, 10});
  cb->set_primitive_topology(graphics::PrimitiveTopology::LineList);
  cb->draw(4);
  cb->set_primitive_topology(graphics::PrimitiveTopology::PointList);
  cb->draw(3, 1);
  cb->set_scissor({100, 100, 5, 5});   // outside the target: the draw is skipped (an empty clip window hangs the binner)
  cb->draw(3);
  cb->end_render_pass();
  CHECK(rig.gd->submit(cb));
  const std::vector<Packet> ps = packets_of(rig.gd->last_bin_list());
  std::vector<Packet> config, clip, draws, viewports, zscale;
  for (const Packet& p : ps) {
    if (p.code == packet::kConfigurationBits) config.push_back(p);
    if (p.code == packet::kClipWindow) clip.push_back(p);
    if (p.code == packet::kGlArrayPrimitive) draws.push_back(p);
    if (p.code == packet::kViewportOffset) viewports.push_back(p);
    if (p.code == packet::kClipperZScaling) zscale.push_back(p);
  }
  CHECK(draws.size() == 2 && config.size() == 2 && clip.size() == 2);
  if (draws.size() == 2 && config.size() == 2 && clip.size() == 2) {
    RasterState raster;
    raster.draw_front = false;
    raster.clockwise_front = true;
    raster.depth_func = CompareFunction::LessEqual;
    CHECK(field(config[0], packet::Field{0, 24}) == configuration_bits(raster));
    CHECK(field(clip[0], packet::Field{0, 16}) == 4 && field(clip[0], packet::Field{16, 16}) == 6 && field(clip[0], packet::Field{32, 16}) == 20 &&
          field(clip[0], packet::Field{48, 16}) == 10);
    CHECK(field(draws[0], packet::kGlArrayPrimitive_PrimitiveMode) == 1 && field(draws[0], packet::kGlArrayPrimitive_Length) == 4);
    CHECK(field(draws[1], packet::kGlArrayPrimitive_PrimitiveMode) == 0 && field(draws[1], packet::kGlArrayPrimitive_Length) == 3);
    CHECK(field(viewports[0], packet::Field{0, 16}) == 32 * 16 && field(viewports[0], packet::Field{16, 16}) == 16 * 16);
    CHECK(field(zscale[0], packet::Field{0, 32}) == bits(0.5f) && field(zscale[0], packet::Field{32, 32}) == bits(0.25f));
  }
  // The points draw started at vertex 1: the staging holds vertices 1..3 for it.
  const ConstByteView st = rig.gd->last_staging();
  CHECK(st.size() == 4 * 32 + 3 * 32 && le32(st, 4 * 32) == bits(1.0f) && le32(st, 4 * 32 + 4) == 0);
  // The blending colour program without Z, in both records.
  const ConstByteView rec = rig.gd->last_shader_records();
  const uint32_t fs = rig.index_of(rig.gd->shader_buffer(Vc4V3dGraphicsDevice::fragment_shader_index(GdProgram::Colored, false, true)));
  CHECK(rec.size() == 2 * 72 && le32(rec, 0) == fs && le32(rec, 72) == fs);
  CHECK(clean(*rig.board));
}

// A textured draw with blending: the texture's buffer index and P0, P1 in the fragment shader's stream.
void test_textured_draw() {
  Rig rig;
  graphics::IImage* color = rig.color_image(64, 64);
  graphics::ImageDesc td;
  td.extent = {32, 16};
  td.usage = graphics::kImageSampled;
  td.mip_levels = 2;
  graphics::IImage* texture = rig.gd->create_image(td);
  CHECK(color && texture);
  graphics::GraphicsPipelineDesc desc;
  desc.vertex_shader = rig.module(textured_module(graphics::ShaderStage::Vertex));
  desc.fragment_shader = rig.module(textured_module(graphics::ShaderStage::Fragment));
  desc.vertex_stride = sizeof(TexturedVertex);
  desc.attributes[0] = {0, graphics::VertexFormat::Float3, 0};
  desc.attributes[1] = {1, graphics::VertexFormat::Float2, 12};
  desc.attribute_count = 2;
  desc.texture_count = 1;
  desc.cull_mode = graphics::CullMode::None;
  desc.alpha_blend = true;
  graphics::IPipeline* pipeline = rig.gd->create_graphics_pipeline(desc);
  CHECK(pipeline != nullptr);
  const TexturedVertex vertices[3] = {{{0, 0, 0}, {0, 0}}, {{1, 0, 0}, {1, 0}}, {{0, 1, 0}, {0, 1}}};
  graphics::IBuffer* vb = rig.buffer_with(vertices, sizeof vertices);
  graphics::SamplerDesc sampler;
  sampler.filter = graphics::Filter::Linear;
  sampler.mip_filter = graphics::MipFilter::Nearest;
  sampler.address_u = graphics::AddressMode::ClampToEdge;

  auto record = [&](graphics::ICommandBuffer* cb, graphics::IImage* bound, const graphics::SamplerDesc& s) {
    cb->begin();
    cb->begin_render_pass(pass_of(color));
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(vb);
    cb->push_constants(kIdentity, sizeof kIdentity);
    if (bound) cb->bind_texture(0, bound, s);
    cb->draw(3);
    cb->end_render_pass();
  };
  graphics::ICommandBuffer* cb = rig.gd->create_command_buffer();
  record(cb, texture, sampler);
  CHECK(rig.gd->submit(cb));
  if (rig.gd->failure() != GdFailure::None) printf("  failure %s at line %u\n", gd_failure_name(rig.gd->failure()), rig.gd->last_submit_failure());
  const ConstByteView uni = rig.gd->last_uniforms();
  CHECK(uni.size() == 12 + 32);
  Vc4V3dBuffer* tex = rig.gd->image_buffer(texture);
  if (uni.size() == 12 + 32 && tex) {
    CHECK(le32(uni, 0) == rig.index_of(tex));
    TextureShape shape;
    shape.width = 32, shape.height = 16, shape.levels = 2;
    const Optional<MipChain> chain = mip_chain(shape);
    TextureDesc expected;
    expected.base = static_cast<uint32_t>(chain.value().offsets[0]);
    expected.width = 32, expected.height = 16, expected.levels = 2;
    expected.mag = MagFilter::Linear;
    expected.min = MinFilter::LinearMipNearest;
    expected.wrap_s = Wrap::Clamp;
    expected.wrap_t = Wrap::Repeat;
    TextureWords words;
    CHECK(texture_parameters(expected, &words) == StateError::None && words.count == 2);
    CHECK(le32(uni, 4) == words.p[0] && le32(uni, 8) == words.p[1]);
    CHECK((le32(uni, 4) & 0xfffff000u) == chain.value().offsets[0] && (le32(uni, 4) & 0xf) == 1);   // the base offset in the buffer, one more level
  }
  const ConstByteView rec = rig.gd->last_shader_records();
  CHECK(rec.size() >= 4 && le32(rec, 0) == rig.index_of(rig.gd->shader_buffer(Vc4V3dGraphicsDevice::fragment_shader_index(GdProgram::Textured, false, true))));
  CHECK(rec.size() >= 8 && le32(rec, 4) == rig.index_of(rig.gd->shader_buffer(2)));
  const ConstByteView st = rig.gd->last_staging();
  CHECK(st.size() == 3 * 24 && le32(st, 24 + 16) == bits(1.0f) && le32(st, 24 + 20) == 0 && le32(st, 48 + 20) == bits(1.0f));

  // Refusals: nothing bound, the target bound, a sampler state P0..P3 cannot carry.
  record(cb, nullptr, sampler);
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::TextureRefused);
  record(cb, color, sampler);
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::TextureRefused);
  graphics::SamplerDesc bad = sampler;
  bad.address_v = graphics::AddressMode::MirrorRepeat;
  record(cb, texture, bad);
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::TextureRefused);
  bad = sampler;
  bad.lod_bias = 0.5f;
  record(cb, texture, bad);
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::TextureRefused);
  bad = sampler;
  bad.max_lod = 0.0f;   // would keep the second level out
  record(cb, texture, bad);
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::TextureRefused);
  bad = sampler;
  bad.compare = graphics::CompareOp::Less;
  record(cb, texture, bad);
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::TextureRefused);
  CHECK(clean(*rig.board));
}

// Indexed draws: 16-bit indices rebased to the lowest vertex; 32-bit indices spanning more than 65536 vertices expanded into an array draw.
void test_indexed() {
  Rig rig;
  graphics::IImage* color = rig.color_image(64, 64);
  graphics::IPipeline* pipeline = rig.colored_pipeline();
  std::vector<ColoredVertex> vertices(70010);
  for (uint32_t i = 0; i < vertices.size(); ++i) vertices[i] = {{static_cast<float>(i), 0, 0}, {0, 0, 0, 1}};
  graphics::IBuffer* vb = rig.buffer_with(vertices.data(), vertices.size() * sizeof(ColoredVertex));
  const uint16_t small[6] = {9, 7, 8, 8, 7, 10};
  graphics::IBuffer* ib16 = rig.buffer_with(small, sizeof small, graphics::kBufferIndex);
  const uint32_t wide[3] = {0, 70000, 5};
  graphics::IBuffer* ib32 = rig.buffer_with(wide, sizeof wide, graphics::kBufferIndex);
  graphics::ICommandBuffer* cb = rig.gd->create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(color));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(kIdentity, sizeof kIdentity);
  cb->bind_index_buffer(ib16, graphics::IndexType::Uint16);
  cb->draw_indexed(6, 0, 100);   // vertices 107..110
  cb->bind_index_buffer(ib32, graphics::IndexType::Uint32);
  cb->draw_indexed(3, 0, 2);     // vertices 2, 70002, 7: expanded
  cb->end_render_pass();
  CHECK(rig.gd->submit(cb));
  if (rig.gd->failure() != GdFailure::None) printf("  failure %s at line %u\n", gd_failure_name(rig.gd->failure()), rig.gd->last_submit_failure());
  const std::vector<Packet> ps = packets_of(rig.gd->last_bin_list());
  const Packet* handles = nullptr;
  const Packet* indexed = nullptr;
  const Packet* array = nullptr;
  for (const Packet& p : ps) {
    if (p.code == packet::kGemHandles) handles = &p;
    if (p.code == packet::kGlIndexedPrimitive) indexed = &p;
    if (p.code == packet::kGlArrayPrimitive) array = &p;
  }
  CHECK(handles && indexed && array);
  const ConstByteView st = rig.gd->last_staging();
  if (handles && indexed && array) {
    CHECK(field(*handles, packet::kGemHandles_Buffer0) == 0);
    CHECK(field(*indexed, packet::kGlIndexedPrimitive_IndexType) == packet::kGlIndexedPrimitive_IndexType_V16Bit);
    CHECK(field(*indexed, packet::kGlIndexedPrimitive_Length) == 6 && field(*indexed, packet::kGlIndexedPrimitive_MaximumIndex) == 3);
    const uint64_t at = field(*indexed, packet::kGlIndexedPrimitive_AddressOfIndicesList);
    CHECK(at == 4 * 32);   // after the four staged vertices 107..110
    const uint16_t expected[6] = {2, 0, 1, 1, 0, 3};
    bool same = at + 12 <= st.size();
    for (uint32_t k = 0; same && k < 6; ++k) same = (uint32_t(st[at + 2 * k]) | uint32_t(st[at + 2 * k + 1]) << 8) == expected[k];
    CHECK(same);
    CHECK(st.size() > 32 && le32(st, 0) == bits(107.0f) && le32(st, 3 * 32) == bits(110.0f));
    CHECK(field(*array, packet::kGlArrayPrimitive_Length) == 3 && field(*array, packet::kGlArrayPrimitive_IndexOfFirstVertex) == 0);
    // The expanded draw's vertices in index order: 2, 70002, 7, at the first 16-byte boundary after the indices.
    const uint64_t base = (at + 12 + 15) / 16 * 16;
    CHECK(st.size() == base + 3 * 32 && le32(st, base) == bits(2.0f) && le32(st, base + 32) == bits(70002.0f) && le32(st, base + 64) == bits(7.0f));
  }
  // An index past the vertex buffer, and indices past the index buffer.
  const uint32_t far[3] = {0, 1, 80000};
  graphics::IBuffer* ib_far = rig.buffer_with(far, sizeof far, graphics::kBufferIndex);
  cb->begin();
  cb->begin_render_pass(pass_of(color));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(kIdentity, sizeof kIdentity);
  cb->bind_index_buffer(ib_far, graphics::IndexType::Uint32);
  cb->draw_indexed(3);
  cb->end_render_pass();
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::BadDraw);
  cb->begin();
  cb->begin_render_pass(pass_of(color));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(kIdentity, sizeof kIdentity);
  cb->bind_index_buffer(ib16, graphics::IndexType::Uint16);
  cb->draw_indexed(6, 3);
  cb->end_render_pass();
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::BadDraw);
  // A negative vertex.
  cb->begin();
  cb->begin_render_pass(pass_of(color));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(kIdentity, sizeof kIdentity);
  cb->bind_index_buffer(ib16, graphics::IndexType::Uint16);
  cb->draw_indexed(6, 0, -8);
  cb->end_render_pass();
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::BadDraw);
  CHECK(clean(*rig.board));
}

// GFXH-515: an array draw of 70002 vertices (23334 triangles) in two pieces, the second record's attributes rebased.
void test_split() {
  Rig rig;
  graphics::IImage* color = rig.color_image(64, 64);
  graphics::IPipeline* pipeline = rig.colored_pipeline();
  std::vector<ColoredVertex> vertices(70002, ColoredVertex{{0, 0, 0}, {1, 1, 1, 1}});
  graphics::IBuffer* vb = rig.buffer_with(vertices.data(), vertices.size() * sizeof(ColoredVertex));
  graphics::ICommandBuffer* cb = rig.gd->create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(color));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(kIdentity, sizeof kIdentity);
  cb->draw(70002);
  cb->end_render_pass();
  CHECK(rig.gd->submit(cb));
  std::vector<Packet> draws;
  for (const Packet& p : packets_of(rig.gd->last_bin_list()))
    if (p.code == packet::kGlArrayPrimitive) draws.push_back(p);
  CHECK(draws.size() == 2 && rig.gd->last_submit().shader_rec_count == 2);
  uint64_t total = 0;
  for (const Packet& p : draws) {
    const uint64_t first = field(p, packet::kGlArrayPrimitive_IndexOfFirstVertex), length = field(p, packet::kGlArrayPrimitive_Length);
    CHECK(first + length <= kMaxArrayVertex && length % 3 == 0);
    total += length;
  }
  CHECK(total == 70002);
  const ConstByteView rec = rig.gd->last_shader_records();
  CHECK(rec.size() == 2 * 72);
  if (rec.size() == 2 * 72 && draws.size() == 2) {
    const uint64_t first_piece = field(draws[0], packet::kGlArrayPrimitive_Length);
    CHECK(packet_field_get(rec.subview(72 + 20 + 36, 8), packet::kAttributeRecord_Address) == first_piece * 32);
    CHECK(packet_field_get(rec.subview(72 + 20 + 44, 8), packet::kAttributeRecord_Address) == first_piece * 32 + 16);
  }
  CHECK(clean(*rig.board));
}

// HW-2116: a pass of 7921 draws is two jobs; the second loads the colour target instead of clearing it.
void test_job_limit() {
  Rig rig;
  graphics::IImage* color = rig.color_image(64, 64);
  graphics::IPipeline* pipeline = rig.colored_pipeline();
  const ColoredVertex vertices[3] = {{{0, 0, 0}, {1, 1, 1, 1}}, {{1, 0, 0}, {1, 1, 1, 1}}, {{0, 1, 0}, {1, 1, 1, 1}}};
  graphics::IBuffer* vb = rig.buffer_with(vertices, sizeof vertices);
  graphics::ICommandBuffer* cb = rig.gd->create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(color));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(kIdentity, sizeof kIdentity);
  for (uint32_t i = 0; i < kMaxDrawsPerJob + 1; ++i) cb->draw(3);
  cb->end_render_pass();
  CHECK(rig.gd->submit(cb));
  CHECK(rig.gd->jobs_submitted() == 2);
  CHECK(count_code(rig.gd->last_bin_list(), packet::kGlArrayPrimitive) == 1);
  const Vc4V3dSubmit& s = rig.gd->last_submit();
  CHECK(s.flags == 0 && s.color_read.hindex == s.color_write.hindex);
  const std::vector<FakeVc4V3dBlock::List> lists = rig.board->block.lists();
  CHECK(lists.size() == 4);
  if (lists.size() == 4) {
    CHECK(count_code(ConstByteView(lists[0].bytes.data(), lists[0].bytes.size()), packet::kGlArrayPrimitive) == kMaxDrawsPerJob);
  }
  CHECK(clean(*rig.board));
}

// The failures of each command, and a hung job.
void test_failures() {
  Rig rig;
  graphics::IImage* color = rig.color_image(64, 64);
  graphics::IImage* other = rig.color_image(32, 64);
  graphics::IImage* depth = rig.depth_image(64, 32);
  graphics::IPipeline* pipeline = rig.colored_pipeline();
  const ColoredVertex vertices[3] = {{{0, 0, 0}, {1, 1, 1, 1}}, {{1, 0, 0}, {1, 1, 1, 1}}, {{0, 1, 0}, {1, 1, 1, 1}}};
  graphics::IBuffer* vb = rig.buffer_with(vertices, sizeof vertices);
  graphics::ICommandBuffer* cb = rig.gd->create_command_buffer();
  using Step = void (*)(graphics::ICommandBuffer*, graphics::IImage*, graphics::IPipeline*, graphics::IBuffer*);
  struct Case {
    const char* name;
    Step step;
    GdFailure failure;
  };
  auto draw_setup = [](graphics::ICommandBuffer* c, graphics::IImage* image, graphics::IPipeline* p, graphics::IBuffer* b) {
    c->begin_render_pass(pass_of(image));
    c->bind_pipeline(p);
    c->bind_vertex_buffer(b);
  };
  (void)draw_setup;
  const Case cases[] = {
      {"draw outside a pass", [](graphics::ICommandBuffer* c, graphics::IImage*, graphics::IPipeline*, graphics::IBuffer*) { c->draw(3); }, GdFailure::BadDraw},
      {"no constants", [](graphics::ICommandBuffer* c, graphics::IImage* i, graphics::IPipeline* p, graphics::IBuffer* b) {
         c->begin_render_pass(pass_of(i));
         c->bind_pipeline(p);
         c->bind_vertex_buffer(b);
         c->draw(3);
         c->end_render_pass();
       }, GdFailure::BadDraw},
      {"no vertex buffer", [](graphics::ICommandBuffer* c, graphics::IImage* i, graphics::IPipeline* p, graphics::IBuffer*) {
         c->begin_render_pass(pass_of(i));
         c->bind_pipeline(p);
         c->push_constants(kIdentity, sizeof kIdentity);
         c->draw(3);
         c->end_render_pass();
       }, GdFailure::BadDraw},
      {"past the vertex buffer", [](graphics::ICommandBuffer* c, graphics::IImage* i, graphics::IPipeline* p, graphics::IBuffer* b) {
         c->begin_render_pass(pass_of(i));
         c->bind_pipeline(p);
         c->bind_vertex_buffer(b);
         c->push_constants(kIdentity, sizeof kIdentity);
         c->draw(3, 1);
         c->end_render_pass();
       }, GdFailure::BadDraw},
      {"instances", [](graphics::ICommandBuffer* c, graphics::IImage* i, graphics::IPipeline* p, graphics::IBuffer* b) {
         c->begin_render_pass(pass_of(i));
         c->bind_pipeline(p);
         c->bind_vertex_buffer(b);
         c->push_constants(kIdentity, sizeof kIdentity);
         c->draw(3, 0, 2);
         c->end_render_pass();
       }, GdFailure::Unsupported},
      {"patches", [](graphics::ICommandBuffer* c, graphics::IImage* i, graphics::IPipeline* p, graphics::IBuffer* b) {
         c->begin_render_pass(pass_of(i));
         c->bind_pipeline(p);
         c->bind_vertex_buffer(b);
         c->push_constants(kIdentity, sizeof kIdentity);
         c->set_primitive_topology(graphics::PrimitiveTopology::PatchList);
         c->draw(3);
         c->end_render_pass();
       }, GdFailure::Unsupported},
      {"a query", [](graphics::ICommandBuffer* c, graphics::IImage* i, graphics::IPipeline*, graphics::IBuffer*) {
         c->begin_render_pass(pass_of(i));
         c->begin_query(0, graphics::QueryKind::Occlusion);
         c->end_render_pass();
       }, GdFailure::Unsupported},
      {"a second vertex buffer", [](graphics::ICommandBuffer* c, graphics::IImage*, graphics::IPipeline*, graphics::IBuffer* b) {
         c->bind_vertex_buffer_slot(1, b);
       }, GdFailure::Unsupported},
      {"two viewports", [](graphics::ICommandBuffer* c, graphics::IImage*, graphics::IPipeline*, graphics::IBuffer*) {
         const graphics::Viewport v[2] = {};
         c->set_viewports(ArrayView<const graphics::Viewport>(v, 2));
       }, GdFailure::Unsupported},
      {"a pass not ended", [](graphics::ICommandBuffer* c, graphics::IImage* i, graphics::IPipeline*, graphics::IBuffer*) {
         c->begin_render_pass(pass_of(i));
       }, GdFailure::BadPass},
      {"an end without a pass", [](graphics::ICommandBuffer* c, graphics::IImage*, graphics::IPipeline*, graphics::IBuffer*) { c->end_render_pass(); },
       GdFailure::BadPass},
      {"a pass in a pass", [](graphics::ICommandBuffer* c, graphics::IImage* i, graphics::IPipeline*, graphics::IBuffer*) {
         c->begin_render_pass(pass_of(i));
         c->begin_render_pass(pass_of(i));
       }, GdFailure::BadPass},
      {"a pass of nothing", [](graphics::ICommandBuffer* c, graphics::IImage*, graphics::IPipeline*, graphics::IBuffer*) {
         c->begin_render_pass(pass_of(nullptr));
         c->end_render_pass();
       }, GdFailure::BadPass},
      {"a level", [](graphics::ICommandBuffer* c, graphics::IImage* i, graphics::IPipeline*, graphics::IBuffer*) {
         graphics::RenderPassBegin p = pass_of(i);
         p.level[0] = 1;
         c->begin_render_pass(p);
         c->end_render_pass();
       }, GdFailure::BadPass},
  };
  for (const Case& k : cases) {
    cb->begin();
    k.step(cb, color, pipeline, vb);
    const bool ok = rig.gd->submit(cb);
    if (ok || rig.gd->failure() != k.failure) printf("  %s: %s\n", k.name, gd_failure_name(rig.gd->failure()));
    CHECK(!ok && rig.gd->failure() == k.failure && rig.gd->last_submit_failure() != 0);
  }
  // Images of different sizes, an image of another kind of use, a recording that failed, a command buffer of nobody.
  cb->begin();
  cb->begin_render_pass(pass_of(color, depth));
  cb->end_render_pass();
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::BadPass);
  cb->begin();
  cb->begin_render_pass(pass_of(depth));
  cb->end_render_pass();
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::BadPass);
  cb->begin();
  uint8_t big[128] = {};
  cb->push_constants(big, sizeof big);   // more than the device takes: the recording fails
  CHECK(!cb->end());
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::NotRecorded);
  CHECK(!rig.gd->submit(nullptr) && rig.gd->failure() == GdFailure::NotRecorded);
  (void)other;

  // A job that hangs: the device recovers the block and fails the job; the next submit works again.
  cb->begin();
  cb->begin_render_pass(pass_of(color));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(kIdentity, sizeof kIdentity);
  cb->draw(3);
  cb->end_render_pass();
  rig.board->block.hang(1);
  CHECK(!rig.gd->submit(cb) && rig.gd->failure() == GdFailure::JobFailed);
  CHECK(rig.device.statistics().hangs == 1);
  CHECK(rig.gd->submit(cb) && rig.gd->failure() == GdFailure::None);
  CHECK(clean(*rig.board));
}

// Memory running out at every allocation of a submit: it fails cleanly (out of memory, or the device's refusal), nothing leaks, and the same
// submit works once memory is back.
void test_out_of_memory() {
  Rig rig;
  graphics::IImage* color = rig.color_image(64, 64);
  graphics::IImage* depth = rig.depth_image(64, 64);
  graphics::IPipeline* pipeline = rig.colored_pipeline(true);
  const ColoredVertex vertices[3] = {{{0, 0, 0}, {1, 1, 1, 1}}, {{1, 0, 0}, {1, 1, 1, 1}}, {{0, 1, 0}, {1, 1, 1, 1}}};
  graphics::IBuffer* vb = rig.buffer_with(vertices, sizeof vertices);
  graphics::ICommandBuffer* cb = rig.gd->create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(color, depth));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->push_constants(kIdentity, sizeof kIdentity);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(rig.gd->submit(cb));   // (the device's pool and caches exist from here on)
  const uint64_t heap = rig.board->arena.live_heap_allocations(), dev = rig.board->arena.live_device_allocations();
  for (uint32_t n = 0;; ++n) {
    rig.board->arena.fail_after(n);
    const bool ok = rig.gd->submit(cb);
    rig.board->arena.clear_failures();
    if (ok) break;
    CHECK(rig.gd->failure() == GdFailure::OutOfMemory || rig.gd->failure() == GdFailure::SubmitRefused);
    CHECK(rig.gd->submit(cb));
    if (n > 200) {
      CHECK(false);
      break;
    }
  }
  CHECK(rig.board->arena.live_device_allocations() <= dev + 1);   // (at most one freed buffer kept in the device's size cache)
  (void)heap;
  CHECK(clean(*rig.board));

  // initialize() with memory running out at every allocation leaves nothing allocated.
  for (uint32_t n = 0;; ++n) {
    Vc4V3dGraphicsDevice fresh(rig.board->arena, rig.device);
    rig.board->arena.fail_after(n);
    const bool ok = fresh.initialize();
    rig.board->arena.clear_failures();
    if (ok) break;
    CHECK(!fresh.ready() && fresh.create_command_buffer() == nullptr && fresh.create_buffer(16, graphics::kBufferVertex) == nullptr);
    if (n > 200) {
      CHECK(false);
      break;
    }
  }
}

}  // namespace

int main() {
  test_info_and_resources();
  test_modules_and_pipelines();
  test_clear_pass();
  test_colored_draw();
  test_state();
  test_textured_draw();
  test_indexed();
  test_split();
  test_job_limit();
  test_failures();
  test_out_of_memory();
  if (g_failed) {
    printf("Vc4V3dGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4V3dGraphicsDeviceTest: all passed\n");
  return 0;
}
