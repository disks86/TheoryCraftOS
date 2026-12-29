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
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <optional>
#include <vector>
#include "FakeMaliValhallJmBoard.hpp"
#include "FakeMaliValhallJmShading.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGraphicsDevice.hpp"

using namespace hardware::mali_valhall_jm;
using drivertest::FakeMaliValhallJmBoard;
using drivertest::FakeMaliValhallJmGpu;
using drivertest::FakeMaliValhallJmShading;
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
    const GpuId& id = device.identity().id;
    shading.emplace(board.gpu, static_cast<uint8_t>(id.arch_major << 4 | (id.arch_minor & 0xF)));
  }
  // Runs the compiled programs and rasterizes (FakeMaliValhallJmShading.hpp).
  std::optional<FakeMaliValhallJmShading> shading;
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
// Two colour outputs: the scaled colour to target 0, the plain colour to target 1.
const char* kTwoOutputs = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR[0]
DCL OUT[1], COLOR[1]
DCL CONST[1]
MUL OUT[0], IN[0], CONST[1]
MOV OUT[1], IN[0]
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

// Prints what the models reported (a failed check says only that they reported something).
bool no_violations(Rig& rig) {
  const std::vector<std::string> v = rig.board.gpu.violations();
  for (const std::string& text : v) printf("  model: %s\n", text.c_str());
  return v.empty();
}

bool all_pixels(g::IImage* image, uint32_t argb) {
  std::vector<uint32_t> pixels(kWidth * kHeight);
  if (!image->read_pixels(ArrayView<uint32_t>(pixels.data(), pixels.size()))) return false;
  for (uint32_t p : pixels)
    if (p != argb) return false;
  return true;
}

// ---- Drawn pixels: the compiled programs run on the shading model (FakeMaliValhallJmShading.hpp), checked against a CPU reference.

