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

// Host test of the A4xx 3D device (AdrenoA4xxGraphicsDevice, checklist K2) on the GPU model of FakeAdrenoA4xxGpu.hpp, whose CP runs the ring, the
// main buffers (IB1) and the rendering and binning buffers they call (IB2): the device information, resources and their refusals, the pixel round
// trip (B8G8R8A8 and the red/blue swap of R8G8B8A8, mip levels), pipelines and their refusals, a cleared GMEM pass (every bin calls the rendering
// buffer and resolves the colour target, the clear colour and the push constants reach CP_LOAD_STATE4), the restore of a pass that does not clear
// (colour, depth and the stencil plane), hardware binning (the binning pass, USE_VISIBILITY in the rendering buffer only), the system-memory path
// of the OCMEM parts, textures, an indexed draw, a pass split into several frames and a frame split into several jobs, every failure of submit(),
// present(), and that nothing leaks.
#include <stdio.h>
#include <string.h>
#include <optional>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA4xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA4xxGpu;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using Packet = drivertest::FakeAdrenoA4xxGpu::Packet;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA405 = 0x04000500, kA420 = 0x04020000;
constexpr uint8_t kIbPfd = adreno_cs::op::kCpIndirectBufferPfd, kSetBin = adreno_cs::op::kCpSetBin, kLoadState = adreno_cs::op::kCpLoadState4,
                  kDrawIndx = adreno_cs::op::kCpDrawIndxOffset, kMemWrite = adreno_cs::op::kCpMemWrite;

uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

std::vector<uint8_t> firmware_file(uint32_t dwords, uint32_t seed) {
  std::vector<uint8_t> out(dwords * 4);
  for (uint32_t i = 1; i < dwords; ++i)
    for (uint32_t k = 0; k < 4; ++k) out[i * 4 + k] = static_cast<uint8_t>((seed + i * 0x01010101u) >> (8 * k));
  return out;
}
const std::vector<uint8_t>& pm4_file() {
  static const std::vector<uint8_t> file = firmware_file(64, 0x1000);
  return file;
}
const std::vector<uint8_t>& pfp_file() {
  static const std::vector<uint8_t> file = firmware_file(48, 0x2000);
  return file;
}

// The node, the platform services, the GPU model, the started GPU and the 3D device.
struct Rig {
  explicit Rig(uint32_t chip_id = kA405, GdOptions options = {}) : res(log), regs("a4xx", 0x40000), gpu(regs, &arena, nullptr, 0) {
    device = FakePlatformBus::make("qcom,kgsl-3d0@fdb00000", "qcom,kgsl-3d0");
    FakePlatformBus::add_range(device, "kgsl_3d0_reg_memory", 0xfdb00000, 0x40000);
    for (const char* c : {"core_clk", "iface_clk", "rbbmtimer_clk"}) FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Clock, c, 1);
    FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Supply, "vdd", 2);
    FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Supply, "vddcx", 3);
    images[0] = {StringView("qcom/a420_pm4.fw"), ConstByteView(pm4_file().data(), pm4_file().size())};
    images[1] = {StringView("qcom/a420_pfp.fw"), ConstByteView(pfp_file().data(), pfp_file().size())};
    config.allocator = &arena;
    config.time = &time;
    config.registers = &regs;
    config.resources = &res;
    config.firmware = &firmware;
    config.interrupts = &lines;
    config.device = &device;
    config.chip = find_chip(chip_id);
    config.has_interrupt = false;
    config.threads = false;
    lines.refuse_attach = true;
    started = dev.start(config) == GpuStartError::None;
    holder.emplace(arena, dev, options);
    gd = &*holder;
    ready = started && gd->initialize();
  }
  ~Rig() {
    holder.reset();
    dev.stop();
  }
  // The packets carried from `from` on.
  std::vector<Packet> packets(uint64_t from = 0) {
    std::vector<Packet> all = gpu.packets_copy();
    return std::vector<Packet>(all.begin() + static_cast<int64_t>(from < all.size() ? from : all.size()), all.end());
  }
  uint64_t mark() { return gpu.packets_copy().size(); }

  DmaArena arena;
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl res;
  FakeInterruptLines lines;
  RegisterModel regs;
  FakeAdrenoA4xxGpu gpu;
  driver::PlatformDevice device;
  driver::MemoryFirmwareSource::Image images[2];
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 2)};
  AdrenoA4xxGpu::Config config;
  AdrenoA4xxGpu dev;
  std::optional<AdrenoA4xxGraphicsDevice> holder;
  AdrenoA4xxGraphicsDevice* gd = nullptr;
  bool started = false, ready = false;
};

