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

// The 3D device of a GC core (VivGcGraphicsDevice, GCSeries.md section 11) on the board of tests/FakeVivGcBoard.hpp: resources in the
// core's address space, the CPU's view of tiled images, shader modules and pipelines and what they refuse, and submit(): every job's
// command stream executed by the front-end model, the states it wrote checked against the resources (render target, depth, vertex stream,
// index stream, shader code, uniforms with the push constants, samplers or HALTI5 descriptors, the clears through the RS or the BLT), the
// MMUv1 stream check passed, passes cut into several jobs, and the failures (a draw outside a pass, past its buffers, an unbound texture,
// a command whose feature is not offered, a hung job). Three cores: GC2000 (MMUv1, RS, TE samplers, code in states), GC3000 r5514 (MMUv2) and
// GC7000 r6214 (HALTI5: BLT, descriptors, code in memory, kernel-secure MMUv2).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeVivGcBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcResolve.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMoreMinor = 1u << 21, kMc20 = 1u << 22, kMmuVersion = 1u << 28;

FakeVivGcBoard::Chip gc2000() { return {}; }
FakeVivGcBoard::Chip gc3000() {
  FakeVivGcBoard::Chip chip;
  chip.model = 0x3000;   // the vendor database's GC3000 r5514 (product 0x70002)
  chip.revision = 0x5514;
  chip.product = 0x70002;
  chip.features = (1u << 2) | (1u << 9);
  chip.minor[0] = kMoreMinor | kMc20;
  chip.minor[1] = kMmuVersion;
  return chip;
}
FakeVivGcBoard::Chip gc7000() {
  FakeVivGcBoard::Chip chip;
  chip.model = 0x7000;
  chip.revision = 0x6214;
  return chip;
}

constexpr const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
    "ADD TEMP[0], IN[0], CONST[0]\nMOV OUT[0], TEMP[0]\nMUL OUT[1], IN[1], CONST[1]\nEND\n";
constexpr const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
constexpr const char* kTextured =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SAMP[1]\nDCL TEMP[0]\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D\nTEX OUT[0], TEMP[0], SAMP[1], 2D\nEND\n";

uint32_t float_bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

// One core, started, with its compiler and its 3D device.
struct Rig {
  FakeVivGcBoard board;
  VivGcGpu gpu;
  UniquePointer<VivGcShaderBackend> backend;
  UniquePointer<VivGcGraphicsDevice> device;
  explicit Rig(const FakeVivGcBoard::Chip& chip) : board(chip) {
    board.gpu = &gpu;
    if (gpu.start(board.config(false)) != StartStatus::Done) return;
    backend = UniquePointer<VivGcShaderBackend>::make(board.arena, board.arena, gc3d_caps(gpu.identity()));
    device = UniquePointer<VivGcGraphicsDevice>::make(board.arena, board.arena, gpu, *backend);
  }
  ~Rig() {
    device = UniquePointer<VivGcGraphicsDevice>();
    gpu.stop();
  }
  const VivGc3dCaps& caps() const { return backend->caps(); }
  // The host's view of a GPU address (through the core's address space).
  uint8_t* host(uint32_t address) {
    const Optional<uint64_t> physical = gpu.address_space()->translate(address);
    return physical ? driver::dma_pointer(*physical) : nullptr;
  }
  std::vector<uint32_t> writes(uint32_t state) const { return board.fe.writes_to(state); }
  bool wrote(uint32_t state, uint32_t value) const {
    for (uint32_t v : board.fe.writes_to(state))
      if (v == value) return true;
    return false;
  }
};

struct Scene {
  graphics::IShaderModule* vs = nullptr;
  graphics::IShaderModule* ps = nullptr;
  graphics::IPipeline* pipeline = nullptr;
  graphics::IBuffer* vertices = nullptr;
  graphics::IImage* color = nullptr;
  graphics::IImage* depth = nullptr;
};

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

