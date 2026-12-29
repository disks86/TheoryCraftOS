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

// The 3D device of the unit (MaliValhallJmGraphicsDevice, D11) on the device model: what it offers, resources and their refusals, TGSI programs
// compiled by the MaliIsa Valhall back end (the viewport transform appended to vertex programs, the varying limit), pipelines, and command
// buffers turned into malloc vertex jobs and a fragment job that the model walks and checks: cleared passes written to memory, draws (plain,
// indexed, instanced, textured, scissored), loaded passes with the colour preload frame shader and the depth preload, and the failures.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "FakeMaliValhallJmBoard.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGraphicsDevice.hpp"

using namespace hardware::mali_valhall_jm;
using drivertest::FakeMaliValhallJmBoard;
using drivertest::FakeMaliValhallJmGpu;
namespace g = graphics;

namespace {

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct Rig {
  FakeMaliValhallJmBoard board;
  MaliValhallJmDevice device{board.arena};
  MaliValhallJmGraphicsDevice gd{board.arena, device};
  Rig() {
    board.power_on_by_hand();
    DeviceSetup setup;
    setup.registers = &board.gpu.registers();
    setup.time = &board.time;
    setup.window_bytes = board.gpu.registers().length();
    setup.start_housekeeping = false;
    if (device.start(setup) != StartError::None) abort();
    if (!gd.initialize()) abort();
  }
};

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

constexpr uint32_t kWidth = 40, kHeight = 24;

g::IShaderModule* module(Rig& rig, g::ShaderStage stage, const char* text) {
  g::ShaderModuleDesc d;
  d.stage = stage;
  d.tgsi = text;
  return rig.gd.create_shader_module(d);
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

g::IImage* target(Rig& rig, g::Format format = g::Format::B8G8R8A8Unorm, uint32_t usage = g::kImageColorAttachment) {
  g::ImageDesc i;
  i.extent = {kWidth, kHeight};
  i.format = format;
  i.usage = usage;
  return rig.gd.create_image(i);
}

g::IBuffer* triangle(Rig& rig) {
  g::IBuffer* b = rig.gd.create_buffer(3 * 32, g::kBufferVertex);
  if (!b) return nullptr;
  const float v[24] = {-1, -1, 0, 1, 1, 0, 0, 1, 1, -1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1};
  ByteView m = b->map();
  memcpy(m.data(), v, sizeof(v));
  b->unmap();
  return b;
}

bool all_pixels(g::IImage* image, uint32_t argb) {
  std::vector<uint32_t> pixels(kWidth * kHeight);
  if (!image->read_pixels(ArrayView<uint32_t>(pixels.data(), pixels.size()))) return false;
  for (uint32_t p : pixels)
    if (p != argb) return false;
  return true;
}

void test_info() {
  Rig rig;
  const g::DeviceInfo info = rig.gd.info();
  CHECK(info.kind == g::DeviceKind::Gpu && info.accelerated && strstr(info.name, "Mali-G") != nullptr);
  CHECK(info.max_push_constant_bytes == 480);
  CHECK((info.features & g::kFeatureInstancing) && (info.features & g::kFeatureLines) && (info.features & g::kFeatureMultipleTargets) &&
        (info.features & g::kFeatureAddressModes));
  CHECK(!(info.features & g::kFeatureBlendState) && !(info.features & g::kFeatureVertexFormats) && !(info.features & g::kFeatureCompute));
  CHECK(info.limits.vertex_attributes == 16 && info.limits.varyings == 16 && info.limits.texture_units == 16 && info.limits.color_targets == 8);
  CHECK(info.limits.vertex_buffers == 8 && rig.gd.max_image_dimension() == 4096 && rig.gd.buffers_in_place());
  CHECK(rig.gd.code_address() != 0 && rig.gd.arena_address() != 0 && rig.gd.heap_address() != 0);
  // No display engine.
  g::IImage* image = target(rig);
  CHECK(!rig.gd.present(image) && rig.gd.failure() == GdFailure::Unsupported);
}

void test_resources() {
  Rig rig;
  g::IBuffer* b = rig.gd.create_buffer(100, g::kBufferVertex | g::kBufferIndex);
  CHECK(b != nullptr && b->size() == 100 && b->map().size() == 100 && rig.gd.gpu_address(b) != 0);
  CHECK(rig.gd.create_buffer(0, g::kBufferVertex) == nullptr);
  CHECK(rig.gd.create_buffer(64, g::kBufferStorage) == nullptr);   // no compute
  rig.gd.destroy_buffer(b);
  CHECK(rig.gd.gpu_address(b) == 0);
  // Images: the colour formats and D32Float; one level, one sample, 2D.
  g::IImage* colour = target(rig);
  CHECK(colour != nullptr && rig.gd.gpu_address(colour) != 0 && colour->extent().width == kWidth);
  CHECK(target(rig, g::Format::R8G8B8A8Unorm, g::kImageColorAttachment | g::kImageSampled) != nullptr);
  CHECK(target(rig, g::Format::D32Float, g::kImageDepthAttachment) != nullptr);
  CHECK(target(rig, g::Format::D32Float, g::kImageDepthAttachment | g::kImageSampled) == nullptr);
  CHECK(target(rig, g::Format::R32G32B32A32Float) == nullptr);
  g::ImageDesc d;
  d.extent = {16, 16};
  d.mip_levels = 2;
  CHECK(rig.gd.create_image(d) == nullptr);
  d.mip_levels = 1;
  d.samples = 4;
  CHECK(rig.gd.create_image(d) == nullptr);
  d.samples = 1;
  d.extent = {5000, 4};
  CHECK(rig.gd.create_image(d) == nullptr);
  // Pixels round-trip in 0xAARRGGBB through both channel orders.
  g::IImage* rgba = target(rig, g::Format::R8G8B8A8Unorm, g::kImageSampled);
  std::vector<uint32_t> pixels(kWidth * kHeight, 0x80112233u);
  CHECK(rgba->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  std::vector<uint32_t> back(kWidth * kHeight);
  CHECK(rgba->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back[17] == 0x80112233u);
  CHECK(!rgba->write_pixels(ArrayView<const uint32_t>(pixels.data(), 3)));
  rig.gd.destroy_image(colour);
  CHECK(rig.gd.gpu_address(colour) == 0);
}

void test_shaders() {
  Rig rig;
  g::IShaderModule* vs = module(rig, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(rig, g::ShaderStage::Fragment, kFragment);
  CHECK(vs != nullptr && fs != nullptr && vs->stage() == g::ShaderStage::Vertex);
  CHECK(rig.gd.shader_address(vs) >= rig.gd.code_address() && rig.gd.shader_address(fs) > rig.gd.shader_address(vs));
  CHECK((rig.gd.shader_address(fs) & 127) == 0);
  // A vertex program that takes the viewport rows, one of the other stage, one that is not TGSI.
  CHECK(module(rig, g::ShaderStage::Vertex, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[30]\nADD OUT[0], IN[0], CONST[30]\nEND\n") == nullptr);
  CHECK(strstr(rig.gd.last_shader_message(), "CONST[30]") != nullptr);
  CHECK(module(rig, g::ShaderStage::Vertex, kFragment) == nullptr);
  CHECK(module(rig, g::ShaderStage::Fragment, "FRAG\nthis is not TGSI\nEND\n") == nullptr);
  // A varying beyond GENERIC[15].
  CHECK(module(rig, g::ShaderStage::Fragment, "FRAG\nDCL IN[0], GENERIC[20], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n") == nullptr);
  CHECK(rig.gd.failure() == GdFailure::Unsupported);
  g::ShaderModuleDesc compute;
  compute.stage = g::ShaderStage::Compute;
  compute.tgsi = "COMP\nEND\n";
  CHECK(rig.gd.create_shader_module(compute) == nullptr);
  // Pipelines: every input the program fetches needs an attribute; unsupported state is refused.
  g::GraphicsPipelineDesc p = pipeline_desc(vs, fs);
  CHECK(rig.gd.create_graphics_pipeline(p) != nullptr);
  p.attribute_count = 1;
  CHECK(rig.gd.create_graphics_pipeline(p) == nullptr);
  p = pipeline_desc(vs, fs);
  p.attributes[1].format = g::VertexFormat::Unorm8x4;
  CHECK(rig.gd.create_graphics_pipeline(p) == nullptr);
  p = pipeline_desc(vs, fs);
  p.stencil.enable = true;
  CHECK(rig.gd.create_graphics_pipeline(p) == nullptr);
  p = pipeline_desc(fs, fs);
  CHECK(rig.gd.create_graphics_pipeline(p) == nullptr);
  // A textured program needs its unit in texture_count.
  g::IShaderModule* tex = module(rig, g::ShaderStage::Fragment, kTextured);
  CHECK(tex != nullptr);
  p = pipeline_desc(vs, tex);
  p.texture_count = 1;
  CHECK(rig.gd.create_graphics_pipeline(p) == nullptr);
  p.texture_count = 2;
  CHECK(rig.gd.create_graphics_pipeline(p) != nullptr);
  // Two targets: the fragment program is compiled again; the module may then go while the pipeline lives.
  p = pipeline_desc(vs, fs);
  p.color_target_count = 2;
  g::IPipeline* two = rig.gd.create_graphics_pipeline(p);
  CHECK(two != nullptr && two->constant_bytes() == 480);
  rig.gd.destroy_shader_module(fs);
  CHECK(rig.gd.shader_address(fs) == 0);
}

struct Scene {
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* fs = nullptr;
  g::IPipeline* pipeline = nullptr;
  g::IBuffer* vertices = nullptr;
  g::IImage* colour = nullptr;
  explicit Scene(Rig& rig) {
    vs = module(rig, g::ShaderStage::Vertex, kVertex);
    fs = module(rig, g::ShaderStage::Fragment, kFragment);
    pipeline = vs && fs ? rig.gd.create_graphics_pipeline(pipeline_desc(vs, fs)) : nullptr;
    vertices = triangle(rig);
    colour = target(rig);
    if (!pipeline || !vertices || !colour) abort();
  }
};

void begin_clear(g::ICommandBuffer* c, g::IImage* colour, g::IImage* depth = nullptr) {
  g::RenderPassBegin pass;
  pass.color = colour;
  pass.depth = depth;
  pass.clear_color_value = {0.0f, 0.5f, 1.0f, 1.0f};
  c->begin_render_pass(pass);
}

void test_clear_pass() {
  Rig rig;
  Scene s(rig);
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  c->begin();
  begin_clear(c, s.colour);
  c->end_render_pass();
  CHECK(c->end());
  CHECK(rig.gd.submit(c));
  CHECK(rig.gd.failure() == GdFailure::None && rig.gd.passes_run() == 1 && rig.gd.chains_submitted() == 1);
  CHECK(rig.board.gpu.fragment_jobs() == 1 && rig.board.gpu.malloc_vertex_jobs() == 0);
  const FakeMaliValhallJmGpu::FragmentSeen f = rig.board.gpu.last_fragment();
  CHECK(f.width == kWidth && f.height == kHeight && f.tiler == 0 && f.unmodelled_targets == 0 && f.pixels_written == kWidth * kHeight);
  // 0.5 to UNORM8: 128 (0x80).
  CHECK(all_pixels(s.colour, 0xFF0080FFu));
  CHECK(rig.board.gpu.violations().empty());
  // A depth target cleared alongside: the D32 clear value lands in memory.
  g::IImage* depth = target(rig, g::Format::D32Float, g::kImageDepthAttachment);
  c->begin();
  begin_clear(c, s.colour, depth);
  c->end_render_pass();
  CHECK(rig.gd.submit(c));
  std::vector<float> z(kWidth * kHeight);
  CHECK(depth->read_depth_subresource(0, 0, ArrayView<float>(z.data(), z.size()), ArrayView<uint8_t>()) && z[0] == 1.0f && z[kWidth * kHeight - 1] == 1.0f);
  CHECK(rig.board.gpu.last_fragment().extension && rig.board.gpu.violations().empty());
}

void test_draws() {
  Rig rig;
  Scene s(rig);
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  const float constants[8] = {0, 0, 0, 0, 1, 1, 1, 1};
  c->begin();
  begin_clear(c, s.colour);
  c->bind_pipeline(s.pipeline);
  c->bind_vertex_buffer(s.vertices);
  c->push_constants(constants, sizeof(constants));
  c->draw(3);
  c->end_render_pass();
  CHECK(rig.gd.submit(c));
  CHECK(rig.gd.failure() == GdFailure::None && rig.gd.chains_submitted() == 2 && rig.gd.last_draws() == 1);
  CHECK(rig.board.gpu.malloc_vertex_jobs() == 1 && rig.board.gpu.fragment_jobs() == 1);
  FakeMaliValhallJmGpu::MallocVertexSeen m = rig.board.gpu.last_malloc_vertex();
  CHECK(m.draw_mode == desc::DrawMode::kTriangles && m.index_type == 0 && m.index_count == 3 && m.instance_count == 1 && m.base_vertex == 0);
  CHECK(m.secondary && m.attribute_stride != 0 && m.packet_stride == m.attribute_stride + 16);
  CHECK(m.scissor[0] == 0 && m.scissor[1] == 0 && m.scissor[2] == kWidth - 1 && m.scissor[3] == kHeight - 1);
  CHECK(m.position_shader != 0 && m.varying_shader == m.position_shader + 32 /* [1] for triangles, [2] the varying program */ && m.fragment_shader != 0 && m.blend_count == 1);
  CHECK(m.low_cull && m.high_cull);
  CHECK(rig.board.gpu.last_fragment().tiler == m.tiler && rig.gd.last_vertex_chain() != 0);
  CHECK(rig.board.gpu.violations().empty());

  // Indexed (16-bit) and instanced, a line list, a scissor and a viewport.
  g::IBuffer* indices = rig.gd.create_buffer(8, g::kBufferIndex);
  const uint16_t list[4] = {0, 1, 2, 0};
  memcpy(indices->map().data(), list, sizeof(list));
  indices->unmap();
  c->begin();
  begin_clear(c, s.colour);
  c->bind_pipeline(s.pipeline);
  c->bind_vertex_buffer(s.vertices);
  c->bind_index_buffer(indices, g::IndexType::Uint16, 2);
  c->set_scissor({4, 2, 10, 300});
  c->set_viewport({0, 0, 20, 12, 0, 1});
  c->draw_indexed(3, 0, 0, 5, 2);
  c->set_primitive_topology(g::PrimitiveTopology::LineList);
  c->draw(2, 1);
  c->end_render_pass();
  CHECK(rig.gd.submit(c));
  CHECK(rig.gd.last_draws() == 2 && rig.board.gpu.malloc_vertex_jobs() == 3);
  m = rig.board.gpu.last_malloc_vertex();
  CHECK(m.draw_mode == desc::DrawMode::kLines && m.index_type == 0 && m.index_count == 2 && m.base_vertex == 1);
  CHECK(m.scissor[0] == 4 && m.scissor[1] == 2 && m.scissor[2] == 13 && m.scissor[3] == kHeight - 1);
  CHECK(rig.board.gpu.violations().empty());

  // An index range past its buffer, a draw without a pipeline, a pass never ended.
  c->begin();
  begin_clear(c, s.colour);
  c->bind_pipeline(s.pipeline);
  c->bind_vertex_buffer(s.vertices);
  c->bind_index_buffer(indices, g::IndexType::Uint16, 2);
  c->draw_indexed(4);
  c->end_render_pass();
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadDraw && rig.gd.last_submit_failure() != 0);
  c->begin();
  begin_clear(c, s.colour);
  c->draw(3);
  c->end_render_pass();
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadDraw);
  c->begin();
  begin_clear(c, s.colour);
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadPass);
  // A vertex buffer the pipeline reads is missing.
  c->begin();
  begin_clear(c, s.colour);
  c->bind_pipeline(s.pipeline);
  c->draw(3);
  c->end_render_pass();
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadDraw);
  // A depth target of another size.
  g::ImageDesc d;
  d.extent = {8, 8};
  d.format = g::Format::D32Float;
  d.usage = g::kImageDepthAttachment;
  g::IImage* small = rig.gd.create_image(d);
  c->begin();
  begin_clear(c, s.colour, small);
  c->end_render_pass();
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadPass);
  // A command buffer of no device.
  g::CommandRecorder foreign(rig.board.arena);
  CHECK(!rig.gd.submit(&foreign) && rig.gd.failure() == GdFailure::NotRecorded);
}

void test_textures() {
  Rig rig;
  Scene s(rig);
  g::IShaderModule* tex = module(rig, g::ShaderStage::Fragment, kTextured);
  g::GraphicsPipelineDesc p = pipeline_desc(s.vs, tex);
  p.texture_count = 2;
  g::IPipeline* pipe = rig.gd.create_graphics_pipeline(p);
  g::ImageDesc i;
  i.extent = {16, 16};
  i.usage = g::kImageSampled;
  g::IImage* picture = rig.gd.create_image(i);
  CHECK(pipe != nullptr && picture != nullptr);
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Linear;
  sampler.address_u = g::AddressMode::ClampToBorder;
  sampler.border = g::BorderColor::OpaqueWhite;
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  c->begin();
  begin_clear(c, s.colour);
  c->bind_pipeline(pipe);
  c->bind_vertex_buffer(s.vertices);
  c->bind_texture(1, picture, sampler);
  c->draw(3);
  c->end_render_pass();
  CHECK(rig.gd.submit(c));
  CHECK(rig.board.gpu.violations().empty() && rig.board.gpu.malloc_vertex_jobs() == 1);
  // The unit unbound, a compare sampler, a target sampled in its own pass.
  c->begin();
  begin_clear(c, s.colour);
  c->bind_pipeline(pipe);
  c->bind_vertex_buffer(s.vertices);
  c->draw(3);
  c->end_render_pass();
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::TextureRefused);
  sampler.compare = g::CompareOp::Less;
  c->begin();
  begin_clear(c, s.colour);
  c->bind_pipeline(pipe);
  c->bind_vertex_buffer(s.vertices);
  c->bind_texture(1, picture, sampler);
  c->draw(3);
  c->end_render_pass();
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::TextureRefused);
  g::IImage* both = target(rig, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImageSampled);
  c->begin();
  begin_clear(c, both);
  c->bind_pipeline(pipe);
  c->bind_vertex_buffer(s.vertices);
  c->bind_texture(1, both, g::SamplerDesc());
  c->draw(3);
  c->end_render_pass();
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::TextureRefused);
}