uint32_t count_type3(const std::vector<Packet>& ps, uint8_t opcode, int depth = -1) {
  uint32_t n = 0;
  for (const Packet& p : ps) n += p.type == 3 && p.opcode == opcode && (depth < 0 || p.depth == depth);
  return n;
}
// The values written to register `reg` by type-0 packets, in order.
std::vector<uint32_t> writes_of(const std::vector<Packet>& ps, uint32_t reg, int depth = -1) {
  std::vector<uint32_t> out;
  for (const Packet& p : ps) {
    if (p.type != 0 || (depth >= 0 && p.depth != depth)) continue;
    if (reg >= p.reg && reg < p.reg + p.payload.size()) out.push_back(p.payload[reg - p.reg]);
  }
  return out;
}
bool contains(const std::vector<uint32_t>& v, uint32_t value) {
  for (uint32_t x : v)
    if (x == value) return true;
  return false;
}
// Whether some CP_LOAD_STATE4 carries `words` in a row.
bool load_state_has(const std::vector<Packet>& ps, std::vector<uint32_t> words) {
  for (const Packet& p : ps) {
    if (p.type != 3 || p.opcode != kLoadState || p.payload.size() < words.size()) continue;
    for (size_t at = 0; at + words.size() <= p.payload.size(); ++at)
      if (std::equal(words.begin(), words.end(), p.payload.begin() + static_cast<int64_t>(at))) return true;
  }
  return false;
}
// The draw initiators of CP_DRAW_INDX_OFFSET packets at `depth`.
std::vector<uint32_t> initiators(const std::vector<Packet>& ps, int depth) {
  std::vector<uint32_t> out;
  for (const Packet& p : ps)
    if (p.type == 3 && p.opcode == kDrawIndx && p.depth == depth && !p.payload.empty()) out.push_back(p.payload[0]);
  return out;
}

const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\n"
    "0: MOV OUT[0], IN[0]\n1: ADD OUT[1], IN[1], CONST[0]\n2: END\n";
const char* kFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0..1]\n0: MUL OUT[0], IN[0], CONST[1]\n1: END\n";
const char* kTexFs =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
    "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MOV OUT[0], TEMP[0]\n2: END\n";

struct Program {
  graphics::IShaderModule* vs = nullptr;
  graphics::IShaderModule* fs = nullptr;
  graphics::IPipeline* pipeline = nullptr;
};

graphics::GraphicsPipelineDesc pipeline_desc(const Program& p) {
  graphics::GraphicsPipelineDesc d;
  d.vertex_shader = p.vs;
  d.fragment_shader = p.fs;
  d.vertex_stride = 32;
  d.attribute_count = 2;
  d.attributes[0] = {0, graphics::VertexFormat::Float4, 0};
  d.attributes[1] = {1, graphics::VertexFormat::Float4, 16};
  d.cull_mode = graphics::CullMode::None;
  return d;
}

Program make_program(AdrenoA4xxGraphicsDevice& gd, const char* fs_text = kFs, uint32_t textures = 0, bool depth_test = false, bool stencil = false) {
  Program p;
  graphics::ShaderModuleDesc vd;
  vd.stage = graphics::ShaderStage::Vertex;
  vd.tgsi = kVs;
  p.vs = gd.create_shader_module(vd);
  graphics::ShaderModuleDesc fd;
  fd.stage = graphics::ShaderStage::Fragment;
  fd.tgsi = fs_text;
  p.fs = gd.create_shader_module(fd);
  if (!p.vs || !p.fs) return p;
  graphics::GraphicsPipelineDesc d = pipeline_desc(p);
  d.texture_count = textures;
  d.depth_test = depth_test;
  d.depth_write = depth_test;
  d.stencil.enable = stencil;
  d.stencil.compare = graphics::CompareOp::Equal;
  d.stencil.reference = 3;
  p.pipeline = gd.create_graphics_pipeline(d);
  return p;
}

graphics::IImage* color_image(AdrenoA4xxGraphicsDevice& gd, uint32_t w, uint32_t h, graphics::Format f = graphics::Format::B8G8R8A8Unorm,
                              uint32_t usage = graphics::kImageColorAttachment | graphics::kImagePresent | graphics::kImageSampled, uint32_t levels = 1) {
  graphics::ImageDesc d;
  d.extent = {w, h};
  d.format = f;
  d.usage = usage;
  d.mip_levels = levels;
  return gd.create_image(d);
}
graphics::IImage* depth_image(AdrenoA4xxGraphicsDevice& gd, uint32_t w, uint32_t h, bool stencil) {
  graphics::ImageDesc d;
  d.extent = {w, h};
  d.format = graphics::Format::D32Float;
  d.usage = graphics::kImageDepthAttachment;
  d.stencil = stencil;
  return gd.create_image(d);
}
graphics::IBuffer* vertices(AdrenoA4xxGraphicsDevice& gd, uint32_t count = 3) {
  graphics::IBuffer* b = gd.create_buffer(32ull * count, graphics::kBufferVertex);
  if (!b) return nullptr;
  ByteView m = b->map();
  for (uint32_t i = 0; i < count * 8; ++i) {
    const uint32_t v = fbits(0.25f * static_cast<float>(i % 5));
    memcpy(m.data() + i * 4, &v, 4);
  }
  b->unmap();
  return b;
}