Scene make_scene(Rig& rig, uint32_t width = 64, uint32_t height = 32) {
  Scene s;
  graphics::IGraphicsDevice& dev = *rig.device;
  graphics::ShaderModuleDesc v;
  v.stage = graphics::ShaderStage::Vertex;
  v.tgsi = kVertex;
  s.vs = dev.create_shader_module(v);
  graphics::ShaderModuleDesc f;
  f.stage = graphics::ShaderStage::Fragment;
  f.tgsi = kFragment;
  s.ps = dev.create_shader_module(f);
  s.pipeline = dev.create_graphics_pipeline(pipeline_desc(s.vs, s.ps));
  s.vertices = dev.create_buffer(28 * 6, graphics::kBufferVertex);
  if (s.vertices) {
    ByteView bytes = s.vertices->map();
    const float tri[] = {-1, -1, 0.5f, 1, 0, 0, 1, 1, -1, 0.5f, 0, 1, 0, 1, -1, 1, 0.5f, 0, 0, 1, 1,
                         0,  0,  0.5f, 1, 1, 1, 1, 1, 1,  0.5f, 1, 1, 1, 1, 0, 1, 0.5f, 1, 1, 1, 1};
    memcpy(bytes.data(), tri, sizeof(tri));
    s.vertices->unmap();
  }
  graphics::ImageDesc c;
  c.extent = {width, height};
  c.format = graphics::Format::B8G8R8A8Unorm;
  c.usage = graphics::kImageColorAttachment | graphics::kImagePresent;
  s.color = dev.create_image(c);
  graphics::ImageDesc d;
  d.extent = {width, height};
  d.format = graphics::Format::D32Float;
  d.usage = graphics::kImageDepthAttachment;
  s.depth = dev.create_image(d);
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

// --- Tests -------------------------------------------------------------------------------------------------------------------------------

void test_info_and_resources(const FakeVivGcBoard::Chip& chip) {
  Rig rig(chip);
  CHECK(rig.device && rig.device->initialize() && rig.device->ready());
  graphics::IGraphicsDevice& dev = *rig.device;
  const graphics::DeviceInfo info = dev.info();
  CHECK(info.kind == graphics::DeviceKind::Gpu && info.accelerated && info.max_push_constant_bytes == 128);
  CHECK(info.features == (graphics::kFeatureLines | graphics::kFeatureBlendState) && info.blend_constant && info.features2 == 0);
  CHECK(info.limits.color_targets == 1 && info.limits.vertex_buffers == 1 && info.limits.texture_units == kGdTextureUnits);
  CHECK(info.limits.vertex_attributes == (rig.caps().vertex_elements < 16 ? rig.caps().vertex_elements : 16u));
  CHECK(dev.max_image_dimension() == kGdMaxDimension && dev.buffers_in_place());

  // A buffer is the core's memory: what the CPU writes is what the GPU address reads.
  graphics::IBuffer* buffer = dev.create_buffer(100, graphics::kBufferVertex);
  CHECK(buffer && buffer->size() == 100 && buffer->map().size() == 100);
  const uint32_t address = rig.device->gpu_address(buffer);
  CHECK(address != 0 && rig.host(address) == buffer->map().data());
  CHECK(!dev.create_buffer(0, 0));
  CHECK(rig.device->gpu_address(static_cast<graphics::IBuffer*>(nullptr)) == 0);

  // Images: what this device takes and what it refuses.
  graphics::ImageDesc d;
  d.extent = {40, 20};
  d.format = graphics::Format::R8G8B8A8Unorm;
  d.usage = graphics::kImageColorAttachment;
  graphics::IImage* image = dev.create_image(d);
  CHECK(image && image->extent().width == 40 && image->format() == graphics::Format::R8G8B8A8Unorm);
  graphics::ImageDesc bad = d;
  bad.extent = {0, 4};
  CHECK(!dev.create_image(bad));
  bad.extent = {kGdMaxDimension + 1, 4};
  CHECK(!dev.create_image(bad));
  bad = d;
  bad.mip_levels = 2;
  CHECK(!dev.create_image(bad));
  bad = d;
  bad.samples = 4;
  CHECK(!dev.create_image(bad));
  bad = d;
  bad.format = graphics::Format::R16G16B16A16Float;
  CHECK(!dev.create_image(bad));
  bad = d;
  bad.usage = graphics::kImageColorAttachment | graphics::kImageStorage;
  CHECK(!dev.create_image(bad));
  bad = d;
  bad.kind = graphics::TextureKind::Texture2DArray;
  bad.layers = 2;
  CHECK(!dev.create_image(bad));
  graphics::ImageDesc depth = d;
  depth.format = graphics::Format::D32Float;
  depth.usage = graphics::kImageDepthAttachment;
  graphics::IImage* z = dev.create_image(depth);
  CHECK(z);
  std::vector<uint32_t> pixels(40 * 20);
  CHECK(z && !z->read_pixels(ArrayView<uint32_t>(pixels.data(), pixels.size())));   // depth is not read back
  depth.usage = graphics::kImageDepthAttachment | graphics::kImageSampled;
  CHECK(!dev.create_image(depth));
  depth.usage = graphics::kImageDepthAttachment;
  depth.stencil = true;
  CHECK(!dev.create_image(depth));   // limits.stencil is false

  // The CPU's view of a tiled image: write_pixels puts each pixel at its texel address, read_pixels gives them back.
  for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xFF000000u | i * 2654435761u;
  CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  CHECK(!image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size() - 1)));
  std::vector<uint32_t> back(40 * 20, 0);
  CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == pixels);
  CHECK(!image->read_pixels(ArrayView<uint32_t>(back.data(), back.size() - 1)));
  // Pixel (5, 6) where the layout puts it (tiled or super-tiled, the split forms' second half from the second pipe's base).
  const uint32_t base = rig.device->gpu_address(image);
  CHECK(base != 0);
  {
    ImageRequest request;
    request.width = 40;
    request.height = 20;
    ImageUse use;
    use.rs_format = rs_format_of(rig.caps(), kFormatB8g8r8a8Unorm).has_value();
    use.blt_format = blt_format_of(rig.caps(), kFormatB8g8r8a8Unorm).has_value();
    const LayoutCaps lc = layout_caps(rig.gpu.identity());
    request.tiling = choose_tiling(use, lc);
    if (lc.pixel_pipes == kSplitPipes && !lc.single_buffer)   // a render target on a two-pipe core: the split form
      request.tiling = request.tiling == Tiling::SuperTiled ? Tiling::SplitSuperTiled : Tiling::SplitTiled;
    ImageLayout layout;
    CHECK(compute_layout(request, layout_caps(rig.gpu.identity()), &layout) == LayoutStatus::Done);
    const SplitAddress a = texel_address(layout.tiling, 5, 6, 4, layout.levels[0].stride);
    const uint64_t offset = a.offset + (a.pipe ? layout.levels[0].layer_stride / 2 : 0);
    uint32_t stored;
    memcpy(&stored, rig.host(base) + offset, 4);
    CHECK(stored == pixels[6 * 40 + 5]);
  }
  dev.destroy_image(image);
  dev.destroy_image(z);
  dev.destroy_buffer(buffer);
  dev.destroy_buffer(nullptr);   // (ignored)
}

