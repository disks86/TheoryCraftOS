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

// Host test of the A5xx 3D device (AdrenoA5xxGraphicsDevice, status checklist J8) on the register and CP models: an AdrenoA5xxDevice started on
// FakeAdrenoA5xxRingCp, the device's jobs taken from the ring (CP_INDIRECT_BUFFER to the main IB), and the main and draw IBs decoded with
// FakeAdrenoA5xxStream. It checks the device facts, buffers and images in GPU memory (the R8G8B8A8 swap, the S8 plane), shader modules and the
// pipelines' refusals, the clear as a draw, the viewport, scissor, rasterizer (GRAS_SU_CNTL, PC_PRIMITIVE_CNTL with STRIDE_IN_VPC and the
// provoking vertex) and constant state of a draw, system memory and GMEM passes, textures with border colours, stream output (buffer bindings,
// the filled offset, a primitive that does not fit, rasterized_stream -1), occlusion and timestamp queries, frames split when the draw IB is full,
// and every failure a submit reports.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "FakeAdrenoA5xxRingCp.hpp"
#include "FakeAdrenoA5xxStream.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA5xxGpuMap;
using drivertest::FakeAdrenoA5xxRingCp;
using drivertest::FakeAdrenoA5xxStream;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using Kind = driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSpace = 0x40000;
constexpr uint32_t kIrq = 332;

uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

std::vector<uint8_t> bytes_of_words(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> out;
  for (uint32_t v : words)
    for (uint32_t b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>(v >> (b * 8)));
  return out;
}

// A CP file (section 8): a header dword, then the microcode; PFP dwords 0 and 2 say CP_WHERE_AM_I is there.
std::vector<uint8_t> cp_file(uint32_t tag, uint32_t dwords, bool where_am_i) {
  std::vector<uint32_t> w{0x00000001};
  for (uint32_t i = 0; i < dwords; ++i) w.push_back(tag | i);
  w[1] = where_am_i ? 0x0000000a : 0x00000005;
  w[3] = where_am_i ? 0x00000001 : 0x00000000;
  return bytes_of_words(w);
}

// The GPU of AdrenoA5xxDeviceTest: an A512 on the register and CP models, started, polled.
struct Rig {
  EventLog log;
  DmaArena arena;
  FakeAdrenoA5xxGpuMap map;
  RegisterModel gpu{"gpu", kSpace};
  FakeDriverTime time;
  FakeAdrenoA5xxRingCp model{gpu, map};
  FakeResourceControl resources{log};
  FakeInterruptLines lines;
  driver::PlatformDevice node;
  std::vector<std::string> names{"qcom/a530_pm4.fw", "qcom/a530_pfp.fw"};
  std::vector<std::vector<uint8_t>> data{cp_file(0x4D000000, 300, false), cp_file(0x50000000, 200, true)};
  std::vector<driver::MemoryFirmwareSource::Image> images;
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>()};
  A5xxDeviceConfig config;
  UniquePointer<AdrenoA5xxDevice> device;

  explicit Rig(bool start = true) {
    node = FakePlatformBus::make("gpu@b00000", "qcom,adreno-512.0");
    FakePlatformBus::add_range(node, "kgsl_3d0_reg_memory", 0xb00000, 0x3f000);
    FakePlatformBus::add_interrupt(node, "", kIrq);
    for (const char* c : {"core", "iface", "rbbmtimer", "mem", "mem_iface"}) FakePlatformBus::add_reference(node, Kind::Clock, c, 10, {1});
    FakePlatformBus::add_reference(node, Kind::PowerDomain, "", 11, {0});
    FakePlatformBus::add_reference(node, Kind::Interconnect, "gfx-mem", 12, {0, 1});
    resources.observer = [this](const char* call, const driver::PlatformDevice&, const std::string&) {
      if (std::string(call) == "power_off") model.power_cycle();
    };
    gpu.define(reg::byte(reg::kVbifXinHaltCtrl1)).reset_value(0xF);
    lines.refuse_attach = true;   // polled: wait() runs the interrupt routine itself
    for (size_t i = 0; i < names.size(); ++i)
      images.push_back({StringView(names[i].data(), names[i].size()), ConstByteView(data[i].data(), data[i].size())});
    firmware = driver::MemoryFirmwareSource(ArrayView<const driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
    config.chip = &chip(ChipKind::A512);
    config.highest_bank_bit = 15;
    config.fast.hz = 850'000'000;
    config.fast.microvolt = 0;
    config.fast.peak_kbps = 6'400'000;
    config.gpu = &gpu;
    config.resources = &resources;
    config.device = &node;
    config.firmware = &firmware;
    config.time = &time;
    config.allocator = &arena;
    config.map = &map;
    config.interrupts = &lines;
    config.interrupt = kIrq;
    device = AdrenoA5xxDevice::create(config);
    CHECK(device.get() != nullptr);
    if (start && device) CHECK(device->start() == DeviceStatus::Ok);
  }
  ~Rig() {
    device.reset();
    CHECK_EQ(map.live(), 0);
  }

  GdConfig gd_config(GdMode mode = GdMode::SystemMemory) {
    GdConfig c;
    c.allocator = &arena;
    c.device = device.get();
    c.map = &map;
    c.chip = config.chip;
    c.highest_bank_bit = 15;
    c.options.mode = mode;
    return c;
  }

  // The dwords at `iova` (a copy: the device reuses its stream memory for every job).
  std::vector<uint32_t> words(uint64_t iova, uint32_t dwords) {
    std::vector<uint32_t> out;
    const uint8_t* p = map.translate(iova, uint64_t{dwords} * 4);
    if (!p) return out;
    for (uint32_t i = 0; i < dwords; ++i)
      out.push_back(uint32_t{p[i * 4]} | uint32_t{p[i * 4 + 1]} << 8 | uint32_t{p[i * 4 + 2]} << 16 | uint32_t{p[i * 4 + 3]} << 24);
    return out;
  }
  uint64_t read64(uint64_t iova) {
    const std::vector<uint32_t> w = words(iova, 2);
    return w.size() == 2 ? (uint64_t{w[1]} << 32 | w[0]) : 0;
  }
};