void record_pass(graphics::ICommandBuffer* cb, graphics::IImage* color, graphics::IImage* depth, const Program& p, graphics::IBuffer* vb,
                 uint32_t draws = 1, bool clear = true) {
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = color;
  pass.depth = depth;
  pass.clear_color = pass.clear_depth = pass.clear_stencil = clear;
  pass.clear_color_value = {1.0f, 0.0f, 0.0f, 1.0f};
  pass.clear_depth_value = 0.5f;
  pass.clear_stencil_value = 7;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb, 0);
  const float constants[8] = {0.125f, 0.25f, 0.375f, 0.5f, 2.0f, 3.0f, 4.0f, 5.0f};
  cb->push_constants(constants, sizeof(constants));
  for (uint32_t i = 0; i < draws; ++i) cb->draw(3, 0);
  cb->end_render_pass();
}

void test_info_and_resources() {
  {
    Rig rig(kA405);
    CHECK(rig.ready && rig.gd->tiled());
    const graphics::DeviceInfo info = rig.gd->info();
    CHECK(info.accelerated && info.features == (graphics::kFeatureLines | graphics::kFeatureBlendState) && info.blend_constant);
    CHECK(info.limits.stencil && info.limits.color_targets == 1 && info.limits.vertex_buffers == 8 && info.limits.texture_units == 16);
    CHECK(info.max_push_constant_bytes == 248 * 16 && rig.gd->max_image_dimension() == 8192);
    // Buffers: vertex and index only.
    CHECK(!rig.gd->create_buffer(64, graphics::kBufferStorage) && !rig.gd->create_buffer(0, graphics::kBufferVertex));
    graphics::IBuffer* b = rig.gd->create_buffer(100, graphics::kBufferVertex | graphics::kBufferIndex);
    CHECK(b && b->size() == 100 && b->map().size() == 100 && rig.gd->gpu_address(b) != 0 && rig.gd->gpu_address(b) % 4096 == 0);
    rig.gd->destroy_buffer(b);
    // Images and their refusals.
    CHECK(!color_image(*rig.gd, 0, 4) && !color_image(*rig.gd, 9000, 4));
    CHECK(!color_image(*rig.gd, 4, 4, graphics::Format::R16G16B16A16Float));
    CHECK(!color_image(*rig.gd, 4, 4, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled | graphics::kImageStorage));
    CHECK(!color_image(*rig.gd, 4, 4, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled, 4));   // (4 x 4 has 3 levels)
    graphics::ImageDesc wrong;
    wrong.extent = {8, 8};
    wrong.format = graphics::Format::D32Float;
    wrong.usage = graphics::kImageDepthAttachment | graphics::kImageSampled;
    CHECK(!rig.gd->create_image(wrong));
    wrong.format = graphics::Format::B8G8R8A8Unorm;
    wrong.usage = graphics::kImageColorAttachment;
    wrong.stencil = true;
    CHECK(!rig.gd->create_image(wrong));
    // The pixel round trip: B8G8R8A8 keeps 0xAARRGGBB, R8G8B8A8 has red and blue swapped in memory; mip levels.
    graphics::IImage* bgra = color_image(*rig.gd, 5, 3);
    graphics::IImage* rgba = color_image(*rig.gd, 5, 3, graphics::Format::R8G8B8A8Unorm, graphics::kImageSampled, 3);
    CHECK(bgra && rgba && rgba->mip_levels() == 3);
    std::vector<uint32_t> px(15), back(15);
    for (uint32_t i = 0; i < 15; ++i) px[i] = 0x80112233u + i * 0x00010101u;
    CHECK(bgra->write_pixels(ArrayView<const uint32_t>(px.data(), 15)) && bgra->read_pixels(ArrayView<uint32_t>(back.data(), 15)) && back == px);
    CHECK(rgba->write_pixels(ArrayView<const uint32_t>(px.data(), 15)) && rgba->read_pixels(ArrayView<uint32_t>(back.data(), 15)) && back == px);
    uint32_t word = 0;
    memcpy(&word, driver::dma_pointer(rig.gd->gpu_address(rgba)), 4);
    CHECK_EQ(word, 0x80332211u);   // (bytes R, G, B, A)
    memcpy(&word, driver::dma_pointer(rig.gd->gpu_address(bgra)), 4);
    CHECK_EQ(word, 0x80112233u);
    const uint32_t level2[1] = {0xff00ff00u};
    uint32_t out2[1] = {};
    CHECK(rgba->write_mip_pixels(2, ArrayView<const uint32_t>(level2, 1)) && rgba->read_mip_pixels(2, ArrayView<uint32_t>(out2, 1)) && out2[0] == level2[0]);
    CHECK(!rgba->write_mip_pixels(3, ArrayView<const uint32_t>(level2, 1)) && !rgba->write_pixels(ArrayView<const uint32_t>(level2, 1)));
    // Depth with a stencil plane: two planes, no CPU access.
    graphics::IImage* depth = depth_image(*rig.gd, 16, 16, true);
    CHECK(depth && rig.gd->gpu_address(depth) != 0 && rig.gd->stencil_address(depth) != 0);
    CHECK(!depth->read_pixels(ArrayView<uint32_t>(back.data(), 15)));
    rig.gd->destroy_image(depth);
    rig.gd->destroy_image(bgra);
    rig.gd->destroy_image(rgba);
    rig.gd->destroy_image(nullptr);
  }
  {
    // A420: GMEM is OCMEM, which nothing sets up yet: system memory, no depth images.
    Rig rig(kA420);
    CHECK(rig.ready && !rig.gd->tiled() && !rig.gd->info().limits.stencil);
    CHECK(!depth_image(*rig.gd, 16, 16, false));
    graphics::IImage* image = color_image(*rig.gd, 16, 16);
    CHECK(image != nullptr);
    rig.gd->destroy_image(image);
  }
  {
    // Not started: initialize fails and nothing is made.
    DmaArena arena;
    AdrenoA4xxGpu gpu;
    AdrenoA4xxGraphicsDevice gd(arena, gpu);
    CHECK(!gd.initialize() && !gd.ready() && !gd.create_buffer(16, graphics::kBufferVertex) && !gd.create_command_buffer());
  }
}