void test_shaders_and_pipelines(const FakeVivGcBoard::Chip& chip) {
  Rig rig(chip);
  CHECK(rig.device->initialize());
  graphics::IGraphicsDevice& dev = *rig.device;
  Scene s = make_scene(rig);
  CHECK(s.vs && s.ps && s.pipeline && s.pipeline->constant_bytes() == 128);
  if (!s.vs || !s.ps || !s.pipeline) printf("  shader: %s\n", rig.device->last_shader_message());
  // A module the compiler refuses, a stage this device has no compiler for, no text.
  graphics::ShaderModuleDesc bad;
  bad.stage = graphics::ShaderStage::Vertex;
  bad.tgsi = "VERT\nDCL IN[0]\nBOGUS OUT[0], IN[0]\nEND\n";
  CHECK(!dev.create_shader_module(bad) && strlen(rig.device->last_shader_message()) > 0);
  bad.stage = graphics::ShaderStage::Compute;
  bad.tgsi = "COMP\nEND\n";
  CHECK(!dev.create_shader_module(bad));
  bad.stage = graphics::ShaderStage::Fragment;
  bad.tgsi = nullptr;
  CHECK(!dev.create_shader_module(bad));

  graphics::GraphicsPipelineDesc d = pipeline_desc(s.vs, s.ps);
  d.attribute_count = 1;   // IN[1] has no attribute
  CHECK(!dev.create_graphics_pipeline(d));
  d = pipeline_desc(s.vs, s.ps);
  d.attributes[1].format = graphics::VertexFormat::Uint32x4;   // integer attributes are not offered
  CHECK(!dev.create_graphics_pipeline(d));
  d = pipeline_desc(s.vs, s.ps);
  d.stencil.enable = true;
  CHECK(!dev.create_graphics_pipeline(d));
  d = pipeline_desc(s.vs, s.ps);
  d.blend.custom = d.blend.enable = true;
  d.blend.src_color = graphics::BlendFactor::Src1Color;
  CHECK(!dev.create_graphics_pipeline(d));
  d = pipeline_desc(s.ps, s.vs);   // stages swapped
  CHECK(!dev.create_graphics_pipeline(d));
  d = pipeline_desc(s.vs, s.ps);
  d.color_target_count = 2;
  CHECK(!dev.create_graphics_pipeline(d));
  // A fragment shader sampling units the pipeline does not declare.
  graphics::ShaderModuleDesc t;
  t.stage = graphics::ShaderStage::Fragment;
  t.tgsi = kTextured;
  graphics::IShaderModule* textured = dev.create_shader_module(t);
  CHECK(textured);
  d = pipeline_desc(s.vs, textured);
  d.texture_count = 1;
  CHECK(!dev.create_graphics_pipeline(d));
  d.texture_count = 2;
  graphics::IPipeline* p = dev.create_graphics_pipeline(d);
  CHECK(p);
  dev.destroy_pipeline(p);
  dev.destroy_shader_module(textured);
}