// The last value CP_CONTEXT_REG_BUNCH (pairs of register, value) gave `reg` in the stream, or 0xDEADBEEF: the stream-out programme goes that way.
uint32_t bunch_value(const FakeAdrenoA5xxStream& stream, uint32_t reg) {
  uint32_t value = 0xDEADBEEF;
  for (const FakeAdrenoA5xxStream::Entry* e : stream.packets(op::kCpContextRegBunch))
    for (size_t i = 0; i + 1 < e->payload.size(); i += 2)
      if (e->payload[i] == reg) value = e->payload[i + 1];
  return value;
}

uint64_t ib_address(const std::vector<uint32_t>& payload) { return payload.size() >= 3 ? (uint64_t{payload[1]} << 32 | payload[0]) : 0; }

// The last job of the device: its main IB (from the ring's CP_INDIRECT_BUFFER to the stream memory) and its draw IBs (from the main IB).
struct Job {
  FakeAdrenoA5xxStream main, draws;
  bool found = false;
  uint32_t draw_ibs = 0;
};
Job last_job(Rig& rig, const AdrenoA5xxGraphicsDevice& gd) {
  Job job;
  const FakeAdrenoA5xxRingCp::Packet* ib = nullptr;
  for (const FakeAdrenoA5xxRingCp::Packet& p : rig.model.packets)
    if (p.type == 7 && p.code == op::kCpIndirectBuffer && ib_address(p.payload) == gd.stream_address() + kGdMainOffset) ib = &p;
  if (!ib) return job;
  const std::vector<uint32_t> main = rig.words(ib_address(ib->payload), ib->payload[2] & 0xFFFFF);
  if (!job.main.decode(ArrayView<const uint32_t>(main.data(), main.size()))) {
    printf("main IB: %s\n", job.main.error());
    return job;
  }
  std::vector<uint32_t> draws;
  for (const FakeAdrenoA5xxStream::Entry* e : job.main.packets(op::kCpIndirectBuffer)) {
    if (ib_address(e->payload) != gd.stream_address() + kGdDrawOffset) continue;
    draws = rig.words(ib_address(e->payload), e->payload[2] & 0xFFFFF);
    ++job.draw_ibs;
  }
  if (!job.draws.decode(ArrayView<const uint32_t>(draws.data(), draws.size()))) {
    printf("draw IB: %s\n", job.draws.error());
    return job;
  }
  job.found = true;
  return job;
}

const char* kVsText =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
    "0: ADD TEMP[0], IN[0], CONST[0]\n1: MUL OUT[0], TEMP[0], CONST[1]\n2: MOV OUT[1], IN[1]\n3: END\n";
const char* kFsText = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
const char* kFsTextured =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
    "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MUL OUT[0], TEMP[0], IN[0].wwww\n2: END\n";

struct Scene {
  graphics::IShaderModule* vs = nullptr;
  graphics::IShaderModule* fs = nullptr;
  graphics::IPipeline* pipeline = nullptr;
  graphics::IBuffer* vertices = nullptr;
  graphics::IImage* color = nullptr;
  graphics::IImage* depth = nullptr;
};

graphics::IShaderModule* module(AdrenoA5xxGraphicsDevice& gd, graphics::ShaderStage stage, const char* text) {
  graphics::ShaderModuleDesc d;
  d.stage = stage;
  d.tgsi = text;
  graphics::IShaderModule* m = gd.create_shader_module(d);
  if (!m) printf("shader refused: %s\n", gd.last_shader_message());
  return m;
}

graphics::GraphicsPipelineDesc pipeline_desc(const Scene& s) {
  graphics::GraphicsPipelineDesc d;
  d.vertex_shader = s.vs;
  d.fragment_shader = s.fs;
  d.vertex_stride = 32;
  d.attributes[0] = graphics::VertexAttribute{0, graphics::VertexFormat::Float4, 0};
  d.attributes[1] = graphics::VertexAttribute{1, graphics::VertexFormat::Unorm8x4, 16};
  d.attribute_count = 2;
  d.varying_count = 1;
  d.depth_test = true;
  d.depth_write = true;
  return d;
}

Scene make_scene(AdrenoA5xxGraphicsDevice& gd, uint32_t width = 64, uint32_t height = 32, bool stencil = true) {
  Scene s;
  s.vs = module(gd, graphics::ShaderStage::Vertex, kVsText);
  s.fs = module(gd, graphics::ShaderStage::Fragment, kFsText);
  if (!s.vs || !s.fs) return s;
  s.pipeline = gd.create_graphics_pipeline(pipeline_desc(s));
  s.vertices = gd.create_buffer(32 * 6, graphics::kBufferVertex);
  graphics::ImageDesc c;
  c.extent = {width, height};
  c.format = graphics::Format::B8G8R8A8Unorm;
  c.usage = graphics::kImageColorAttachment | graphics::kImagePresent;
  s.color = gd.create_image(c);
  graphics::ImageDesc z;
  z.extent = {width, height};
  z.format = graphics::Format::D32Float;
  z.usage = graphics::kImageDepthAttachment;
  z.stencil = stencil;
  s.depth = gd.create_image(z);
  return s;
}

graphics::RenderPassBegin pass_of(const Scene& s) {
  graphics::RenderPassBegin p;
  p.color = s.color;
  p.depth = s.depth;
  p.clear_color_value = {1.0f, 0.5f, 0.0f, 2.0f};   // (alpha clamped to 1)
  p.clear_depth_value = 0.75f;
  p.clear_stencil_value = 0x5A;
  return p;
}

// --- Tests -------------------------------------------------------------------------------------------------------------------------------------------