void test_pipelines() {
  Rig rig(kA405);
  AdrenoA4xxGraphicsDevice& gd = *rig.gd;
  graphics::ShaderModuleDesc bad;
  bad.stage = graphics::ShaderStage::Fragment;
  bad.tgsi = "FRAG\nGARBAGE\n";
  CHECK(!gd.create_shader_module(bad) && gd.last_shader_message()[0] != 0);
  graphics::ShaderModuleDesc compute;
  compute.stage = graphics::ShaderStage::Compute;
  compute.tgsi = "COMP\n0: END\n";
  CHECK(!gd.create_shader_module(compute));
  Program p = make_program(gd);
  CHECK(p.vs && p.fs && p.pipeline && p.pipeline->constant_bytes() == 248 * 16);
  graphics::GraphicsPipelineDesc d = pipeline_desc(p);
  // Swapped stages, a missing attribute, a per-instance one, a format without a vertex code, more targets, a geometry shader, dual-source blending.
  graphics::GraphicsPipelineDesc swapped = d;
  swapped.vertex_shader = p.fs;
  swapped.fragment_shader = p.vs;
  CHECK(!gd.create_graphics_pipeline(swapped));
  graphics::GraphicsPipelineDesc missing = d;
  missing.attribute_count = 1;
  CHECK(!gd.create_graphics_pipeline(missing));
  graphics::GraphicsPipelineDesc instanced = d;
  instanced.attributes[1].per_instance = true;
  CHECK(!gd.create_graphics_pipeline(instanced));
  graphics::GraphicsPipelineDesc bgrx = d;
  bgrx.attributes[1].format = graphics::VertexFormat::Bgrx8Unorm;
  CHECK(!gd.create_graphics_pipeline(bgrx));
  graphics::GraphicsPipelineDesc packed = d;
  packed.attributes[1].format = graphics::VertexFormat::Rgb10A2Unorm;
  graphics::IPipeline* packed_pipeline = gd.create_graphics_pipeline(packed);
  CHECK(packed_pipeline != nullptr);
  graphics::GraphicsPipelineDesc targets = d;
  targets.color_target_count = 2;
  CHECK(!gd.create_graphics_pipeline(targets));
  graphics::GraphicsPipelineDesc geometry = d;
  geometry.geometry_shader = p.vs;
  CHECK(!gd.create_graphics_pipeline(geometry));
  graphics::GraphicsPipelineDesc dual = d;
  dual.blend.custom = dual.blend.enable = true;
  dual.blend.src_color = graphics::BlendFactor::Src1Color;
  CHECK(!gd.create_graphics_pipeline(dual));
  graphics::GraphicsPipelineDesc stride = d;
  stride.vertex_stride = 2048;
  CHECK(!gd.create_graphics_pipeline(stride));
  // A fragment shader that samples a unit the pipeline does not declare.
  Program tex = make_program(gd, kTexFs, 0);
  CHECK(tex.fs && !tex.pipeline);
  Program tex1 = make_program(gd, kTexFs, 1);
  CHECK(tex1.pipeline != nullptr);
  gd.destroy_pipeline(packed_pipeline);
  gd.destroy_pipeline(p.pipeline);
  gd.destroy_pipeline(p.pipeline);   // (no longer one of the device's: ignored)
}