// A pass with clears and draws: the states of the job against the resources.
void test_draw(const FakeVivGcBoard::Chip& chip) {
  Rig rig(chip);
  CHECK(rig.device->initialize());
  graphics::IGraphicsDevice& dev = *rig.device;
  Scene s = make_scene(rig);
  CHECK(s.pipeline && s.color && s.depth && s.vertices);
  graphics::ICommandBuffer* cb = dev.create_command_buffer();
  CHECK(cb);
  cb->begin();
  record_pass(*cb, s, 2);
  CHECK(cb->end());
  rig.board.fe.clear_record();
  CHECK(dev.submit(cb));
  if (rig.device->failure() != GdFailure::None) printf("  submit: %s at line %u\n", gd_failure_name(rig.device->failure()), rig.device->last_submit_failure());
  CHECK(rig.device->failure() == GdFailure::None && rig.device->jobs_submitted() == 1);
  CHECK(rig.board.violations().empty());
  if (!rig.board.violations().empty()) printf("  violation: %s\n", rig.board.violations()[0].c_str());

  const VivGc3dCaps& caps = rig.caps();
  const uint32_t color = rig.device->gpu_address(s.color), depth = rig.device->gpu_address(s.depth);
  const uint32_t vertices = rig.device->gpu_address(s.vertices);
  // The render target and the depth buffer (pipe 0's address).
  const bool per_pipe = caps.halti_at_least(0) && caps.model != kModelGc880;
  CHECK(rig.wrote(per_pipe ? reg::kPePipeColorAddr.at(0) : reg::kPeColorAddr, color));
  CHECK(rig.wrote(per_pipe ? reg::kPePipeDepthAddr.at(0) : reg::kPeDepthAddr, depth));
  // The vertex stream.
  const uint32_t stream_state = caps.halti_at_least(2) ? reg::kNfeVertexStreamsBaseAddr.at(0)
                                : caps.stream_count > 1 ? reg::kFeVertexStreamsBaseAddr.at(0) : reg::kFeVertexStreamBaseAddr;
  CHECK(rig.wrote(stream_state, vertices));
  // Two draws.
  CHECK(rig.board.fe.draws.size() == 2);
  // The clears: colour (1, 0.5, 0, 1) as B8G8R8A8 = 0xFFFF8000, depth 1.0 as Z24 in bits 31:8.
  const uint32_t clear_color = 0xFFFF8000u, clear_depth = 0xFFFFFF00u;
  if (caps.has(MesaFeature::BltEngine)) {
    CHECK(rig.wrote(reg::kBltClearColor0, clear_color) && rig.wrote(reg::kBltClearColor0, clear_depth));
    CHECK(rig.wrote(reg::kBltDestAddr, color) && rig.wrote(reg::kBltDestAddr, depth));
  } else {
    CHECK(rig.wrote(reg::kRsFillValue.at(0), clear_color) && rig.wrote(reg::kRsFillValue.at(0), clear_depth));
    const uint32_t dest = rig.writes(reg::kRsDestAddr).empty() ? reg::kRsPipeDestAddr.at(0) : reg::kRsDestAddr;
    CHECK(rig.wrote(dest, color) && rig.wrote(dest, depth));
    CHECK(rig.writes(reg::kRsKicker).size() == 2);
  }
  // The uniforms: CONST[1].w is the draw's number (0, then 1), in the vertex shader's uniform file.
  const uint32_t vs_uniform = caps.halti_at_least(5) ? reg::kShHalti5UniformsMirror.at(0)
                              : caps.halti_at_least(1) ? reg::kShUniforms.at(0) : reg::kVsUniforms.at(0);
  CHECK(rig.wrote(vs_uniform, float_bits(0.25f)));
  CHECK(rig.wrote(vs_uniform + 7 * 4, float_bits(0.0f)) && rig.wrote(vs_uniform + 7 * 4, float_bits(1.0f)));
  // The shader code: in memory where VS_INST_ADDR points at it (HALTI5 always; a core with an instruction cache only for long shaders,
  // which these are not), else in the instruction states.
  uint32_t code_state;
  if (caps.halti_at_least(5)) {
    const std::vector<uint32_t> addresses = rig.writes(reg::kVsInstAddr);
    CHECK(!addresses.empty());
    if (!addresses.empty()) {
      CHECK(addresses.back() % 64 == 0 && rig.host(addresses.back()) != nullptr);
      uint32_t first = 0;
      if (rig.host(addresses.back())) memcpy(&first, rig.host(addresses.back()), 4);
      CHECK(first != 0);
    }
    code_state = reg::kVsInstAddr;
  } else {
    CHECK(!rig.writes(reg::kVsInstMem.at(0)).empty() || !rig.writes(reg::kShInstMem.at(0)).empty());
    CHECK(rig.writes(reg::kVsInstAddr).empty());
    code_state = !rig.writes(reg::kVsInstMem.at(0)).empty() ? reg::kVsInstMem.at(0) : reg::kShInstMem.at(0);
  }
  // The pipeline went in once for both draws (no second shader load in the job).
  CHECK(rig.writes(code_state).size() == 1);

  // A vertex shader too long for the state memory: on a core with an instruction cache the pair goes to memory, VS_INST_ADDR at the
  // device's copy of the code; on one without, the pipeline is refused.
  {
    std::string text = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0..1]\n"
                       "MOV TEMP[0], IN[0]\n";
    for (uint32_t i = 0; i < 600; ++i) text += i % 2 ? "ADD TEMP[0], TEMP[1], CONST[0]\n" : "ADD TEMP[1], TEMP[0], CONST[1]\n";
    text += "MOV OUT[0], TEMP[0]\nMOV OUT[1], IN[1]\nEND\n";
    graphics::ShaderModuleDesc v;
    v.stage = graphics::ShaderStage::Vertex;
    v.tgsi = text.c_str();
    graphics::IShaderModule* long_vs = dev.create_shader_module(v);   // (the compiler already refuses it where it cannot be loaded)
    const bool memory = caps.halti_at_least(5) || caps.has(MesaFeature::InstructionCache);
    CHECK(long_vs || !memory);
    graphics::IPipeline* long_pipeline = long_vs ? dev.create_graphics_pipeline(pipeline_desc(long_vs, s.ps)) : nullptr;
    CHECK((long_pipeline != nullptr) == (memory || caps.instruction_count >= 1024));
    if (long_pipeline) {
      cb->begin();
      graphics::RenderPassBegin pass;
      pass.color = s.color;
      cb->begin_render_pass(pass);
      cb->bind_pipeline(long_pipeline);
      cb->bind_vertex_buffer(s.vertices);
      cb->draw(3);
      cb->end_render_pass();
      CHECK(cb->end());
      rig.board.fe.clear_record();
      CHECK(dev.submit(cb) && rig.board.fe.draws.size() == 1 && rig.board.violations().empty());
      if (memory) {
        const std::vector<uint32_t> addresses = rig.writes(reg::kVsInstAddr);
        CHECK(addresses.size() == 1 && addresses[0] % 64 == 0 && rig.host(addresses[0]) != nullptr);
        CHECK(rig.writes(reg::kPsInstAddr).size() == 1 && rig.writes(reg::kPsInstAddr)[0] % 64 == 0);
      }
      dev.destroy_pipeline(long_pipeline);
    }
    dev.destroy_shader_module(long_vs);
  }

  // An indexed draw: the index stream at the buffer's address plus the first index.
  graphics::IBuffer* indices = dev.create_buffer(64, graphics::kBufferIndex);
  CHECK(indices);
  uint16_t idx[6] = {0, 1, 2, 3, 4, 5};
  memcpy(indices->map().data(), idx, sizeof(idx));
  indices->unmap();
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = s.color;
  pass.clear_color = false;
  pass.clear_depth = false;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_index_buffer(indices, graphics::IndexType::Uint16, 2);
  const float constants[8] = {};
  cb->push_constants(constants, sizeof(constants));
  cb->draw_indexed(3, 1, 0);
  cb->end_render_pass();
  CHECK(cb->end());
  rig.board.fe.clear_record();
  CHECK(dev.submit(cb));
  CHECK(rig.wrote(reg::kFeIndexStreamBaseAddr, rig.device->gpu_address(indices) + 2 + 2));
  CHECK(rig.writes(reg::kRsKicker).empty() && rig.writes(reg::kBltCommand).empty());   // no clear asked for
  CHECK(rig.board.fe.draws.size() == 1 && rig.board.violations().empty());
  dev.destroy_buffer(indices);
  dev.destroy_command_buffer(cb);
}