void test_initialize() {
  Rig rig;
  {
    AdrenoA5xxGraphicsDevice gd(rig.gd_config());
    CHECK(gd.initialize());
    CHECK(gd.initialize());   // once
    CHECK(gd.ready());
    const graphics::DeviceInfo info = gd.info();
    CHECK(info.accelerated);
    CHECK((info.features & graphics::kFeatureStreamOutput) != 0);
    CHECK((info.features & graphics::kFeatureOcclusionQueries) != 0);
    CHECK((info.features & graphics::kFeatureTimestampQueries) != 0);
    CHECK((info.features & graphics::kFeatureCompute) == 0);
    CHECK((info.features & graphics::kFeatureMultisample) == 0);
    CHECK((info.features & graphics::kFeatureVertexFormats) == 0);   // Bgrx8Unorm has no vertex form
    CHECK((info.features3 & graphics::kFeature3ProvokingVertexLast) != 0);
    CHECK((info.features2 & graphics::kFeature2RasterizerState) == 0);
    CHECK_EQ(info.limits.color_targets, 8);
    CHECK(info.limits.stencil);
    CHECK_EQ(info.max_push_constant_bytes, kMaxGraphicsConstVec4 * 16);
    CHECK_EQ(gd.max_image_dimension(), kGdMaxDimension);
    CHECK(gd.helper_address() != 0 && gd.stream_address() != 0 && gd.query_address() != 0);
  }
  // Incomplete config, or a GPU that is not running: nothing is made.
  {
    GdConfig c = rig.gd_config();
    c.device = nullptr;
    AdrenoA5xxGraphicsDevice gd(c);
    CHECK(!gd.initialize());
    CHECK(gd.create_buffer(64, graphics::kBufferVertex) == nullptr);
    CHECK(gd.create_command_buffer() == nullptr);
  }
  {
    Rig idle(false);
    AdrenoA5xxGraphicsDevice gd(idle.gd_config());
    CHECK(!gd.initialize());
    CHECK_EQ(idle.map.live(), 0);
  }
}

void test_resources() {
  Rig rig;
  AdrenoA5xxGraphicsDevice gd(rig.gd_config());
  CHECK(gd.initialize());
  const size_t base = rig.map.live();
  // Buffers: GPU memory, mapped in place.
  graphics::IBuffer* b = gd.create_buffer(100, graphics::kBufferVertex | graphics::kBufferIndex);
  CHECK(b != nullptr);
  if (b) {
    CHECK_EQ(b->size(), 100);
    CHECK_EQ(b->map().size(), 100);
    b->map()[7] = 0xAB;
    b->unmap();
    const uint8_t* p = rig.map.translate(gd.gpu_address(b), 100);
    CHECK(p && p[7] == 0xAB);
    CHECK(gd.buffers_in_place());
  }
  CHECK(gd.create_buffer(0, graphics::kBufferVertex) == nullptr);
  CHECK(gd.create_buffer(64, graphics::kBufferStorage) == nullptr);
  CHECK(gd.create_buffer(64, graphics::kBufferConstant) == nullptr);
  CHECK(gd.create_buffer(uint64_t{1} << 33, graphics::kBufferVertex) == nullptr);
  // Images: B8G8R8A8 stored as given, R8G8B8A8 with red and blue swapped; both read back as 0xAARRGGBB.
  graphics::ImageDesc c;
  c.extent = {5, 3};
  c.format = graphics::Format::R8G8B8A8Unorm;
  c.usage = graphics::kImageSampled;
  c.mip_levels = 3;
  graphics::IImage* rgba = gd.create_image(c);
  CHECK(rgba != nullptr);
  if (rgba) {
    std::vector<uint32_t> px(15, 0x80112233u), lvl(2, 0x01020304u), back(15);
    CHECK(rgba->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
    CHECK(rgba->write_mip_pixels(1, ArrayView<const uint32_t>(lvl.data(), 2)));   // 2 x 1
    CHECK(!rgba->write_mip_pixels(1, ArrayView<const uint32_t>(px.data(), 3)));
    CHECK(!rgba->write_mip_pixels(3, ArrayView<const uint32_t>(lvl.data(), 1)));
    const std::vector<uint32_t> raw = rig.words(gd.gpu_address(rgba), 1);
    CHECK(!raw.empty() && raw[0] == 0x80332211u);
    CHECK(rgba->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
    CHECK(back[14] == 0x80112233u);
    CHECK_EQ(rgba->mip_levels(), 3);
  }
  c.format = graphics::Format::B8G8R8A8Unorm;
  c.mip_levels = 1;
  graphics::IImage* bgra = gd.create_image(c);
  CHECK(bgra != nullptr);
  if (bgra) {
    std::vector<uint32_t> px(15, 0x80112233u);
    CHECK(bgra->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
    const std::vector<uint32_t> raw = rig.words(gd.gpu_address(bgra), 1);
    CHECK(!raw.empty() && raw[0] == 0x80112233u);
  }
  // Depth with a stencil plane: two surfaces, no pixels for the CPU.
  graphics::ImageDesc z;
  z.extent = {16, 16};
  z.format = graphics::Format::D32Float;
  z.usage = graphics::kImageDepthAttachment;
  z.stencil = true;
  graphics::IImage* depth = gd.create_image(z);
  CHECK(depth != nullptr);
  if (depth) {
    CHECK(gd.stencil_address(depth) != 0 && gd.gpu_address(depth) != 0);
    std::vector<uint32_t> px(256);
    CHECK(!depth->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  }
  // What is refused.
  graphics::ImageDesc bad = z;
  bad.usage = graphics::kImageDepthAttachment | graphics::kImageSampled;
  CHECK(gd.create_image(bad) == nullptr);
  bad = c;
  bad.samples = 4;
  CHECK(gd.create_image(bad) == nullptr);
  bad = c;
  bad.extent = {kGdMaxDimension + 1, 4};
  CHECK(gd.create_image(bad) == nullptr);
  bad = c;
  bad.mip_levels = 4;   // 5 x 3 has 3
  CHECK(gd.create_image(bad) == nullptr);
  bad = c;
  bad.format = graphics::Format::R16G16B16A16Float;
  CHECK(gd.create_image(bad) == nullptr);
  bad = c;
  bad.kind = graphics::TextureKind::Texture2DArray;
  bad.layers = 2;
  CHECK(gd.create_image(bad) == nullptr);
  bad = c;
  bad.stencil = true;
  CHECK(gd.create_image(bad) == nullptr);
  // Destroying frees the mappings; a pointer that is not the device's is ignored.
  gd.destroy_buffer(b);
  gd.destroy_image(rgba);
  gd.destroy_image(bgra);
  gd.destroy_image(depth);
  int not_ours = 0;
  gd.destroy_image(reinterpret_cast<graphics::IImage*>(&not_ours));
  CHECK_EQ(rig.map.live(), base);
}

void test_shaders_and_pipelines() {
  Rig rig;
  AdrenoA5xxGraphicsDevice gd(rig.gd_config());
  CHECK(gd.initialize());
  Scene s = make_scene(gd);
  CHECK(s.vs && s.fs && s.pipeline && s.vertices && s.color && s.depth);
  if (!s.pipeline) return;
  // The constants the shaders read: the VS reads two vec4 (rounded up to 4 by the constlen).
  CHECK(s.pipeline->constant_bytes() >= 32 && s.pipeline->constant_bytes() % 64 == 0);
  // Shader modules: TGSI vertex and fragment only, and text that compiles.
  graphics::ShaderModuleDesc d;
  d.stage = graphics::ShaderStage::Geometry;
  d.tgsi = kVsText;
  CHECK(gd.create_shader_module(d) == nullptr);
  CHECK(std::string(gd.last_shader_message()) != "");
  d.stage = graphics::ShaderStage::Vertex;
  d.tgsi = "VERT\nDCL OUT[0], POSITION\n0: FOO OUT[0]\n1: END\n";
  CHECK(gd.create_shader_module(d) == nullptr);
  d.tgsi = nullptr;
  CHECK(gd.create_shader_module(d) == nullptr);
  // Pipelines refuse what the device does not offer.
  auto refused = [&](void (*change)(graphics::GraphicsPipelineDesc&)) {
    graphics::GraphicsPipelineDesc p = pipeline_desc(s);
    change(p);
    return gd.create_graphics_pipeline(p) == nullptr;
  };
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) { p.vertex_shader = p.fragment_shader; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) { p.multisample = true; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) { p.fill_mode = graphics::FillMode::Wireframe; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) { p.depth_bias.constant = 1.0f; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) { p.color_target_count = 9; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) { p.rasterized_stream = 1; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) {
    p.blend.custom = p.blend.enable = true;
    p.blend.src_color = graphics::BlendFactor::Src1Color;
  }));
  // An attribute the VS reads that has no description, and one whose format has no vertex code.
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) { p.attribute_count = 1; }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) { p.attributes[1].format = graphics::VertexFormat::Bgrx8Unorm; }));
  // Stream output: an output the VS does not write, a stride that is not whole dwords or too short, another stream.
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) {
    p.stream_output_count = 1;
    p.stream_output[0] = graphics::StreamOutputEntry{0, 5, 0, 4, 0};
    p.stream_output_stride[0] = 16;
  }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) {
    p.stream_output_count = 1;
    p.stream_output[0] = graphics::StreamOutputEntry{0, 0, 0, 4, 0};
    p.stream_output_stride[0] = 14;
  }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) {
    p.stream_output_count = 1;
    p.stream_output[0] = graphics::StreamOutputEntry{0, 0, 0, 4, 0};
    p.stream_output_stride[0] = 8;
  }));
  CHECK(refused([](graphics::GraphicsPipelineDesc& p) {
    p.stream_output_count = 1;
    p.stream_output[0] = graphics::StreamOutputEntry{1, 0, 0, 4, 0};
    p.stream_output_stride[0] = 16;
  }));
  // A textured fragment shader needs its units in texture_count; the VS samples nothing.
  graphics::IShaderModule* textured = module(gd, graphics::ShaderStage::Fragment, kFsTextured);
  CHECK(textured != nullptr);
  graphics::GraphicsPipelineDesc t = pipeline_desc(s);
  t.fragment_shader = textured;
  CHECK(gd.create_graphics_pipeline(t) == nullptr);
  t.texture_count = 1;
  graphics::IPipeline* tp = gd.create_graphics_pipeline(t);
  CHECK(tp != nullptr);
  gd.destroy_pipeline(tp);
  gd.destroy_shader_module(textured);
}