void test_cleared_gmem_pass() {
  Rig rig(kA405);
  AdrenoA4xxGraphicsDevice& gd = *rig.gd;
  graphics::IImage* color = color_image(gd, 64, 64);
  Program p = make_program(gd);
  graphics::IBuffer* vb = vertices(gd);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(color && p.pipeline && vb && cb);
  record_pass(cb, color, nullptr, p, vb);
  const uint64_t from = rig.mark();
  CHECK(gd.submit(cb));
  CHECK(gd.failure() == GdFailure::None && gd.jobs_submitted() == 1 && gd.frames_run() == 1);
  CHECK(gd.last_bins() == 1 && !gd.last_binning());   // (64 x 64 x 4 bytes fit A405's 256 KiB)
  const std::vector<Packet> ps = rig.packets(from);
  CHECK_EQ(count_type3(ps, kSetBin, 1), 1);
  CHECK_EQ(count_type3(ps, kIbPfd, 1), 1);           // the rendering buffer, once per bin
  CHECK_EQ(count_type3(ps, kMemWrite, 1), 0);        // nothing restored: the pass clears its target
  // The rendering buffer: the clear (a 4-vertex strip) and the draw (3 vertices), both IGNORE_VISIBILITY.
  const std::vector<uint32_t> draws = initiators(ps, 2);
  CHECK(draws.size() == 2 && (draws[0] & (3u << 8)) == 0 && (draws[1] & (3u << 8)) == 0);
  // The clear colour (the solid program's constant) and the push constants (VS c0, FS c0-c1).
  CHECK(load_state_has(ps, {fbits(1.0f), 0, 0, fbits(1.0f)}));
  CHECK(load_state_has(ps, {fbits(0.125f), fbits(0.25f), fbits(0.375f), fbits(0.5f), fbits(2.0f), fbits(3.0f), fbits(4.0f), fbits(5.0f)}));
  // The resolve copies the bin to the colour image; GMEM mode in RB_MODE_CONTROL.
  CHECK(contains(writes_of(ps, reg::kRbCopyDestBase, 1), gd.gpu_address(color)));
  bool gmem_mode = false;
  for (uint32_t v : writes_of(ps, reg::kRbModeControl, 1)) gmem_mode |= (v & reg::kRbModeControl_EnableGmem.place(1)) != 0;
  CHECK(gmem_mode);
  // The vertex fetch reads the vertex buffer.
  CHECK(contains(writes_of(ps, reg::kVfdFetchInstr1(0), 2), gd.gpu_address(vb)));
  CHECK(rig.gpu.bad_accesses == 0 && !rig.gpu.faulted);
  // An indexed draw with a base vertex.
  graphics::IBuffer* ib = gd.create_buffer(12, graphics::kBufferIndex);
  CHECK(ib != nullptr);
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = color;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb, 0);
  cb->bind_index_buffer(ib, graphics::IndexType::Uint16, 2);
  cb->draw_indexed(3, 1, 0);
  cb->end_render_pass();
  const uint64_t from2 = rig.mark();
  CHECK(gd.submit(cb));
  const std::vector<Packet> ps2 = rig.packets(from2);
  bool indexed = false;
  for (const Packet& q : ps2)
    if (q.type == 3 && q.opcode == kDrawIndx && q.depth == 2 && q.payload.size() == 6) indexed = q.payload[4] == gd.gpu_address(ib) + 2 + 2 && q.payload[5] == 8;
  CHECK(indexed);
  // Out of the index buffer.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb, 0);
  cb->bind_index_buffer(ib, graphics::IndexType::Uint16, 2);
  cb->draw_indexed(5, 1, 0);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  gd.destroy_buffer(ib);
  gd.destroy_command_buffer(cb);
}

void test_restore_depth_stencil() {
  Rig rig(kA405);
  AdrenoA4xxGraphicsDevice& gd = *rig.gd;
  graphics::IImage* color = color_image(gd, 96, 80);
  graphics::IImage* depth = depth_image(gd, 96, 80, true);
  Program p = make_program(gd, kFs, 0, true, true);
  graphics::IBuffer* vb = vertices(gd);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(color && depth && p.pipeline && vb && cb);
  // A pass that clears everything: the clear writes depth 0.5 and stencil 7, nothing is restored; all three planes are resolved.
  record_pass(cb, color, depth, p, vb);
  uint64_t from = rig.mark();
  CHECK(gd.submit(cb));
  std::vector<Packet> ps = rig.packets(from);
  const uint32_t bins = gd.last_bins();
  CHECK(bins >= 1 && count_type3(ps, kSetBin, 1) == bins && count_type3(ps, kMemWrite, 1) == 0);
  CHECK(contains(writes_of(ps, reg::kGrasClVportZoffset0, 2), fbits(0.5f)));
  const std::vector<uint32_t> dest = writes_of(ps, reg::kRbCopyDestBase, 1);
  CHECK(contains(dest, gd.gpu_address(color)) && contains(dest, gd.gpu_address(depth)) && contains(dest, gd.stencil_address(depth)));
  CHECK(dest.size() == 3u * bins);
  CHECK(!writes_of(ps, reg::kRbDepthInfo, 1).empty() && !writes_of(ps, reg::kRbStencilInfo, 1).empty());
  // A pass that clears nothing: every bin restores colour and depth (the coordinates by CP_MEM_WRITE, the textures of both planes).
  record_pass(cb, color, depth, p, vb, 1, false);
  from = rig.mark();
  CHECK(gd.submit(cb));
  ps = rig.packets(from);
  CHECK_EQ(count_type3(ps, kMemWrite, 1), gd.last_bins());
  CHECK(load_state_has(ps, {gd.gpu_address(color)}) && load_state_has(ps, {gd.gpu_address(depth)}) && load_state_has(ps, {gd.stencil_address(depth)}));
  CHECK_EQ(initiators(ps, 2).size(), 1);   // (no clear)
  // A depth-only pass.
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.depth = depth;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb, 0);
  cb->draw(3, 0);
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  CHECK(rig.gpu.bad_accesses == 0 && !rig.gpu.faulted);
  gd.destroy_command_buffer(cb);
}