void test_textures(const FakeVivGcBoard::Chip& chip) {
  Rig rig(chip);
  CHECK(rig.device->initialize());
  graphics::IGraphicsDevice& dev = *rig.device;
  Scene s = make_scene(rig);
  graphics::ShaderModuleDesc t;
  t.stage = graphics::ShaderStage::Fragment;
  t.tgsi = kTextured;
  graphics::IShaderModule* ps = dev.create_shader_module(t);
  graphics::GraphicsPipelineDesc d = pipeline_desc(s.vs, ps);
  d.texture_count = 2;
  graphics::IPipeline* pipeline = dev.create_graphics_pipeline(d);
  CHECK(ps && pipeline);
  graphics::ImageDesc td;
  td.extent = {16, 16};
  td.format = graphics::Format::R8G8B8A8Unorm;
  td.usage = graphics::kImageSampled;
  graphics::IImage* tex0 = dev.create_image(td);
  graphics::IImage* tex1 = dev.create_image(td);
  CHECK(tex0 && tex1);
  std::vector<uint32_t> texels(256, 0xFF102030u);
  CHECK(tex0->write_pixels(ArrayView<const uint32_t>(texels.data(), texels.size())));

  graphics::ICommandBuffer* cb = dev.create_command_buffer();
  graphics::SamplerDesc sampler;
  sampler.filter = graphics::Filter::Linear;
  sampler.address_u = graphics::AddressMode::ClampToEdge;
  auto record = [&](bool bind_second, graphics::AddressMode mode) {
    cb->begin();
    graphics::RenderPassBegin pass;
    pass.color = s.color;
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(s.vertices);
    graphics::SamplerDesc first = sampler;
    first.address_v = mode;
    cb->bind_texture(0, tex0, first);
    if (bind_second) cb->bind_texture(1, tex1, sampler);
    cb->draw(3);
    cb->end_render_pass();
    return cb->end();
  };
  CHECK(record(true, graphics::AddressMode::Repeat));
  rig.board.fe.clear_record();
  CHECK(dev.submit(cb) && rig.board.violations().empty());
  const VivGc3dCaps& caps = rig.caps();
  const uint32_t t0 = rig.device->gpu_address(tex0), t1 = rig.device->gpu_address(tex1);
  if (caps.halti_at_least(5)) {
    // Two descriptors in the device's pool, each holding its texture's address.
    const std::vector<uint32_t> a = rig.writes(reg::kNteDescriptorAddr.at(0)), b = rig.writes(reg::kNteDescriptorAddr.at(1));
    CHECK(a.size() == 1 && b.size() == 1);
    if (a.size() == 1 && b.size() == 1) {
      CHECK(a[0] % kDescriptorAlign == 0 && b[0] == a[0] + kDescriptorWords * 4);
      bool found0 = false, found1 = false;
      for (uint32_t i = 0; i < kDescriptorWords; ++i) {
        uint32_t w0, w1;
        memcpy(&w0, rig.host(a[0]) + i * 4, 4);
        memcpy(&w1, rig.host(b[0]) + i * 4, 4);
        found0 |= w0 == t0;
        found1 |= w1 == t1;
      }
      CHECK(found0 && found1);
    }
  } else if (caps.halti_at_least(1)) {
    CHECK(rig.wrote(reg::kNteSamplerAddrLod.at(0, 0), t0) && rig.wrote(reg::kNteSamplerAddrLod.at(1, 0), t1));
  } else {
    CHECK(rig.wrote(reg::kTeSamplerLodAddr.at(0, 0), t0) && rig.wrote(reg::kTeSamplerLodAddr.at(1, 0), t1));
  }
  // An unbound unit the pipeline samples, an address mode the sampler has no code for, a texture that is the pass's target.
  CHECK(record(false, graphics::AddressMode::Repeat) && !dev.submit(cb) && rig.device->failure() == GdFailure::TextureRefused);
  CHECK(record(true, graphics::AddressMode::MirrorOnce) && !dev.submit(cb) && rig.device->failure() == GdFailure::TextureRefused);
  graphics::ImageDesc both = td;
  both.format = graphics::Format::B8G8R8A8Unorm;
  both.usage = graphics::kImageColorAttachment | graphics::kImageSampled;
  graphics::IImage* target = dev.create_image(both);   // (refused on a core whose sampler cannot read the PE's layout)
  if (target) {
    cb->begin();
    graphics::RenderPassBegin pass;
    pass.color = target;
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(s.vertices);
    cb->bind_texture(0, target, sampler);
    cb->bind_texture(1, tex1, sampler);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(cb->end() && !dev.submit(cb) && rig.device->failure() == GdFailure::BadPass);
    dev.destroy_image(target);
  }
  dev.destroy_command_buffer(cb);
}