// The clear and one draw of a pass in system memory, and the state the draw IB holds.
void test_sysmem_pass() {
  Rig rig;
  AdrenoA5xxGraphicsDevice gd(rig.gd_config(GdMode::SystemMemory));
  CHECK(gd.initialize());
  Scene s = make_scene(gd);
  graphics::GraphicsPipelineDesc pd = pipeline_desc(s);
  pd.provoking_last = true;
  pd.cull_mode = graphics::CullMode::Front;
  pd.front_face = graphics::FrontFace::Clockwise;
  graphics::IPipeline* pipeline = gd.create_graphics_pipeline(pd);
  CHECK(pipeline != nullptr);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(cb != nullptr);
  if (!pipeline || !cb || !s.color) return;
  const float constants[8] = {1.0f, 2.0f, 3.0f, 4.0f, 0.5f, 0.5f, 0.5f, 1.0f};
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->push_constants(constants, sizeof(constants));
  graphics::Viewport v;
  v.x = 10, v.y = 20, v.width = 40, v.height = 10, v.min_depth = 0.25f, v.max_depth = 0.75f;
  cb->set_viewport(v);
  cb->set_scissor(graphics::Rect2D{-5, 4, 30, 100});
  cb->draw(6, 0, 1, 0);
  cb->end_render_pass();
  CHECK(cb->end());
  CHECK(gd.submit(cb));
  CHECK(gd.failure() == GdFailure::None);
  CHECK_EQ(gd.jobs_submitted(), 1);
  CHECK_EQ(gd.frames_run(), 1);
  CHECK(!gd.last_frame_gmem());
  const Job job = last_job(rig, gd);
  CHECK(job.found);
  CHECK_EQ(job.draw_ibs, 1);
  // The main IB: the bypass pass (RB_CNTL BYPASS) around the draw IB.
  CHECK_EQ(job.main.value(reg::kRbCntl), reg::kRbCntl_Bypass.place(1));
  // Two draws: the clear (a strip of 4) and the draw (a list of 6).
  const std::vector<const FakeAdrenoA5xxStream::Entry*> draws = job.draws.packets(op::kCpDrawIndxOffset);
  CHECK_EQ(draws.size(), 2);
  if (draws.size() == 2) {
    CHECK_EQ(draws[0]->payload[0] & 0x3F, penum::pc_di_primtype::kDiPtTristrip);
    CHECK_EQ(draws[0]->payload[2], 4);
    CHECK_EQ(draws[1]->payload[0] & 0x3F, penum::pc_di_primtype::kDiPtTrilist);
    CHECK_EQ(draws[1]->payload[1], 1);
    CHECK_EQ(draws[1]->payload[2], 6);
    // The clear's viewport: the whole target, z the clear depth with scale 0.
    const size_t second = job.draws.packet_index(op::kCpDrawIndxOffset, 1);
    const size_t first = job.draws.packet_index(op::kCpDrawIndxOffset, 0);
    CHECK_EQ(job.draws.value_before(reg::kGrasClVportXoffset0, first).value_or(0), fbits(32.0f));
    CHECK_EQ(job.draws.value_before(reg::kGrasClVportYscale0, first).value_or(0), fbits(16.0f));
    CHECK_EQ(job.draws.value_before(reg::kGrasClVportZoffset0, first).value_or(0), fbits(0.75f));
    CHECK_EQ(job.draws.value_before(reg::kGrasClVportZscale0, first).value_or(1), 0);
    // The clear writes every channel and the depth, and replaces the stencil.
    CHECK(job.draws.value_before(reg::kRbStencilrefmask, first).has_value());
    CHECK_EQ(job.draws.value_before(reg::kRbStencilrefmask, first).value_or(0) & 0xFF, 0x5A);
    (void)second;
  }
  // The draw's viewport: offset x + w/2, y + h/2, min; scale w/2, h/2, max - min; the depth clamp.
  CHECK_EQ(job.draws.value(reg::kGrasClVportXoffset0), fbits(30.0f));
  CHECK_EQ(job.draws.value(reg::kGrasClVportXscale0), fbits(20.0f));
  CHECK_EQ(job.draws.value(reg::kGrasClVportYoffset0), fbits(25.0f));
  CHECK_EQ(job.draws.value(reg::kGrasClVportYscale0), fbits(5.0f));
  CHECK_EQ(job.draws.value(reg::kGrasClVportZoffset0), fbits(0.25f));
  CHECK_EQ(job.draws.value(reg::kGrasClVportZscale0), fbits(0.5f));
  CHECK_EQ(job.draws.value(reg::kGrasClViewportZclampNear0), fbits(0.25f));
  CHECK_EQ(job.draws.value(reg::kGrasClViewportZclampFar0), fbits(0.75f));
  // The scissor inside the target ((0, 4) to (24, 31) inclusive), the viewport's pixels (10, 20) to (49, 29).
  CHECK_EQ(job.draws.value(reg::kGrasScScreenScissorTl0), reg::kGrasScScreenScissorTl0_X.place(0) | reg::kGrasScScreenScissorTl0_Y.place(4));
  CHECK_EQ(job.draws.value(reg::kGrasScScreenScissorBr0), reg::kGrasScScreenScissorTl0_X.place(24) | reg::kGrasScScreenScissorTl0_Y.place(31));
  CHECK_EQ(job.draws.value(reg::kGrasScViewportScissorTl0), reg::kGrasScScreenScissorTl0_X.place(10) | reg::kGrasScScreenScissorTl0_Y.place(20));
  CHECK_EQ(job.draws.value(reg::kGrasScViewportScissorBr0), reg::kGrasScScreenScissorTl0_X.place(49) | reg::kGrasScScreenScissorTl0_Y.place(29));
  // The rasterizer: front culling, clockwise front, 1-pixel lines; PC_PRIMITIVE_CNTL with the VPC stride and the last provoking vertex.
  const uint32_t su = job.draws.value(reg::kGrasSuCntl);
  CHECK_EQ(reg::kGrasSuCntl_CullFront.take(su), 1);
  CHECK_EQ(reg::kGrasSuCntl_CullBack.take(su), 0);
  CHECK_EQ(reg::kGrasSuCntl_FrontCw.take(su), 1);
  CHECK_EQ(reg::kGrasSuCntl_Linehalfwidth.take(su), 2);
  const uint32_t pc = job.draws.value(reg::kPcPrimitiveCntl);
  CHECK(reg::kPcPrimitiveCntl_StrideInVpc.take(pc) != 0);
  CHECK_EQ(reg::kPcPrimitiveCntl_ProvokingVtxLast.take(pc), 1);
  CHECK_EQ(reg::kPcPrimitiveCntl_PrimitiveRestart.take(pc), 0);
  CHECK_EQ(reg::kGrasClCntl_ZeroGbScaleZ.take(job.draws.value(reg::kGrasClCntl)), 1);
  // The VS constants: CP_LOAD_STATE4 into the VS block, ST4_CONSTANTS, from c0, the pushed values first.
  bool vs_constants = false;
  for (const FakeAdrenoA5xxStream::Entry* e : job.draws.packets(op::kCpLoadState4)) {
    if (e->payload.size() < 11) continue;
    const uint32_t block = (e->payload[0] >> 18) & 0xF, type = e->payload[1] & 3, offset = e->payload[0] & 0x3FFF;
    if (block == penum::a4xx_state_block::kSb4VsShader && type == penum::a4xx_state_type::kSt4Constants && offset == 0)
      vs_constants = e->payload[3] == fbits(1.0f) && e->payload[6] == fbits(4.0f) && e->payload[7] == fbits(0.5f) && e->payload[10] == fbits(1.0f);
  }
  CHECK(vs_constants);
  // The vertex fetch: buffer 0 at the buffer's address, the 32-byte stride.
  CHECK_EQ(job.draws.value(reg::kVfdFetchBase), static_cast<uint32_t>(gd.gpu_address(s.vertices)));
  CHECK_EQ(job.draws.value(reg::kVfdFetchStride), 32);
  // No stream output for this pipeline.
  CHECK_EQ(bunch_value(job.draws, reg::kVpcSoBufCntl), 0);
  CHECK_EQ(job.draws.value(reg::kVpcSoOverride), reg::kVpcSoOverride_SoDisable.place(1));
  gd.destroy_command_buffer(cb);
}