// A triangle in framebuffer coordinates with a colour per vertex (w = 1, so screen-space barycentrics are the interpolation weights).
struct RefTriangle {
  float p[3][2];
  float c[3][4];
};
// 1: the pixel centre is clearly inside (every weight above `margin`), -1 clearly outside, 0 too close to an edge to say.
int classify(const RefTriangle& t, uint32_t x, uint32_t y, float (&b)[3], float margin = 0.02f) {
  const float px = x + 0.5f, py = y + 0.5f;
  const float area = (t.p[1][0] - t.p[0][0]) * (t.p[2][1] - t.p[0][1]) - (t.p[2][0] - t.p[0][0]) * (t.p[1][1] - t.p[0][1]);
  for (uint32_t i = 0; i < 3; ++i) {
    const float* a = t.p[(i + 1) % 3];
    const float* c = t.p[(i + 2) % 3];
    b[i] = ((c[0] - a[0]) * (py - a[1]) - (c[1] - a[1]) * (px - a[0])) / area;
  }
  if (b[0] > margin && b[1] > margin && b[2] > margin) return 1;
  if (b[0] < -margin || b[1] < -margin || b[2] < -margin) return -1;
  return 0;
}
uint32_t argb_of(const float (&rgba)[4]) {
  uint32_t v = 0;
  const uint32_t order[4] = {3, 0, 1, 2};   // A, R, G, B from the top byte down
  for (uint32_t k = 0; k < 4; ++k) {
    const float f = rgba[order[k]] < 0 ? 0 : rgba[order[k]] > 1 ? 1 : rgba[order[k]];
    v = (v << 8) | static_cast<uint32_t>(f * 255.0f + 0.5f);
  }
  return v;
}
bool near(uint32_t got, uint32_t want, uint32_t tolerance = 2) {
  for (uint32_t s = 0; s < 32; s += 8) {
    const int32_t a = static_cast<int32_t>((got >> s) & 0xFF), b = static_cast<int32_t>((want >> s) & 0xFF);
    if ((a > b ? a - b : b - a) > static_cast<int32_t>(tolerance)) return false;
  }
  return true;
}
std::vector<uint32_t> pixels_of(g::IImage* image) {
  std::vector<uint32_t> pixels(image->extent().width * image->extent().height);
  if (!image->read_pixels(ArrayView<uint32_t>(pixels.data(), pixels.size()))) pixels.clear();
  return pixels;
}
// Every pixel clearly inside `t` has the interpolated colour (times `scale`, blended by `blend` when given), every pixel clearly outside `outside`,
// and pixels outside the rectangle [x0, x1] x [y0, y1] are `outside` too. Counts the pixels it checked inside.
uint32_t check_triangle(g::IImage* image, const RefTriangle& t, uint32_t outside, const float (&scale)[4] = {1, 1, 1, 1},
                        uint32_t x0 = 0, uint32_t y0 = 0, uint32_t x1 = 0xFFFF, uint32_t y1 = 0xFFFF,
                        uint32_t (*blend)(const float (&src)[4], uint32_t dst) = nullptr) {
  const std::vector<uint32_t> pixels = pixels_of(image);
  if (pixels.empty()) return 0;
  uint32_t inside = 0, bad = 0;
  for (uint32_t y = 0; y < kHeight; ++y)
    for (uint32_t x = 0; x < kWidth; ++x) {
      float b[3];
      const int where = x < x0 || x > x1 || y < y0 || y > y1 ? -1 : classify(t, x, y, b);
      const uint32_t got = pixels[y * kWidth + x];
      if (where == 0) continue;
      uint32_t want = outside;
      if (where > 0) {
        float rgba[4];
        for (uint32_t c = 0; c < 4; ++c) rgba[c] = (b[0] * t.c[0][c] + b[1] * t.c[1][c] + b[2] * t.c[2][c]) * scale[c];
        want = blend ? blend(rgba, outside) : argb_of(rgba);
        ++inside;
      }
      if (!near(got, want)) {
        if (bad++ < 4) printf("  pixel (%u, %u) = %08x, want %08x\n", x, y, got, want);
      }
    }
  return bad == 0 ? inside : 0;
}
// The Scene's triangle: NDC (-1, -1), (1, -1), (0, 1) with red, green and blue; on screen (+y down) clockwise.
RefTriangle scene_triangle(float width = kWidth, float height = kHeight, float x = 0, float y = 0) {
  RefTriangle t = {{{x, y}, {x + width, y}, {x + width / 2, y + height}}, {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}}};
  return t;
}
constexpr uint32_t kClear = 0xFF0080FFu;   // the clear colour (0, 0.5, 1, 1)
const float kOnes[8] = {0, 0, 0, 0, 1, 1, 1, 1};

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
  CHECK(no_violations(rig));
  // A depth target cleared alongside: the D32 clear value lands in memory.
  g::IImage* depth = target(rig, g::Format::D32Float, g::kImageDepthAttachment);
  c->begin();
  begin_clear(c, s.colour, depth);
  c->end_render_pass();
  CHECK(rig.gd.submit(c));
  std::vector<float> z(kWidth * kHeight);
  CHECK(depth->read_depth_subresource(0, 0, ArrayView<float>(z.data(), z.size()), ArrayView<uint8_t>()) && z[0] == 1.0f && z[kWidth * kHeight - 1] == 1.0f);
  CHECK(rig.board.gpu.last_fragment().extension && no_violations(rig));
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
  CHECK(no_violations(rig));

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
  CHECK(no_violations(rig));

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
  CHECK(no_violations(rig) && rig.board.gpu.malloc_vertex_jobs() == 1);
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
  // Nothing was cleared: the compiled colour preload (Intersect: the tiles the triangle reaches) read the target back, the triangle (no push
  // constants: colour times 0, transparent black) was drawn over it, and the pixels outside the triangle are still the ones written.
  const float zero[4] = {0, 0, 0, 0};
  CHECK(check_triangle(s.colour, scene_triangle(), 0xFF336699u, zero) > 300);
  CHECK(rig.shading->stats().frame_shader_pixels > 0 && rig.shading->stats().frame_shader_pixels <= kWidth * kHeight);
  CHECK(no_violations(rig));
  // Several targets: the preload program for two is compiled once and reused.
  g::IImage* second = target(rig);
  std::vector<uint32_t> other(kWidth * kHeight, 0xFF112233u);
  CHECK(second->write_pixels(ArrayView<const uint32_t>(other.data(), other.size())));
  CHECK(s.colour->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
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
    // The program writes COLOR[0] only: target 0 gets the triangle, target 1 (no BLEND for it) keeps what was there.
    CHECK(check_triangle(s.colour, scene_triangle(), 0xFF336699u, zero) > 300);
    CHECK(all_pixels(second, 0xFF112233u));
  }
  // A program with two outputs: each target gets its own colour, and keeps its contents outside the triangle.
  g::IShaderModule* two_outputs = module(rig, g::ShaderStage::Fragment, kTwoOutputs);
  p = pipeline_desc(s.vs, two_outputs);
  p.color_target_count = 2;
  g::IPipeline* both_written = two_outputs ? rig.gd.create_graphics_pipeline(p) : nullptr;
  CHECK(both_written != nullptr);
  if (both_written) {
    c->begin();
    g::RenderPassBegin both;
    both.color = s.colour;
    both.extra_colors[0] = second;
    both.clear_color = false;
    c->begin_render_pass(both);
    c->bind_pipeline(both_written);
    c->bind_vertex_buffer(s.vertices);
    const float constants[8] = {0, 0, 0, 0, 0.5f, 0.5f, 0.5f, 0.5f};
    c->push_constants(constants, sizeof(constants));
    c->draw(3);
    c->end_render_pass();
    CHECK(rig.gd.submit(c));
    const float half[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    CHECK(check_triangle(s.colour, scene_triangle(), 0xFF336699u, half) > 300);
    CHECK(check_triangle(second, scene_triangle(), 0xFF112233u) > 300);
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
  CHECK(no_violations(rig));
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

void draw_scene(Rig& rig, g::IPipeline* pipeline, g::IBuffer* vertices, g::IImage* colour, const float* constants, uint32_t bytes,
                void (*state)(g::ICommandBuffer*) = nullptr) {
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  c->begin();
  begin_clear(c, colour);
  c->bind_pipeline(pipeline);
  c->bind_vertex_buffer(vertices);
  if (state) state(c);
  c->push_constants(constants, bytes);
  c->draw(3);
  c->end_render_pass();
  CHECK(rig.gd.submit(c));
  rig.gd.destroy_command_buffer(c);
}

void test_drawn_triangle() {
  Rig rig;
  Scene s(rig);
  draw_scene(rig, s.pipeline, s.vertices, s.colour, kOnes, sizeof(kOnes));
  const FakeMaliValhallJmShading::Stats st = rig.shading->stats();
  CHECK(st.vertices == 3 && st.varying_runs == 3 && st.triangles == 1 && st.culled == 0 && st.fragments > 0 && st.blends == st.fragments);
  // The colours interpolated across the triangle, the clear colour around it: the viewport transform of the vertex program put NDC on the
  // pixels, the varying program's colours reached the fragment program, and BLEND wrote them through the B8G8R8A8 target's swizzle.
  CHECK(check_triangle(s.colour, scene_triangle(), kClear) > 300);
  CHECK(no_violations(rig) && rig.board.gpu.last_fragment().unmodelled_targets == 0);
  // The push constants reach both programs: an offset of the position (x + 0.5 in NDC: 10 pixels right) and a scale of the colour.
  const float shifted[8] = {0.5f, 0, 0, 0, 0.5f, 1, 1, 1};
  draw_scene(rig, s.pipeline, s.vertices, s.colour, shifted, sizeof(shifted));
  const float half_red[4] = {0.5f, 1, 1, 1};
  CHECK(check_triangle(s.colour, scene_triangle(kWidth, kHeight, 10, 0), kClear, half_red) > 300);
  // Indexed and instanced: the same triangle from 16-bit indices, twice.
  g::IBuffer* indices = rig.gd.create_buffer(8, g::kBufferIndex);
  const uint16_t list[4] = {2, 0, 1, 0};
  memcpy(indices->map().data(), list, sizeof(list));
  indices->unmap();
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  c->begin();
  begin_clear(c, s.colour);
  c->bind_pipeline(s.pipeline);
  c->bind_vertex_buffer(s.vertices);
  c->bind_index_buffer(indices, g::IndexType::Uint16, 0);
  c->push_constants(kOnes, sizeof(kOnes));
  c->draw_indexed(3, 0, 0, 2, 0);
  c->end_render_pass();
  const uint64_t before = rig.shading->stats().triangles;
  CHECK(rig.gd.submit(c));
  CHECK(rig.shading->stats().triangles == before + 2);
  CHECK(check_triangle(s.colour, scene_triangle(), kClear) > 300);
  CHECK(no_violations(rig));
}

void test_drawn_state() {
  Rig rig;
  Scene s(rig);
  // Culling: the triangle is clockwise on screen, so with counter-clockwise front faces it is a back face.
  g::GraphicsPipelineDesc p = pipeline_desc(s.vs, s.fs);
  p.cull_mode = g::CullMode::Back;
  g::IPipeline* back = rig.gd.create_graphics_pipeline(p);
  p.cull_mode = g::CullMode::Front;
  g::IPipeline* front = rig.gd.create_graphics_pipeline(p);
  p.front_face = g::FrontFace::Clockwise;
  g::IPipeline* front_cw = rig.gd.create_graphics_pipeline(p);
  CHECK(back && front && front_cw);
  draw_scene(rig, back, s.vertices, s.colour, kOnes, sizeof(kOnes));
  CHECK(rig.shading->stats().culled == 1 && all_pixels(s.colour, kClear));
  draw_scene(rig, front, s.vertices, s.colour, kOnes, sizeof(kOnes));
  CHECK(rig.shading->stats().culled == 1 && check_triangle(s.colour, scene_triangle(), kClear) > 300);
  draw_scene(rig, front_cw, s.vertices, s.colour, kOnes, sizeof(kOnes));
  CHECK(rig.shading->stats().culled == 2 && all_pixels(s.colour, kClear));
  // A viewport: the triangle lands in the top-left 20 x 12 pixels.
  draw_scene(rig, s.pipeline, s.vertices, s.colour, kOnes, sizeof(kOnes), [](g::ICommandBuffer* c) { c->set_viewport({0, 0, 20, 12, 0, 1}); });
  CHECK(check_triangle(s.colour, scene_triangle(20, 12), kClear) > 60);
  // A viewport with an offset.
  draw_scene(rig, s.pipeline, s.vertices, s.colour, kOnes, sizeof(kOnes), [](g::ICommandBuffer* c) { c->set_viewport({16, 8, 24, 16, 0, 1}); });
  CHECK(check_triangle(s.colour, scene_triangle(24, 16, 16, 8), kClear) > 100);
  // A scissor: pixels outside x 4..13, y 2..23 keep the clear colour.
  draw_scene(rig, s.pipeline, s.vertices, s.colour, kOnes, sizeof(kOnes), [](g::ICommandBuffer* c) { c->set_scissor({4, 2, 10, 300}); });
  CHECK(check_triangle(s.colour, scene_triangle(), kClear, {1, 1, 1, 1}, 4, 2, 13, kHeight - 1) > 50);
  CHECK(no_violations(rig));
}

uint32_t source_over(const float (&src)[4], uint32_t dst) {
  float out[4];
  const float d[4] = {((dst >> 16) & 0xFF) / 255.0f, ((dst >> 8) & 0xFF) / 255.0f, (dst & 0xFF) / 255.0f, (dst >> 24) / 255.0f};
  for (uint32_t c = 0; c < 4; ++c) out[c] = src[c] * src[3] + d[c] * (1 - src[3]);
  return argb_of(out);
}

void test_drawn_depth_and_blend() {
  Rig rig;
  Scene s(rig);
  g::IImage* depth = target(rig, g::Format::D32Float, g::kImageDepthAttachment);
  g::GraphicsPipelineDesc p = pipeline_desc(s.vs, s.fs);
  p.depth_test = true;
  p.depth_write = true;
  g::IPipeline* tested = rig.gd.create_graphics_pipeline(p);
  CHECK(tested != nullptr);
  // Two draws of the triangle at depth 0.5 (white) and 0.25 (black), in both orders: the nearer one is left (LessEqual), and its depth is stored.
  const float far_white[8] = {0, 0, 0.5f, 0, 1, 1, 1, 1}, near_black[8] = {0, 0, 0.25f, 0, 0, 0, 0, 1};
  for (int order = 0; order < 2; ++order) {
    g::ICommandBuffer* c = rig.gd.create_command_buffer();
    c->begin();
    g::RenderPassBegin pass;
    pass.color = s.colour;
    pass.depth = depth;
    pass.clear_color_value = {0.0f, 0.5f, 1.0f, 1.0f};
    c->begin_render_pass(pass);
    c->bind_pipeline(tested);
    c->bind_vertex_buffer(s.vertices);
    c->push_constants(order == 0 ? far_white : near_black, sizeof(far_white));
    c->draw(3);
    c->push_constants(order == 0 ? near_black : far_white, sizeof(far_white));
    c->draw(3);
    c->end_render_pass();
    CHECK(rig.gd.submit(c));
    const float black[4] = {0, 0, 0, 1};
    CHECK(check_triangle(s.colour, scene_triangle(), kClear, black) > 300);
    std::vector<float> z(kWidth * kHeight);
    CHECK(depth->read_depth_subresource(0, 0, ArrayView<float>(z.data(), z.size()), ArrayView<uint8_t>()));
    CHECK(z[23 * kWidth + 39] == 1.0f && z[23 * kWidth + 0] == 1.0f);   // outside the triangle: the clear depth
    CHECK(fabsf(z[2 * kWidth + 20] - 0.25f) < 1e-6f && fabsf(z[20 * kWidth + 20] - 0.25f) < 1e-6f);
  }
  CHECK(rig.shading->stats().depth_failed > 300);
  // Source-over blending: the colours with alpha 0.5 over the clear colour.
  p = pipeline_desc(s.vs, s.fs);
  p.alpha_blend = true;
  g::IPipeline* blended = rig.gd.create_graphics_pipeline(p);
  const float half_alpha[8] = {0, 0, 0, 0, 1, 1, 1, 0.5f};
  draw_scene(rig, blended, s.vertices, s.colour, half_alpha, sizeof(half_alpha));
  const float scale[4] = {1, 1, 1, 0.5f};
  CHECK(check_triangle(s.colour, scene_triangle(), kClear, scale, 0, 0, 0xFFFF, 0xFFFF, source_over) > 300);
  CHECK(no_violations(rig) && rig.board.gpu.last_fragment().unmodelled_targets == 0);
}

void test_drawn_texture() {
  Rig rig;
  Scene s(rig);
  g::IShaderModule* tex = module(rig, g::ShaderStage::Fragment, kTextured);
  g::GraphicsPipelineDesc p = pipeline_desc(s.vs, tex);
  p.texture_count = 2;
  g::IPipeline* pipe = rig.gd.create_graphics_pipeline(p);
  // A 16 x 16 picture, every texel different, in both channel orders.
  for (const g::Format format : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
    g::ImageDesc i;
    i.extent = {16, 16};
    i.format = format;
    i.usage = g::kImageSampled;
    g::IImage* picture = rig.gd.create_image(i);
    std::vector<uint32_t> texels(256);
    for (uint32_t y = 0; y < 16; ++y)
      for (uint32_t x = 0; x < 16; ++x) texels[y * 16 + x] = 0xFF000000u | (x * 16) << 16 | (y * 16) << 8 | (x * 7 + y * 3);
    CHECK(pipe && picture && picture->write_pixels(ArrayView<const uint32_t>(texels.data(), texels.size())));
    // A quad over the whole target with texture coordinates 0..1 in the second attribute.
    g::IBuffer* quad = rig.gd.create_buffer(6 * 32, g::kBufferVertex);
    const float v[48] = {-1, -1, 0, 1, 0, 0, 0, 1, 1, -1, 0, 1, 1, 0, 0, 1, -1, 1, 0, 1, 0, 1, 0, 1,
                         1, -1, 0, 1, 1, 0, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1, -1, 1, 0, 1, 0, 1, 0, 1};
    memcpy(quad->map().data(), v, sizeof(v));
    quad->unmap();
    g::ICommandBuffer* c = rig.gd.create_command_buffer();
    c->begin();
    begin_clear(c, s.colour);
    c->bind_pipeline(pipe);
    c->bind_vertex_buffer(quad);
    c->bind_texture(1, picture, g::SamplerDesc());   // nearest, repeat
    c->draw(6);
    c->end_render_pass();
    CHECK(rig.gd.submit(c));
    const std::vector<uint32_t> got = pixels_of(s.colour);
    uint32_t checked = 0, bad = 0;
    for (uint32_t y = 0; y < kHeight && !got.empty(); ++y)
      for (uint32_t x = 0; x < kWidth; ++x) {
        const float u = (x + 0.5f) / kWidth * 16, w = (y + 0.5f) / kHeight * 16;
        const float fu = u - floorf(u), fw = w - floorf(w);
        if (fu < 0.02f || fu > 0.98f || fw < 0.02f || fw > 0.98f) continue;   // (on a texel border)
        float b[3];
        if (classify(RefTriangle{{{0, 0}, {40, 0}, {0, 24}}, {}}, x, y, b, 0.002f) == 0 ||
            classify(RefTriangle{{{40, 0}, {40, 24}, {0, 24}}, {}}, x, y, b, 0.002f) == 0) {
          continue;   // (on the diagonal)
        }
        const uint32_t want = texels[static_cast<uint32_t>(w) * 16 + static_cast<uint32_t>(u)];
        ++checked;
        if (!near(got[y * kWidth + x], want, 0) && bad++ < 4) printf("  texel at (%u, %u) = %08x, want %08x\n", x, y, got[y * kWidth + x], want);
      }
    CHECK(checked > 400 && bad == 0);
    // Bilinear filtering with clamp to the edge: the centre of the target lies on the corner of four texels, so it is their average.
    g::SamplerDesc linear;
    linear.filter = g::Filter::Linear;
    linear.address_u = linear.address_v = g::AddressMode::ClampToEdge;
    c->begin();
    begin_clear(c, s.colour);
    c->bind_pipeline(pipe);
    c->bind_vertex_buffer(quad);
    c->bind_texture(1, picture, linear);
    c->draw(6);
    c->end_render_pass();
    CHECK(rig.gd.submit(c));
    const std::vector<uint32_t> filtered = pixels_of(s.colour);
    // Pixel (0, 0): u = 0.2 texels, inside the clamped half texel: texel (0, 0) alone. Pixel (39, 23): texel (15, 15).
    CHECK(!filtered.empty() && near(filtered[0], texels[0], 1) && near(filtered[23 * kWidth + 39], texels[255], 1));
    // Pixel (2, 0): u = 1.0 texel = halfway between texels 0 and 1 in x (red 0 and 16), v = 0.33 (clamped: row 0).
    CHECK(!filtered.empty() && near(filtered[2], 0xFF080000u | (texels[0] & 0xFF00) | ((texels[0] & 0xFF) + (texels[1] & 0xFF) + 1) / 2, 1));
    rig.gd.destroy_command_buffer(c);
  }
  CHECK(no_violations(rig));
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
  test_drawn_triangle();
  test_drawn_state();
  test_drawn_depth_and_blend();
  test_drawn_texture();
  test_job_failure();
  if (g_failed) {
    printf("MaliValhallJmGraphicsDeviceTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliValhallJmGraphicsDeviceTest: all passed\n");
  return 0;
}