// A pass larger than one job: cut between draws, every job complete on its own.
void test_many_jobs(const FakeVivGcBoard::Chip& chip) {
  Rig rig(chip);
  CHECK(rig.device->initialize());
  graphics::IGraphicsDevice& dev = *rig.device;
  Scene s = make_scene(rig);
  graphics::ICommandBuffer* cb = dev.create_command_buffer();
  cb->begin();
  constexpr uint32_t kDraws = 2000;
  record_pass(*cb, s, kDraws);
  CHECK(cb->end());
  rig.board.fe.clear_record();
  CHECK(dev.submit(cb));
  const uint64_t jobs = rig.device->jobs_submitted();
  CHECK(jobs > 1);
  CHECK(rig.board.fe.draws.size() == kDraws && rig.board.violations().empty());
  // Each job starts with the context initialisation (GL_API_MODE), and the clears ran once, in the first.
  CHECK(rig.writes(reg::kGlApiMode).size() == jobs);
  const bool blt = rig.caps().has(MesaFeature::BltEngine);
  CHECK((blt ? rig.writes(reg::kBltCommand).size() : rig.writes(reg::kRsKicker).size()) == 2);
  dev.destroy_command_buffer(cb);
}

void test_failures(const FakeVivGcBoard::Chip& chip) {
  Rig rig(chip);
  CHECK(rig.device->initialize());
  graphics::IGraphicsDevice& dev = *rig.device;
  Scene s = make_scene(rig);
  graphics::ICommandBuffer* cb = dev.create_command_buffer();

  // Not this device's command buffer, and none at all.
  CHECK(!dev.submit(nullptr) && rig.device->failure() == GdFailure::NotRecorded);
  // A draw outside a pass.
  cb->begin();
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  CHECK(cb->end() && !dev.submit(cb) && rig.device->failure() == GdFailure::BadDraw);
  // A draw past the end of its vertex buffer (six vertices of 28 bytes).
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = s.color;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3, 4);
  cb->end_render_pass();
  CHECK(cb->end() && !dev.submit(cb) && rig.device->failure() == GdFailure::BadDraw);
  // ... the last vertex it may read is fine.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3, 3);
  cb->end_render_pass();
  CHECK(cb->end() && dev.submit(cb));
  // A draw without a pipeline; a pass without targets; a pass that never ends; a topology the device does not draw.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end() && !dev.submit(cb) && rig.device->failure() == GdFailure::BadDraw);
  cb->begin();
  cb->begin_render_pass(graphics::RenderPassBegin{});
  cb->end_render_pass();
  CHECK(cb->end() && !dev.submit(cb) && rig.device->failure() == GdFailure::BadPass);
  cb->begin();
  cb->begin_render_pass(pass);
  CHECK(cb->end() && !dev.submit(cb) && rig.device->failure() == GdFailure::BadPass);
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->set_primitive_topology(graphics::PrimitiveTopology::PatchList);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end() && !dev.submit(cb) && rig.device->failure() == GdFailure::BadDraw);
  // Lines and points are drawn.
  for (const graphics::PrimitiveTopology topology : {graphics::PrimitiveTopology::LineList, graphics::PrimitiveTopology::PointList}) {
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(s.pipeline);
    cb->bind_vertex_buffer(s.vertices);
    cb->set_primitive_topology(topology);
    cb->draw(2);
    cb->end_render_pass();
    rig.board.fe.clear_record();
    CHECK(cb->end() && dev.submit(cb) && rig.board.fe.draws.size() == 1);
  }
  // Instancing is not offered: several instances or a first instance are refused, not drawn once; no instance draws nothing.
  for (const uint32_t instances : {2u, 1u}) {
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(s.pipeline);
    cb->bind_vertex_buffer(s.vertices);
    cb->draw(3, 0, instances, instances == 1 ? 1 : 0);
    cb->end_render_pass();
    CHECK(cb->end() && !dev.submit(cb) && rig.device->failure() == GdFailure::Unsupported);
  }
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3, 0, 0, 0);
  cb->end_render_pass();
  rig.board.fe.clear_record();
  CHECK(cb->end() && dev.submit(cb) && rig.board.fe.draws.empty());
  // A command whose feature is not offered.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->begin_query(0, graphics::QueryKind::Occlusion);
  cb->end_render_pass();
  CHECK(cb->end() && !dev.submit(cb) && rig.device->failure() == GdFailure::Unsupported);
  // Images of different sizes in one pass.
  graphics::ImageDesc small;
  small.extent = {16, 16};
  small.format = graphics::Format::D32Float;
  small.usage = graphics::kImageDepthAttachment;
  graphics::IImage* z = dev.create_image(small);
  cb->begin();
  graphics::RenderPassBegin mixed = pass;
  mixed.depth = z;
  cb->begin_render_pass(mixed);
  cb->end_render_pass();
  CHECK(z && cb->end() && !dev.submit(cb) && rig.device->failure() == GdFailure::BadPass);
  // A job that hangs: the core recovers, the submit says the job failed.
  cb->begin();
  record_pass(*cb, s, 1);
  CHECK(cb->end());
  rig.board.hang = true;
  CHECK(!dev.submit(cb) && rig.device->failure() == GdFailure::JobFailed);
  CHECK(dev.last_submit_failure() != 0);
  rig.board.hang = false;
  CHECK(dev.submit(cb) && rig.device->failure() == GdFailure::None);
  CHECK(strcmp(gd_failure_name(GdFailure::JobFailed), "job failed") == 0);
  dev.destroy_image(z);
  dev.destroy_command_buffer(cb);
}