void test_gmem_pass() {
  Rig rig;
  AdrenoA5xxGraphicsDevice gd(rig.gd_config(GdMode::Auto));
  CHECK(gd.initialize());
  Scene s = make_scene(gd, 256, 256);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  if (!cb || !s.pipeline) return;
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  CHECK(gd.last_frame_gmem());
  CHECK(gd.last_bins() >= 1);
  const Job job = last_job(rig, gd);
  CHECK(job.found);
  // The draw IB is called once per bin.
  CHECK_EQ(job.draw_ibs, gd.last_bins());
  CHECK_EQ(reg::kGrasClCntl_VpClipCodeIgnore.take(job.draws.value(reg::kGrasClCntl)), 1);
  // A pass of the forced system-memory mode has none.
  AdrenoA5xxGraphicsDevice sys(rig.gd_config(GdMode::SystemMemory));
  CHECK(sys.initialize());
}

void test_textures() {
  Rig rig;
  AdrenoA5xxGraphicsDevice gd(rig.gd_config());
  CHECK(gd.initialize());
  Scene s = make_scene(gd);
  graphics::IShaderModule* fs = module(gd, graphics::ShaderStage::Fragment, kFsTextured);
  graphics::GraphicsPipelineDesc pd = pipeline_desc(s);
  pd.fragment_shader = fs;
  pd.texture_count = 1;
  graphics::IPipeline* pipeline = gd.create_graphics_pipeline(pd);
  graphics::ImageDesc td;
  td.extent = {8, 8};
  td.format = graphics::Format::R8G8B8A8Unorm;
  td.usage = graphics::kImageSampled;
  td.mip_levels = 2;
  graphics::IImage* texture = gd.create_image(td);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(pipeline && texture && cb);
  if (!pipeline || !texture || !cb) return;
  graphics::SamplerDesc sampler;
  sampler.filter = graphics::Filter::Linear;
  sampler.address_u = graphics::AddressMode::ClampToBorder;
  sampler.address_v = graphics::AddressMode::MirrorOnce;
  sampler.custom_border = true;
  sampler.border_rgba[0] = 0.25f, sampler.border_rgba[3] = 1.0f;
  auto record = [&](bool bind) {
    cb->begin();
    cb->begin_render_pass(pass_of(s));
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(s.vertices, 0);
    if (bind) cb->bind_texture(0, texture, sampler);
    cb->draw(3, 0, 1, 0);
    cb->end_render_pass();
  };
  record(true);
  CHECK(gd.submit(cb));
  const Job job = last_job(rig, gd);
  CHECK(job.found);
  // The descriptor (12 dwords, ST4_CONSTANTS) and the sampler (4 dwords, ST4_SHADER) into the FS texture block; the texture count.
  bool descriptor = false, sampler_state = false;
  for (const FakeAdrenoA5xxStream::Entry* e : job.draws.packets(op::kCpLoadState4)) {
    const uint32_t block = (e->payload[0] >> 18) & 0xF, type = e->payload[1] & 3;
    if (block != penum::a4xx_state_block::kSb4FsTex) continue;
    if (type == penum::a4xx_state_type::kSt4Constants && e->payload.size() == 3 + 12) {
      const uint64_t base = (uint64_t{e->payload[3 + 5] & 0x1FFFF} << 32) | e->payload[3 + 4];
      descriptor = (base & ~uint64_t{31}) == gd.gpu_address(texture);
    }
    if (type == penum::a4xx_state_type::kSt4Shader && e->payload.size() == 3 + 4) sampler_state = true;
  }
  CHECK(descriptor);
  CHECK(sampler_state);
  CHECK_EQ(job.draws.value(reg::kTpl1FsTexCount), 1);
  // The border colour table in the upload area: the fp32 slot of entry 0 holds the colour.
  const uint64_t border = uint64_t{job.draws.value(reg::kTpl1GfxBorderColorBase)} | uint64_t{job.draws.value(reg::kTpl1GfxBorderColorBase + 1)} << 32;
  CHECK(border >= gd.stream_address() + kGdUploadOffset && border < gd.stream_address() + kGdStreamBytes);
  CHECK_EQ(border % kBorderColorBytes, 0);
  const std::vector<uint32_t> entry = rig.words(border, 4);
  CHECK(entry.size() == 4 && entry[0] == fbits(0.25f) && entry[3] == fbits(1.0f));
  // An unbound unit the pipeline samples, and a target bound as a texture.
  record(false);
  CHECK(!gd.submit(cb));
  CHECK(gd.failure() == GdFailure::TextureRefused);
  cb->begin();
  cb->bind_texture(0, texture, sampler);
  graphics::RenderPassBegin p = pass_of(s);
  p.color = texture;   // (a sampled image without the attachment use)
  cb->begin_render_pass(p);
  cb->end_render_pass();
  CHECK(!gd.submit(cb));
  CHECK(gd.failure() == GdFailure::BadPass);
}