void test_binning() {
  Rig rig(kA405);
  AdrenoA4xxGraphicsDevice& gd = *rig.gd;
  graphics::IImage* color = color_image(gd, 512, 512);
  graphics::IImage* depth = depth_image(gd, 512, 512, false);
  Program p = make_program(gd, kFs, 0, true);
  graphics::IBuffer* vb = vertices(gd);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  record_pass(cb, color, depth, p, vb, 2);
  const uint64_t from = rig.mark();
  CHECK(gd.submit(cb));
  CHECK(gd.last_binning() && gd.last_bins() > 2);
  const std::vector<Packet> ps = rig.packets(from);
  const uint32_t bins = gd.last_bins();
  CHECK_EQ(count_type3(ps, kSetBin, 1), bins);
  // The binning pass runs once (one job), then the rendering buffer once per bin.
  const std::vector<uint32_t> binning = writes_of(ps, reg::kPcBinningCommand, 1);
  CHECK(binning.size() == 2 && binning[0] == 1 && binning[1] == 0);
  CHECK_EQ(count_type3(ps, kIbPfd, 1), bins + 1);
  // The binning buffer's initiators keep IGNORE_VISIBILITY; the rendering buffer's (clear and two draws, in every bin) use the stream.
  const std::vector<uint32_t> all = initiators(ps, 2);
  uint32_t use = 0, ignore = 0;
  for (uint32_t i : all) {
    use += (i >> 8 & 3) == 1;
    ignore += (i >> 8 & 3) == 0;
  }
  CHECK(use == 3 * bins && ignore == 3);
  // The binning-pass programs set SP_SP_CTRL_REG.BINNING_PASS.
  CHECK(contains(writes_of(ps, reg::kSpSpCtrlReg, 2), kSpSpCtrl | reg::kSpSpCtrlReg_BinningPass.place(1)));
  CHECK(rig.gpu.bad_accesses == 0 && !rig.gpu.faulted);
  gd.destroy_command_buffer(cb);
}

void test_system_memory() {
  Rig rig(kA420);
  AdrenoA4xxGraphicsDevice& gd = *rig.gd;
  graphics::IImage* color = color_image(gd, 40, 24, graphics::Format::R8G8B8A8Unorm);
  Program p = make_program(gd);
  graphics::IBuffer* vb = vertices(gd);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  record_pass(cb, color, nullptr, p, vb);
  const uint64_t from = rig.mark();
  CHECK(gd.submit(cb) && gd.jobs_submitted() == 1);
  const std::vector<Packet> ps = rig.packets(from);
  CHECK_EQ(count_type3(ps, kSetBin), 0);
  CHECK(contains(writes_of(ps, reg::kRbModeControl, 1), 0x00c00000u));
  CHECK(contains(writes_of(ps, reg::kRbMrtBase(0), 1), gd.gpu_address(color)));
  CHECK_EQ(count_type3(ps, kIbPfd, 1), 1);
  CHECK_EQ(initiators(ps, 2).size(), 2);
  CHECK(rig.gpu.bad_accesses == 0 && !rig.gpu.faulted);
  gd.destroy_command_buffer(cb);
}