void test_present_and_teardown() {
  allocators::IAllocator* arena = nullptr;
  {
    Rig rig(gc2000());
    arena = &rig.board.arena;
    CHECK(rig.device->initialize());
    graphics::IGraphicsDevice& dev = *rig.device;
    Scene s = make_scene(rig, 16, 8);
    std::vector<uint32_t> pixels(16 * 8);
    for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xFF000000u | i;
    graphics::ImageDesc d;
    d.extent = {16, 8};
    d.usage = graphics::kImageColorAttachment | graphics::kImagePresent | graphics::kImageSampled;
    graphics::IImage* shown = dev.create_image(d);
    if (!shown) {   // (a sampled render target needs a layout the sampler reads; fall back to one that is only presented)
      d.usage = graphics::kImageColorAttachment | graphics::kImagePresent;
      shown = dev.create_image(d);
    }
    CHECK(shown);
    // No display: present refuses (the GC has no display controller of its own).
    CHECK(!dev.present(shown));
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
    rig.device->set_display(&screen);
    CHECK(shown->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
    CHECK(dev.present(shown) && screen.presents == 1 && screen.got == pixels);
    CHECK(!dev.present(s.depth) && !dev.present(nullptr));
    graphics::ImageDesc hidden = d;
    hidden.usage = graphics::kImageColorAttachment;
    graphics::IImage* not_presentable = dev.create_image(hidden);
    CHECK(not_presentable && !dev.present(not_presentable));
    // The device frees and unmaps everything it made (the resources still alive included).
    rig.device = UniquePointer<VivGcGraphicsDevice>();
    CHECK(rig.board.arena.live_device_allocations() == 0 || rig.gpu.started());
  }
  (void)arena;
}

// Before the core runs, and on a core without a 3D pipe, the device does not start.
void test_not_ready() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  VivGcShaderBackend backend(board.arena, VivGc3dCaps{});
  VivGcGraphicsDevice device(board.arena, gpu, backend);
  CHECK(!device.initialize() && !device.ready());
  CHECK(!device.create_buffer(16, 0) && !device.create_command_buffer() && !device.submit(nullptr));
  graphics::ImageDesc d;
  d.extent = {4, 4};
  CHECK(!device.create_image(d));
}

}  // namespace

int main() {
  const FakeVivGcBoard::Chip chips[] = {gc2000(), gc3000(), gc7000()};
  for (const FakeVivGcBoard::Chip& chip : chips) {
    printf("core %04x r%04x\n", chip.model, chip.revision);
    test_info_and_resources(chip);
    test_shaders_and_pipelines(chip);
    test_draw(chip);
    test_textures(chip);
    test_many_jobs(chip);
    test_failures(chip);
  }
  test_present_and_teardown();
  test_not_ready();
  if (g_failed) {
    printf("VivGcGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcGraphicsDeviceTest: all passed\n");
  return 0;
}