void test_loaded_pass() {
  Rig rig;
  Scene s(rig);
  // Fill the target, then draw into it without clearing: the colour preload frame shader (pre-frame 0, Intersect) and the depth preload.
  std::vector<uint32_t> pixels(kWidth * kHeight, 0xFF336699u);
  CHECK(s.colour->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  g::IImage* depth = target(rig, g::Format::D32Float, g::kImageDepthAttachment);
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  c->begin();
  g::RenderPassBegin pass;
  pass.color = s.colour;
  pass.depth = depth;
  pass.clear_color = false;
  pass.clear_depth = false;
  c->begin_render_pass(pass);
  c->bind_pipeline(s.pipeline);
  c->bind_vertex_buffer(s.vertices);
  c->draw(3);
  c->end_render_pass();
  CHECK(rig.gd.submit(c));
  const FakeMaliValhallJmGpu::FragmentSeen f = rig.board.gpu.last_fragment();
  CHECK(f.pre_frame[0] == desc::PrePostFrameShaderMode::kIntersect && f.pre_frame[1] == 0 && f.post_frame == 0 && f.frame_shaders_checked == 1);
  CHECK(f.frame_shader_dcds != 0 && f.extension);
  // Nothing was cleared: the pixels are still the ones written (the model runs no Intersect shader and writes no clean tile back).
  CHECK(all_pixels(s.colour, 0xFF336699u));
  CHECK(rig.board.gpu.violations().empty());
  // Several targets: the preload program for two is compiled once and reused.
  g::IImage* second = target(rig);
  g::GraphicsPipelineDesc p = pipeline_desc(s.vs, s.fs);
  p.color_target_count = 2;
  g::IPipeline* two = rig.gd.create_graphics_pipeline(p);
  for (int round = 0; round < 2; ++round) {
    c->begin();
    g::RenderPassBegin both;
    both.color = s.colour;
    both.extra_colors[0] = second;
    both.clear_color = false;
    c->begin_render_pass(both);
    c->bind_pipeline(two);
    c->bind_vertex_buffer(s.vertices);
    c->draw(3);
    c->end_render_pass();
    CHECK(rig.gd.submit(c));
    CHECK(rig.board.gpu.last_fragment().render_targets == 2);
  }
  // A pipeline with two targets in a pass with one.
  c->begin();
  begin_clear(c, s.colour);
  c->bind_pipeline(two);
  c->bind_vertex_buffer(s.vertices);
  c->draw(3);
  c->end_render_pass();
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadDraw);
  // A gap in the targets.
  c->begin();
  g::RenderPassBegin gap;
  gap.color = s.colour;
  gap.extra_colors[1] = second;
  c->begin_render_pass(gap);
  c->end_render_pass();
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadPass);
  CHECK(rig.board.gpu.violations().empty());
}

void test_job_failure() {
  Rig rig;
  Scene s(rig);
  // The colour image goes away under a recorded pass: submit() finds no image of the device and refuses the pass before any job is made.
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  c->begin();
  begin_clear(c, s.colour);
  c->end_render_pass();
  rig.gd.destroy_image(s.colour);
  CHECK(!rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadPass);
  // A device that never started cannot initialise.
  FakeMaliValhallJmBoard board;
  MaliValhallJmDevice idle(board.arena);
  MaliValhallJmGraphicsDevice gd(board.arena, idle);
  CHECK(!gd.initialize() && !gd.ready() && gd.create_buffer(64, g::kBufferVertex) == nullptr);
}

}  // namespace

int main() {
  test_info();
  test_resources();
  test_shaders();
  test_clear_pass();
  test_draws();
  test_textures();
  test_loaded_pass();
  test_job_failure();
  if (g_failed) {
    printf("MaliValhallJmGraphicsDeviceTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliValhallJmGraphicsDeviceTest: all passed\n");
  return 0;
}