void test_textures() {
  Rig rig(kA405);
  AdrenoA4xxGraphicsDevice& gd = *rig.gd;
  graphics::IImage* color = color_image(gd, 32, 32);
  graphics::IImage* texture = color_image(gd, 16, 16, graphics::Format::R8G8B8A8Unorm, graphics::kImageSampled, 5);
  Program p = make_program(gd, kTexFs, 1);
  graphics::IBuffer* vb = vertices(gd);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(texture && p.pipeline);
  auto record = [&](graphics::IImage* tex, graphics::SamplerDesc sampler, bool bind) {
    cb->begin();
    graphics::RenderPassBegin pass;
    pass.color = color;
    cb->begin_render_pass(pass);
    cb->bind_pipeline(p.pipeline);
    cb->bind_vertex_buffer(vb, 0);
    if (bind) cb->bind_texture(0, tex, sampler);
    cb->draw(3, 0);
    cb->end_render_pass();
  };
  graphics::SamplerDesc sampler;
  sampler.filter = graphics::Filter::Linear;
  sampler.mip_filter = graphics::MipFilter::Linear;
  sampler.address_u = graphics::AddressMode::MirrorRepeat;
  record(texture, sampler, true);
  const uint64_t from = rig.mark();
  CHECK(gd.submit(cb));
  const std::vector<Packet> ps = rig.packets(from);
  CHECK(load_state_has(ps, {gd.gpu_address(texture)}));
  CHECK(contains(writes_of(ps, reg::kTpl1TpFsTexCount, 2), reg::kTpl1TpFsTexCount_Fs.place(1)));
  // Refusals: no texture bound, a border mode, anisotropy, the pass's own target, a depth image.
  record(texture, sampler, false);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::TextureRefused);
  graphics::SamplerDesc border = sampler;
  border.address_v = graphics::AddressMode::ClampToBorder;
  record(texture, border, true);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::TextureRefused);
  graphics::SamplerDesc aniso = sampler;
  aniso.max_anisotropy = 4;
  record(texture, aniso, true);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::TextureRefused);
  record(color, sampler, true);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  graphics::IImage* depth = depth_image(gd, 32, 32, false);
  record(depth, sampler, true);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::TextureRefused);
  // A view of levels 1-2.
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = color;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb, 0);
  graphics::TextureView view;
  view.base_level = 1;
  view.level_count = 2;
  view.layer_count = 1;
  cb->bind_texture_view(0, texture, sampler, view);
  cb->draw(3, 0);
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  gd.destroy_command_buffer(cb);
}

void test_split_frames_and_jobs() {
  {
    // A small rendering buffer: the pass runs as several frames, each after the first restoring its target.
    GdOptions options;
    options.draw_ib_dwords = 1200;
    Rig rig(kA405, options);
    AdrenoA4xxGraphicsDevice& gd = *rig.gd;
    graphics::IImage* color = color_image(gd, 64, 64);
    Program p = make_program(gd);
    graphics::IBuffer* vb = vertices(gd);
    graphics::ICommandBuffer* cb = gd.create_command_buffer();
    record_pass(cb, color, nullptr, p, vb, 40);
    const uint64_t from = rig.mark();
    CHECK(gd.submit(cb));
    CHECK(gd.frames_run() > 1 && gd.jobs_submitted() == gd.frames_run());
    const std::vector<Packet> ps = rig.packets(from);
    CHECK_EQ(count_type3(ps, kMemWrite, 1), gd.frames_run() - 1);   // (one bin a frame; the first frame clears)
    CHECK_EQ(initiators(ps, 2).size(), 41);
    gd.destroy_command_buffer(cb);
  }
  {
    // A small main buffer: one frame of many bins runs as several jobs, each with its own batch start and tile setup.
    GdOptions options;
    options.main_ib_dwords = 2000;
    Rig rig(kA405, options);
    AdrenoA4xxGraphicsDevice& gd = *rig.gd;
    graphics::IImage* color = color_image(gd, 2048, 1024);
    Program p = make_program(gd);
    graphics::IBuffer* vb = vertices(gd);
    graphics::ICommandBuffer* cb = gd.create_command_buffer();
    record_pass(cb, color, nullptr, p, vb);
    const uint64_t from = rig.mark();
    CHECK(gd.submit(cb));
    CHECK(gd.frames_run() == 1 && gd.jobs_submitted() > 1);
    const std::vector<Packet> ps = rig.packets(from);
    CHECK_EQ(count_type3(ps, kSetBin, 1), gd.last_bins());
    CHECK_EQ(writes_of(ps, reg::kVscBinSize, 1).size(), gd.jobs_submitted());
    gd.destroy_command_buffer(cb);
  }
}