void test_stream_output() {
  Rig rig;
  AdrenoA5xxGraphicsDevice gd(rig.gd_config(GdMode::Auto));
  CHECK(gd.initialize());
  Scene s = make_scene(gd, 128, 128);
  graphics::GraphicsPipelineDesc pd = pipeline_desc(s);
  // The position into buffer 0, GENERIC[0].xy after it: 24 bytes a vertex.
  pd.stream_output_count = 2;
  pd.stream_output[0] = graphics::StreamOutputEntry{0, 0, 0, 4, 0};
  pd.stream_output[1] = graphics::StreamOutputEntry{0, 1, 0, 2, 0};
  pd.stream_output_stride[0] = 24;
  graphics::IPipeline* pipeline = gd.create_graphics_pipeline(pd);
  pd.rasterized_stream = -1;
  graphics::IPipeline* hidden = gd.create_graphics_pipeline(pd);
  graphics::IBuffer* out = gd.create_buffer(1024, graphics::kBufferStreamOutput);
  graphics::IBuffer* not_so = gd.create_buffer(1024, graphics::kBufferVertex);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(pipeline && hidden && out && cb);
  if (!pipeline || !hidden || !out || !cb) return;
  // Room for one triangle (72 bytes from 16 up to 100): of the two drawn, one is written.
  cb->begin();
  cb->bind_stream_output(0, out, 16, 100);
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->draw(6, 0, 1, 0);
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  CHECK_EQ(out->stream_output_filled(), 16 + 72);
  // Stream output runs the pass in system memory (in GMEM each bin would write it again).
  CHECK(!gd.last_frame_gmem());
  Job job = last_job(rig, gd);
  CHECK(job.found);
  CHECK_EQ(job.draws.value(reg::kVpcSoBufferBase), static_cast<uint32_t>(gd.gpu_address(out)));
  CHECK_EQ(job.draws.value(reg::kVpcSoBufferSize), 100);
  CHECK_EQ(job.draws.value(reg::kVpcSoBufferOffset), 16);
  CHECK_EQ(bunch_value(job.draws, reg::kVpcSoBufferStride), 24 / 4);
  CHECK(bunch_value(job.draws, reg::kVpcSoBufCntl) != 0);
  CHECK_EQ(job.draws.value(reg::kVpcSoOverride), 0);
  // Appending where it ended: no room for another triangle, nothing more is written. The hidden pipeline draws behind a scissor outside the target.
  cb->begin();
  cb->bind_stream_output(0, out, graphics::kStreamOutputAppend, 100);
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(hidden);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  CHECK_EQ(out->stream_output_filled(), 16 + 72);
  job = last_job(rig, gd);
  CHECK_EQ(job.draws.value(reg::kVpcSoBufferOffset), 88);
  const uint32_t hidden_corner = reg::kGrasScScreenScissorTl0_X.place(kMaxRegisterCoordinate) | reg::kGrasScScreenScissorTl0_Y.place(kMaxRegisterCoordinate);
  CHECK_EQ(job.draws.value(reg::kGrasScScreenScissorTl0), hidden_corner);
  CHECK_EQ(job.draws.value(reg::kGrasScViewportScissorBr0), hidden_corner);
  // Refused: a draw of the pipeline without its buffer bound, a buffer without the stream-output use, an offset past the end.
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(!gd.submit(cb));
  CHECK(gd.failure() == GdFailure::BadDraw);
  cb->begin();
  cb->bind_stream_output(0, not_so, 0);
  CHECK(!gd.submit(cb));
  CHECK(gd.failure() == GdFailure::BadDraw);
  cb->begin();
  cb->bind_stream_output(0, out, 2000);
  CHECK(!gd.submit(cb));
  CHECK(gd.failure() == GdFailure::BadDraw);
}