void test_failures() {
  Rig rig(kA405);
  AdrenoA4xxGraphicsDevice& gd = *rig.gd;
  graphics::IImage* color = color_image(gd, 32, 32);
  graphics::IImage* other = color_image(gd, 16, 16);
  Program p = make_program(gd);
  graphics::IBuffer* vb = vertices(gd);
  graphics::IBuffer* small = gd.create_buffer(40, graphics::kBufferVertex);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  // Not one of the device's.
  graphics::CommandRecorder foreign(rig.arena);
  foreign.begin();
  CHECK(!gd.submit(&foreign) && gd.failure() == GdFailure::NotRecorded && gd.last_submit_failure() != 0);
  CHECK(!gd.submit(nullptr) && gd.failure() == GdFailure::NotRecorded);
  // A draw outside a pass; a pass without targets; targets of different sizes; a pass that never ends.
  cb->begin();
  cb->bind_pipeline(p.pipeline);
  cb->draw(3, 0);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  cb->begin();
  cb->begin_render_pass(graphics::RenderPassBegin{});
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  graphics::IImage* depth = depth_image(gd, 16, 16, false);
  cb->begin();
  graphics::RenderPassBegin mismatch;
  mismatch.color = color;
  mismatch.depth = depth;
  cb->begin_render_pass(mismatch);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = color;
  cb->begin_render_pass(pass);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  // No pipeline; a vertex buffer too small for the draw; no vertex buffer.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->draw(3, 0);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(small, 0);
  cb->draw(3, 0);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->draw(3, 0);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  // Instancing, and a command whose feature is not offered.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb, 0);
  cb->draw(3, 0, 2, 0);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::Unsupported);
  cb->begin();
  cb->dispatch(1, 1, 1);
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::Unsupported);
  // Nothing drawn: no vertices, a scissor outside the pass.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb, 0);
  cb->set_scissor(graphics::Rect2D{100, 100, 10, 10});
  cb->draw(3, 0);
  cb->draw(0, 0);
  cb->end_render_pass();
  const uint64_t jobs = gd.jobs_submitted();
  CHECK(gd.submit(cb) && gd.jobs_submitted() == jobs + 1);   // (the clear still runs)
  // present(): without a display, of a depth image, of an image without kImagePresent.
  CHECK(!gd.present(color) && !gd.present(depth));
  // The GPU hangs: the job fails (the GPU is recovered or given up).
  rig.gpu.hung = true;
  record_pass(cb, other, nullptr, p, vb);
  CHECK(!gd.submit(cb) && (gd.failure() == GdFailure::JobFailed || gd.failure() == GdFailure::SubmitRefused));
  gd.destroy_command_buffer(cb);
}

void test_present_and_leaks() {
  struct Display final : hardware::IGraphicsProcessingUnit {
    const char* name() const override { return "test"; }
    bool initialize() override { return true; }
    void shutdown() override {}
    uint32_t mode_count() const override { return 1; }
    bool mode_info(uint32_t, hardware::DisplayMode*) const override { return false; }
    uint32_t current_mode() const override { return 0; }
    bool set_mode(uint32_t) override { return true; }
    uint32_t width() const override { return 64; }
    uint32_t height() const override { return 64; }
    void put_pixel(uint32_t, uint32_t, uint32_t) override {}
    void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void clear(uint32_t) override {}
    uint32_t glyph_width() const override { return 8; }
    uint32_t glyph_height() const override { return 16; }
    void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
    void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
    void blit(uint32_t, uint32_t, uint32_t w, uint32_t h, const uint32_t* pixels, uint32_t) override {
      blits++;
      first = pixels[0];
      size = w * h;
    }
    void present() override { presents++; }
    uint32_t blits = 0, presents = 0, first = 0, size = 0;
  } display;
  Rig rig(kA405);
  const uint64_t before = rig.arena.live_device_allocations();
  {
    AdrenoA4xxGraphicsDevice gd(rig.arena, rig.dev);
    CHECK(gd.initialize() && gd.initialize());
    gd.set_display(&display);
    graphics::IImage* image = color_image(gd, 8, 4);
    std::vector<uint32_t> px(32, 0xff336699u);
    CHECK(image->write_pixels(ArrayView<const uint32_t>(px.data(), 32)) && gd.present(image));
    CHECK(display.blits == 1 && display.presents == 1 && display.first == 0xff336699u && display.size == 32);
    Program p = make_program(gd);
    graphics::IBuffer* vb = vertices(gd);
    graphics::ICommandBuffer* cb = gd.create_command_buffer();
    record_pass(cb, image, nullptr, p, vb);
    CHECK(gd.submit(cb));
    // Everything left for the destructor.
  }
  CHECK_EQ(rig.arena.live_device_allocations(), before);
  // Out of memory at initialize: nothing stays allocated.
  uint32_t refused = 0;
  bool got_through = false;
  for (uint32_t n = 0; n < 8 && !got_through; ++n) {
    AdrenoA4xxGraphicsDevice gd(rig.arena, rig.dev);
    rig.arena.fail_after(n, true);
    got_through = gd.initialize();
    rig.arena.clear_failures();
    if (!got_through) {
      ++refused;
      CHECK(!gd.ready() && !gd.create_command_buffer());
      CHECK_EQ(rig.arena.live_device_allocations(), before);
    }
  }
  CHECK(got_through && refused == 4);   // (the code, the helper buffer, the streams and the visibility streams)
  CHECK_EQ(rig.arena.live_device_allocations(), before);
}

}  // namespace

int main() {
  test_info_and_resources();
  test_pipelines();
  test_cleared_gmem_pass();
  test_restore_depth_stencil();
  test_binning();
  test_system_memory();
  test_textures();
  test_split_frames_and_jobs();
  test_failures();
  test_present_and_leaks();
  if (g_failed) {
    printf("AdrenoA4xxGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxGraphicsDeviceTest: all passed\n");
  return 0;
}