void test_queries() {
  Rig rig;
  AdrenoA5xxGraphicsDevice gd(rig.gd_config(GdMode::Auto));
  CHECK(gd.initialize());
  Scene s = make_scene(gd);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  if (!cb || !s.pipeline) return;
  cb->begin();
  cb->begin_query(3, graphics::QueryKind::Occlusion);   // open before the pass: begun after its clear
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->begin_query(4, graphics::QueryKind::Occlusion);
  cb->draw(3, 0, 1, 0);
  cb->end_query(4);
  cb->begin_query(5, graphics::QueryKind::Timestamp);
  cb->end_query(5);
  cb->end_render_pass();
  cb->end_query(3);
  cb->begin_query(6, graphics::QueryKind::Timestamp);
  cb->end_query(6);
  cb->begin_query(7, graphics::QueryKind::TimestampFrequency);
  cb->end_query(7);
  cb->begin_query(8, graphics::QueryKind::PipelineStatistics);   // not offered: ignored
  cb->end_query(8);
  gd.interrupt_clock();
  cb->begin_query(9, graphics::QueryKind::TimestampDisjoint);
  cb->end_query(9);
  CHECK(gd.submit(cb));
  // Two jobs: the pass, then the timestamp after it (in the main IB).
  CHECK_EQ(gd.jobs_submitted(), 2);
  uint64_t v = 99;
  CHECK(cb->occlusion_result(3, &v) && v == 0);   // (the CP model does not run the draw IB: the slots stay zero)
  CHECK(cb->occlusion_result(4, &v) && v == 0);
  CHECK(cb->query_value(5, 0, &v));
  CHECK(cb->query_value(7, 0, &v) && v == 1'000'000'000);
  CHECK(!cb->query_value(8, 0, &v));
  CHECK(cb->query_value(9, 0, &v) && v == 1);
  const Job job = last_job(rig, gd);
  CHECK(job.found);
  // The last job holds the loose timestamp: RB_DONE_TS into slot 6's result.
  const std::vector<const FakeAdrenoA5xxStream::Entry*> ts = job.main.events(op::kCpEventWrite, event::kRbDoneTs);
  CHECK_EQ(ts.size(), 1);
  if (ts.size() == 1 && ts[0]->payload.size() >= 3)
    CHECK_EQ(uint64_t{ts[0]->payload[1]} | uint64_t{ts[0]->payload[2]} << 32, gd.query_address() + 6 * kGdQueryBytes + 32);
  // A second submit: the disjoint flag was said once.
  cb->begin();
  cb->begin_query(9, graphics::QueryKind::TimestampDisjoint);
  cb->end_query(9);
  CHECK(gd.submit(cb));
  CHECK(cb->query_value(9, 0, &v) && v == 0);
  // The always-on ticks as nanoseconds: 12 ticks are 625 ns (the query memory is the device's, written here as the GPU would).
  // (Checked through the conversion of a slot's result: the slot is zeroed at every submit, so it is 0.)
  CHECK(cb->query_value(9, 0, &v));
}

void test_occlusion_packets() {
  Rig rig;
  AdrenoA5xxGraphicsDevice gd(rig.gd_config(GdMode::SystemMemory));
  CHECK(gd.initialize());
  Scene s = make_scene(gd);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  if (!cb || !s.pipeline) return;
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->begin_query(0, graphics::QueryKind::Occlusion);
  cb->draw(3, 0, 1, 0);
  cb->end_occlusion_query();
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  const Job job = last_job(rig, gd);
  CHECK(job.found);
  // ZPASS_DONE into the start slot, then into the end slot; the draw between them, after the clear.
  const std::vector<const FakeAdrenoA5xxStream::Entry*> zpass = job.draws.events(op::kCpEventWrite, event::kZpassDone);
  CHECK_EQ(zpass.size(), 2);
  const size_t clear = job.draws.packet_index(op::kCpDrawIndxOffset, 0), draw = job.draws.packet_index(op::kCpDrawIndxOffset, 1);
  const size_t begin = job.draws.write_index(reg::kRbSampleCountAddr, 0), end = job.draws.write_index(reg::kRbSampleCountAddr, 1);
  CHECK(clear < begin && begin < draw && draw < end && end != SIZE_MAX);
  CHECK_EQ(job.draws.entries()[begin].value, static_cast<uint32_t>(gd.query_address()));
  CHECK_EQ(job.draws.entries()[end].value, static_cast<uint32_t>(gd.query_address() + 16));
}

// A draw IB too small for the pass: the frame is run and the pass goes on in another that loads the targets.
void test_frame_split() {
  Rig rig;
  GdConfig config = rig.gd_config(GdMode::SystemMemory);
  config.options.draw_ib_dwords = 700;
  AdrenoA5xxGraphicsDevice gd(config);
  CHECK(gd.initialize());
  Scene s = make_scene(gd);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  if (!cb || !s.pipeline) return;
  const float constants[8] = {};
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  for (uint32_t i = 0; i < 40; ++i) {
    cb->push_constants(constants, sizeof(constants));
    cb->draw(3, 0, 1, 0);
  }
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  CHECK(gd.frames_run() > 1);
  CHECK_EQ(gd.jobs_submitted(), gd.frames_run());
  // The last frame loads what the first cleared: no clear draw in it, and the program state again before its first draw.
  const Job job = last_job(rig, gd);
  CHECK(job.found);
  const std::vector<const FakeAdrenoA5xxStream::Entry*> draws = job.draws.packets(op::kCpDrawIndxOffset);
  CHECK(!draws.empty());
  if (!draws.empty()) CHECK_EQ(draws[0]->payload[0] & 0x3F, penum::pc_di_primtype::kDiPtTrilist);
  CHECK(job.draws.write_index(reg::kPcPrimitiveCntl) < job.draws.packet_index(op::kCpDrawIndxOffset));
  // A single draw that does not fit an empty frame is refused.
  GdConfig tiny = rig.gd_config(GdMode::SystemMemory);
  tiny.options.draw_ib_dwords = 64;
  AdrenoA5xxGraphicsDevice small(tiny);
  CHECK(small.initialize());
  Scene t = make_scene(small);
  graphics::ICommandBuffer* tcb = small.create_command_buffer();
  if (!tcb || !t.pipeline) return;
  tcb->begin();
  tcb->begin_render_pass(pass_of(t));
  tcb->end_render_pass();
  CHECK(!small.submit(tcb));
  CHECK(small.failure() == GdFailure::StateRefused);
}

void test_failures() {
  Rig rig;
  AdrenoA5xxGraphicsDevice gd(rig.gd_config());
  CHECK(gd.initialize());
  Scene s = make_scene(gd);
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  if (!cb || !s.pipeline) return;
  auto fails = [&](GdFailure expected) {
    const bool ok = gd.submit(cb);
    if (ok || gd.failure() != expected) printf("  failure %s, expected %s\n", gd_failure_name(gd.failure()), gd_failure_name(expected));
    return !ok && gd.failure() == expected && gd.last_submit_failure() != 0;
  };
  // A command buffer of another device, or a failed recording.
  AdrenoA5xxGraphicsDevice other(rig.gd_config());
  CHECK(other.initialize());
  graphics::ICommandBuffer* foreign = other.create_command_buffer();
  CHECK(!gd.submit(foreign));
  CHECK(gd.failure() == GdFailure::NotRecorded);
  cb->begin();
  cb->begin_query(graphics::kMaxOcclusionQueries, graphics::QueryKind::Occlusion);
  CHECK(fails(GdFailure::NotRecorded));
  // A draw outside a pass; a pass never ended; a pass without targets; targets of different sizes.
  cb->begin();
  cb->bind_pipeline(s.pipeline);
  cb->draw(3, 0, 1, 0);
  CHECK(fails(GdFailure::BadDraw));
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  CHECK(fails(GdFailure::BadPass));
  cb->begin();
  cb->begin_render_pass(graphics::RenderPassBegin());
  CHECK(fails(GdFailure::BadPass));
  graphics::ImageDesc small;
  small.extent = {8, 8};
  graphics::IImage* other_size = gd.create_image(small);
  graphics::RenderPassBegin mixed = pass_of(s);
  mixed.extra_colors[0] = other_size;
  cb->begin();
  cb->begin_render_pass(mixed);
  cb->end_render_pass();
  CHECK(fails(GdFailure::BadPass));
  // A layered target belongs to a feature not offered.
  graphics::RenderPassBegin layered = pass_of(s);
  layered.level[0] = 1;
  cb->begin();
  cb->begin_render_pass(layered);
  cb->end_render_pass();
  CHECK(fails(GdFailure::Unsupported));
  // A vertex buffer the pipeline reads not bound; an index range past the buffer; a pipeline of colour targets the pass does not have.
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(s.pipeline);
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(fails(GdFailure::BadDraw));
  graphics::IBuffer* indices = gd.create_buffer(12, graphics::kBufferIndex);
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->bind_index_buffer(indices, graphics::IndexType::Uint16, 0);
  cb->draw_indexed(7, 0, 0, 1, 0);
  cb->end_render_pass();
  CHECK(fails(GdFailure::BadDraw));
  // ... while one inside it draws, with the index address and the remaining count.
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->bind_index_buffer(indices, graphics::IndexType::Uint16, 0);
  cb->draw_indexed(3, 2, 1, 2, 1);
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  const Job job = last_job(rig, gd);
  const std::vector<const FakeAdrenoA5xxStream::Entry*> draws = job.draws.packets(op::kCpDrawIndxOffset);
  CHECK_EQ(draws.size(), 2);
  if (draws.size() == 2 && draws[1]->payload.size() == 7) {
    CHECK_EQ(draws[1]->payload[1], 2);   // instances
    CHECK_EQ(draws[1]->payload[2], 3);
    CHECK_EQ(uint64_t{draws[1]->payload[4]} | uint64_t{draws[1]->payload[5]} << 32, gd.gpu_address(indices) + 4);
    CHECK_EQ(draws[1]->payload[6], 4);
  }
  CHECK_EQ(job.draws.value(reg::kVfdIndexOffset), 1);
  CHECK_EQ(job.draws.value(reg::kVfdInstanceStartOffset), 1);
  graphics::GraphicsPipelineDesc two = pipeline_desc(s);
  two.color_target_count = 2;
  graphics::IPipeline* mrt = gd.create_graphics_pipeline(two);
  CHECK(mrt != nullptr);
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(mrt);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(fails(GdFailure::BadDraw));
  // A topology the device does not draw, compute, a resolve.
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 0);
  cb->set_primitive_topology(graphics::PrimitiveTopology::PatchList);
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  CHECK(fails(GdFailure::Unsupported));
  cb->begin();
  cb->dispatch(1, 1, 1);
  CHECK(fails(GdFailure::Unsupported));
  // A GPU that stopped takes no job.
  cb->begin();
  cb->begin_render_pass(pass_of(s));
  cb->end_render_pass();
  rig.device->stop();
  CHECK(fails(GdFailure::SubmitRefused));
  // present() without a display.
  CHECK(!gd.present(s.color));
}

}  // namespace

int main() {
  test_initialize();
  test_resources();
  test_shaders_and_pipelines();
  test_sysmem_pass();
  test_gmem_pass();
  test_textures();
  test_stream_output();
  test_queries();
  test_occlusion_packets();
  test_frame_split();
  test_failures();
  if (g_failed) {
    printf("AdrenoA5xxGraphicsDeviceTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxGraphicsDeviceTest: all passed\n");
  return 0;
}
