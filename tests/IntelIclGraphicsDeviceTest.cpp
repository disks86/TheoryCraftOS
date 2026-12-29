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

// The Gen11 3D device (checklist R3; docs/Hardware/Intel/Gen11IceLake.md 11, the Gen9 pipeline model it refers to): the address range, the
// mip and depth layouts, the vertex format table, and the device on the whole-adapter model of tests/FakeIntelIclBoard.hpp: resources
// mapped in the GT's PPGTT, TGSI modules compiled into the instruction heap, a recorded pass turned into a user batch on RCS0 that the
// command streamer model runs, and the batch read back as a model of the command stream (the 11.4 initialisation first, the clear as a
// draw, every packet of a draw, the addresses it names resolved through the PPGTT to the resources' memory, the flush and the end). Then
// the failure paths: refused images, modules and pipelines, draws outside a pass or past their buffers, unbound textures, passes of
// different sizes, unsupported commands, a hung engine, present without a display.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelIclBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIcl3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclCommandField.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclInstance.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using drivertest::FakeIntelIclBoard;
namespace g = graphics;

namespace {

// --- the command stream model -------------------------------------------------------------------------------------------------------------

struct Packet {
  uint32_t header;
  std::vector<uint32_t> dwords;
};

// The length of the packet that starts with `h` (MI: opcodes below 0x10 one dword, others bits 7:0 + 2; PIPELINE_SELECT one dword; 3D
// bits 7:0 + 2), 0 for what this device never writes.
uint32_t length_of(uint32_t h) {
  const uint32_t type = h >> 29;
  if (type == 0) {
    const uint32_t op = (h >> 23) & 0x3F;
    return op < 0x10 ? 1 : (h & 0xFF) + 2;
  }
  if (type == 3) {
    if ((h & 0xFFFF0000u) == (command::pipeline_select::kHeader & 0xFFFF0000u)) return 1;
    return (h & 0xFF) + 2;
  }
  return 0;
}

bool decode(ConstByteView batch, std::vector<Packet>* out) {
  out->clear();
  const uint64_t n = batch.size() / 4;
  if (n == 0) return false;
  std::vector<uint32_t> words(n);
  memcpy(words.data(), batch.data(), n * 4);
  uint64_t i = 0;
  while (i < n) {
    const uint32_t len = length_of(words[i]);
    if (len == 0 || i + len > n) return false;
    out->push_back(Packet{words[i], std::vector<uint32_t>(words.begin() + i, words.begin() + i + len)});
    i += len;
  }
  return true;
}

bool is(const Packet& p, uint32_t header) { return (p.header & 0xFFFF0000u) == (header & 0xFFFF0000u); }
uint32_t count_of(const std::vector<Packet>& ps, uint32_t header) {
  uint32_t n = 0;
  for (const Packet& p : ps) n += is(p, header);
  return n;
}
const Packet* nth(const std::vector<Packet>& ps, uint32_t header, uint32_t index) {
  for (const Packet& p : ps)
    if (is(p, header) && index-- == 0) return &p;
  return nullptr;
}
uint64_t field_of(const Packet& p, CommandField f) {
  uint64_t v = 0;
  return get_field(ArrayView<const uint32_t>(p.dwords.data(), p.dwords.size()), f, &v) ? v : ~uint64_t{0};
}

// The host memory behind a PPGTT address of the GT (the arena's physical addresses are its host addresses).
const uint8_t* resolve(IntelIclGt& gt, uint64_t address) {
  const Optional<uint64_t> physical = gt.ppgtt()->tables().translate(address);
  return physical ? reinterpret_cast<const uint8_t*>(*physical) : nullptr;
}
uint32_t read32(IntelIclGt& gt, uint64_t address) {
  const uint8_t* p = resolve(gt, address);
  uint32_t v = 0;
  if (p) memcpy(&v, p, 4);
  return v;
}

// A display that keeps what present() gave it.
class FakeDisplay final : public IGraphicsProcessingUnit {
 public:
  const char* name() const override { return "fake display"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 1; }
  bool mode_info(uint32_t, DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
  uint32_t width() const override { return 64; }
  uint32_t height() const override { return 64; }
  void put_pixel(uint32_t x, uint32_t y, uint32_t color) override {
    if (x < 64 && y < 64) pixels[y * 64 + x] = color;
  }
  void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void clear(uint32_t) override {}
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
  void present() override { ++presents; }
  uint32_t pixels[64 * 64] = {};
  uint32_t presents = 0;
};

constexpr const char kVs[] =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\nADD OUT[0], IN[0], CONST[0]\nMOV OUT[1], IN[1]\nEND\n";
constexpr const char kFs[] =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL CONST[1]\nDCL TEMP[0]\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D\nMUL OUT[0], TEMP[0], CONST[1]\nEND\n";

struct Rig {
  FakeIntelIclBoard b{0x8A52, 0, 3};
  driver::DriverServices services = b.services();
  driver::DriverBindContext context;
  UniquePointer<IntelIclInstance> icl;
  Rig() {
    context.services = services;
    context.pci_device = b.pci.info();
    icl = UniquePointer<IntelIclInstance>::make(b.arena, context);
    icl->options().request_timeout_us = 50'000;
    icl->options().first_request_timeout_us = 50'000;
  }
};

}  // namespace

static void test_address_range() {
  drivertest::DmaArena a(1 << 20);
  IclGdAddressRange r(a, 0x10000, 0x20000);
  CHECK(r.free_bytes() == 0x10000 && r.runs() == 1);
  uint64_t x = 0, y = 0, z = 0;
  CHECK(r.take(1, 4096, &x) && x == 0x10000);                      // rounded to a page
  CHECK(r.take(0x2000, 0x4000, &y) && y == 0x14000);                // aligned: the gap before stays free
  CHECK(r.runs() == 2 && r.free_bytes() == 0x10000 - 0x3000);
  CHECK(r.take(0x3000, 4096, &z) && z == 0x11000);                  // first fit: the gap
  CHECK(!r.take(0x10000, 4096, &z));                                 // nothing that large
  CHECK(!r.take(0, 4096, &z) && !r.take(4096, 100, &z) && !r.take(4096, 2048, &z));
  CHECK(r.give(y, 0x2000) && r.give(x, 1));
  CHECK(!r.give(x, 4096));                                           // twice
  CHECK(!r.give(0x10800, 4096));                                     // unaligned
  CHECK(r.give(0x11000, 0x3000) && r.runs() == 1 && r.free_bytes() == 0x10000);   // all merged again
  IclGdAddressRange empty(a, 0x5000, 0x5000);
  CHECK(empty.runs() == 0 && !empty.take(4096, 4096, &x));
}

static void test_layouts() {
  IclMipLayout m;
  // 16 x 8 with 5 levels: 0 at (0,0); 1 below (0,8); 2, 3, 4 right of 1 at x 8, stacked from y 8 by aligned heights 4.
  CHECK(icl_mip_layout(16, 8, 5, 4, &m));
  CHECK(m.levels == 5 && m.level[1].x == 0 && m.level[1].y == 8 && m.level[1].width == 8 && m.level[1].height == 4);
  CHECK(m.level[2].x == 8 && m.level[2].y == 8 && m.level[3].x == 8 && m.level[3].y == 12 && m.level[4].y == 16);
  CHECK(m.level[4].width == 1 && m.level[4].height == 1);
  CHECK(m.width == 16 && m.height == 20 && m.pitch == 64 && m.bytes == 64ull * 20 + 4096);
  // Level 1 plus level 2 wider than level 0: 5 x 64 (aligned 8, 4 + 4).
  CHECK(icl_mip_layout(5, 64, 3, 4, &m) && m.width == 8 && m.pitch == 64);
  CHECK(icl_mip_layout(1, 1, 1, 4, &m) && m.width == 4 && m.height == 4);
  CHECK(!icl_mip_layout(16, 8, 6, 4, &m));     // more levels than the size has
  CHECK(!icl_mip_layout(0, 8, 1, 4, &m) && !icl_mip_layout(8, 0, 1, 4, &m) && !icl_mip_layout(kGdMaxDimension + 1, 8, 1, 4, &m));
  CHECK(!icl_mip_layout(8, 8, 0, 4, &m) && !icl_mip_layout(8, 8, 1, 0, &m) && !icl_mip_layout(8, 8, 16, 4, &m));
  IclDepthLayout d;
  CHECK(icl_depth_layout(33, 33, &d) && d.pitch == 256 && d.bytes == 256ull * 64);
  CHECK(icl_depth_layout(32, 32, &d) && d.pitch == 128 && d.bytes == 4096);
  CHECK(!icl_depth_layout(0, 1, &d) && !icl_depth_layout(1, kGdMaxDimension + 1, &d));
}

static void test_vertex_formats() {
  // Every format of the interface maps to a format with the vertex capability.
  for (uint32_t i = 0; i < g::kVertexFormatCount; ++i) {
    IclVertexFormat f;
    const bool ok = icl_vertex_format(static_cast<g::VertexFormat>(i), &f);
    CHECK(ok);
    if (ok) CHECK((format::caps_of(f.format) & format::kCapVertex) != 0 && f.components >= 1 && f.components <= 4);
  }
  IclVertexFormat f;
  CHECK(icl_vertex_format(g::VertexFormat::Float3, &f) && f.format == format::kR32G32B32_FLOAT && f.components == 3 && !f.integer);
  CHECK(icl_vertex_format(g::VertexFormat::Uint16x2, &f) && f.format == format::kR16G16_UINT && f.integer);
  CHECK(icl_vertex_format(g::VertexFormat::Bgrx8Unorm, &f) && f.format == format::kB8G8R8A8_UNORM && f.components == 3);
  CHECK(!icl_vertex_format(static_cast<g::VertexFormat>(g::kVertexFormatCount), &f));
}

static void test_device() {
  Rig rig;
  FakeIntelIclBoard& b = rig.b;
  const uint64_t heap = b.arena.live_heap_allocations(), device_memory = b.arena.live_device_allocations();
  CHECK(rig.icl->start());
  IntelIclGt* gt = rig.icl->gt();
  CHECK(gt && gt->running() && gt->ppgtt() != nullptr);
  if (!gt || !gt->ppgtt()) return;
  // The instance offers its 3D device with the running GT.
  CHECK(rig.icl->graphics_device() != nullptr);
  CHECK(rig.icl->status()[0] == 'r');
  {
    {
      IntelIclGraphicsDevice fresh(b.arena, *gt, *rig.icl->shader_backend());
      CHECK(fresh.create_buffer(64, g::kBufferVertex) == nullptr && fresh.failure() == GdFailure::NotReady);   // before initialize()
      // The job memory's addresses are the instance's device's: a second device in the same address space is refused.
      CHECK(!fresh.initialize() && fresh.failure() == GdFailure::AddressSpace);
    }
    // The instance's own device (graphics_device() is that IntelIclGraphicsDevice).
    IntelIclGraphicsDevice& dev = *static_cast<IntelIclGraphicsDevice*>(rig.icl->graphics_device());
    CHECK(dev.ready());
    const g::DeviceInfo info = dev.info();
    CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu && info.blend_constant && info.max_push_constant_bytes == kGdPushConstantBytes);
    CHECK((info.features & g::kFeatureBlendState) && (info.features & g::kFeatureMultipleTargets) && info.limits.color_targets == 8);
    // The job memory and the instruction heap are mapped where the device says.
    CHECK(resolve(*gt, kGdJobAddress) == dev.job_memory().data() && resolve(*gt, kGdCodeAddress) == dev.code_memory().data());
    CHECK(resolve(*gt, kGdJobAddress + kGdBatchOffset) == dev.job_memory().data() + kGdBatchOffset);

    // --- Resources.
    g::IBuffer* vb = dev.create_buffer(3 * 32, g::kBufferVertex);
    g::IBuffer* ib = dev.create_buffer(64, g::kBufferIndex);
    CHECK(vb && ib);
    if (!vb || !ib) return;
    CHECK(dev.gpu_address(vb) >= kGdResourceFirst && resolve(*gt, dev.gpu_address(vb)) == vb->map().data());
    CHECK(dev.create_buffer(0, g::kBufferVertex) == nullptr && dev.failure() == GdFailure::Unsupported);
    CHECK(dev.create_buffer(64, g::kBufferStorage) == nullptr && dev.failure() == GdFailure::Unsupported);
    float vertices[3][8] = {{0, 0, 0, 1, 0.25f, 0.5f, 0, 0}, {1, 0, 0, 1, 1, 0, 0, 0}, {0, 1, 0, 1, 0, 1, 0, 0}};
    memcpy(vb->map().data(), vertices, sizeof(vertices));
    vb->unmap();
    const uint16_t indices[6] = {0, 1, 2, 2, 1, 0};
    memcpy(ib->map().data(), indices, sizeof(indices));
    ib->unmap();
    g::ImageDesc target_desc;
    target_desc.extent = {32, 16};
    target_desc.usage = g::kImageColorAttachment | g::kImagePresent;
    g::IImage* target = dev.create_image(target_desc);
    g::ImageDesc depth_desc;
    depth_desc.extent = {32, 16};
    depth_desc.format = g::Format::D32Float;
    depth_desc.usage = g::kImageDepthAttachment;
    g::IImage* depth = dev.create_image(depth_desc);
    g::ImageDesc texture_desc;
    texture_desc.extent = {8, 8};
    texture_desc.format = g::Format::R8G8B8A8Unorm;
    texture_desc.usage = g::kImageSampled;
    texture_desc.mip_levels = 4;
    g::IImage* texture = dev.create_image(texture_desc);
    CHECK(target && depth && texture);
    if (!target || !depth || !texture) return;
    CHECK(texture->mip_levels() == 4);
    // Pixels in and out, red and blue in their places (R8G8B8A8 holds R first in memory).
    std::vector<uint32_t> level1(16, 0xFF112233u), back(16);
    CHECK(texture->write_mip_pixels(1, ArrayView<const uint32_t>(level1.data(), 16)));
    CHECK(texture->read_mip_pixels(1, ArrayView<uint32_t>(back.data(), 16)) && back[5] == 0xFF112233u);
    {
      const uint8_t* level1_memory = resolve(*gt, dev.gpu_address(texture) + 8 * 64);   // level 1 at (0, 8), pitch 64
      CHECK(level1_memory && level1_memory[0] == 0x11 && level1_memory[2] == 0x33);
    }
    CHECK(!texture->write_mip_pixels(4, ArrayView<const uint32_t>(level1.data(), 1)));
    CHECK(!texture->write_mip_pixels(1, ArrayView<const uint32_t>(level1.data(), 15)));
    std::vector<float> depth_values(32 * 16);
    CHECK(!depth->read_depth_subresource(0, 0, ArrayView<float>(depth_values.data(), depth_values.size()), ArrayView<uint8_t>()));
    // Images the device does not make.
    g::ImageDesc bad = target_desc;
    bad.samples = 4;
    CHECK(dev.create_image(bad) == nullptr && dev.failure() == GdFailure::Unsupported);
    bad = target_desc;
    bad.format = g::Format::R16G16B16A16Float;
    CHECK(dev.create_image(bad) == nullptr);
    bad = target_desc;
    bad.mip_levels = 2;   // levels without kImageSampled
    CHECK(dev.create_image(bad) == nullptr);
    bad = depth_desc;
    bad.usage = g::kImageDepthAttachment | g::kImageSampled;
    CHECK(dev.create_image(bad) == nullptr);
    bad = target_desc;
    bad.extent = {kGdMaxDimension + 1, 1};
    CHECK(dev.create_image(bad) == nullptr);

    // --- Modules and pipelines.
    g::ShaderModuleDesc vsd;
    vsd.stage = g::ShaderStage::Vertex;
    vsd.tgsi = kVs;
    g::ShaderModuleDesc fsd;
    fsd.stage = g::ShaderStage::Fragment;
    fsd.tgsi = kFs;
    g::IShaderModule* vs = dev.create_shader_module(vsd);
    g::IShaderModule* fs = dev.create_shader_module(fsd);
    CHECK(vs && fs);
    if (!vs || !fs) {
      printf("  shader: %s\n", dev.last_shader_message());
      return;
    }
    CHECK(dev.code_offset(vs) % 64 == 0 && dev.code_offset(fs) % 64 == 0 && dev.code_offset(fs) > dev.code_offset(vs));
    g::ShaderModuleDesc broken = fsd;
    broken.tgsi = "FRAG\nNOT_AN_OPCODE OUT[0]\nEND\n";
    CHECK(dev.create_shader_module(broken) == nullptr && dev.failure() == GdFailure::ShaderRefused && dev.last_shader_message()[0] != '\0');
    g::ShaderModuleDesc compute;
    compute.stage = g::ShaderStage::Compute;
    compute.tgsi = kVs;
    CHECK(dev.create_shader_module(compute) == nullptr && dev.failure() == GdFailure::Unsupported);
    g::GraphicsPipelineDesc pd;
    pd.vertex_shader = vs;
    pd.fragment_shader = fs;
    pd.vertex_stride = 32;
    pd.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
    pd.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float2, 16};
    pd.attribute_count = 2;
    pd.varying_count = 1;
    pd.texture_count = 1;
    pd.cull_mode = g::CullMode::None;
    pd.depth_test = true;
    pd.depth_write = true;
    pd.depth_compare = g::CompareOp::Less;
    pd.blend.custom = true;
    pd.blend.enable = true;
    pd.blend.src_color = g::BlendFactor::SrcAlpha;
    pd.blend.dst_color = g::BlendFactor::InvSrcAlpha;
    g::IPipeline* pipeline = dev.create_graphics_pipeline(pd);
    CHECK(pipeline != nullptr);
    if (!pipeline) {
      printf("  pipeline: %s (%s)\n", dev.last_shader_message(), gd_failure_name(dev.failure()));
      return;
    }
    // Refused pipelines.
    g::GraphicsPipelineDesc refused = pd;
    refused.stencil.enable = true;
    CHECK(dev.create_graphics_pipeline(refused) == nullptr && dev.failure() == GdFailure::Unsupported);
    refused = pd;
    refused.attribute_count = 1;   // IN[1] read, nothing feeds it
    CHECK(dev.create_graphics_pipeline(refused) == nullptr && dev.failure() == GdFailure::StateRefused);
    refused = pd;
    refused.texture_count = 0;     // SAMP[0] sampled, no unit bound
    CHECK(dev.create_graphics_pipeline(refused) == nullptr && dev.failure() == GdFailure::StateRefused);
    refused = pd;
    refused.vertex_shader = fs;
    CHECK(dev.create_graphics_pipeline(refused) == nullptr && dev.failure() == GdFailure::StateRefused);
    refused = pd;
    refused.blend.src_color = g::BlendFactor::Src1Color;
    CHECK(dev.create_graphics_pipeline(refused) == nullptr && dev.failure() == GdFailure::Unsupported);

    // --- A pass: clear, then an indexed, instanced draw with a texture, a viewport, a scissor and push constants.
    g::ICommandBuffer* cb = dev.create_command_buffer();
    CHECK(cb != nullptr);
    if (!cb) return;
    const float constants[8] = {0.5f, 0, 0, 0, 1, 1, 1, 0.5f};
    g::SamplerDesc sampler;
    sampler.filter = g::Filter::Linear;
    sampler.mip_filter = g::MipFilter::Linear;
    sampler.address_u = g::AddressMode::ClampToBorder;
    sampler.border = g::BorderColor::OpaqueWhite;
    g::RenderPassBegin pass;
    pass.color = target;
    pass.depth = depth;
    pass.clear_color_value = {0.25f, 0.5f, 0.75f, 1.0f};
    pass.clear_depth_value = 1.0f;
    const uint32_t runs = b.runs.load();
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(vb, 0);
    cb->bind_index_buffer(ib, g::IndexType::Uint16, 2);
    cb->bind_texture(0, texture, sampler);
    cb->push_constants(constants, sizeof(constants));
    cb->set_viewport(g::Viewport{0, 0, 32, 16, 0, 1});
    cb->set_scissor(g::Rect2D{2, 3, 10, 5});
    cb->draw_indexed(3, 1, 4, 2, 1);
    cb->end_render_pass();
    const bool submitted = dev.submit(cb);
    CHECK(submitted);
    if (!submitted) printf("  submit: %s at line %u (%s)\n", gd_failure_name(dev.failure()), dev.last_submit_failure(), dev.last_shader_message());
    CHECK(dev.jobs_run() == 1 && b.runs.load() == runs + 1 && dev.last_draws() == 2);
    std::vector<Packet> ps;
    CHECK(decode(dev.last_batch(), &ps));
    CHECK(!ps.empty());
    if (ps.empty()) return;
    // The 11.4 initialisation opens the job; the state bases are the job memory and the instruction heap.
    CHECK(is(ps[0], command::pipeline_select::kHeader));
    const Packet* sba = nth(ps, command::state_base_address::kHeader, 0);
    CHECK(sba && field_of(*sba, command::state_base_address::kSurfaceStateBaseAddress) << 12 == kGdJobAddress);
    CHECK(sba && field_of(*sba, command::state_base_address::kDynamicStateBaseAddress) << 12 == kGdJobAddress + kGdDynamicOffset);
    CHECK(sba && field_of(*sba, command::state_base_address::kInstructionBaseAddress) << 12 == kGdCodeAddress);
    const Packet* rect = nth(ps, command::gfx3dstate_drawing_rectangle::kHeader, 0);
    CHECK(rect && field_of(*rect, command::gfx3dstate_drawing_rectangle::kClippedDrawingRectangleXMax) == 31 &&
          field_of(*rect, command::gfx3dstate_drawing_rectangle::kClippedDrawingRectangleYMax) == 15);
    // Two draws: the clear (three vertices, sequential) and the recorded one.
    CHECK(count_of(ps, command::gfx3dprimitive::kHeader) == 2);
    const Packet* clear = nth(ps, command::gfx3dprimitive::kHeader, 0);
    const Packet* draw = nth(ps, command::gfx3dprimitive::kHeader, 1);
    CHECK(clear && field_of(*clear, command::gfx3dprimitive::kVertexCountPerInstance) == 3 &&
          field_of(*clear, command::gfx3dprimitive::kVertexAccessType) == command::gfx3dprimitive::kVertexAccessType_Sequential);
    CHECK(draw && field_of(*draw, command::gfx3dprimitive::kVertexAccessType) == command::gfx3dprimitive::kVertexAccessType_Random);
    CHECK(draw && field_of(*draw, command::gfx3dprimitive::kVertexCountPerInstance) == 3 && field_of(*draw, command::gfx3dprimitive::kStartVertexLocation) == 1 &&
          field_of(*draw, command::gfx3dprimitive::kInstanceCount) == 2 && field_of(*draw, command::gfx3dprimitive::kStartInstanceLocation) == 1 &&
          field_of(*draw, command::gfx3dprimitive::kBaseVertexLocation) == 4);
    // The clear's vertices: the covering triangle at the clear depth; its colour is the push constant block.
    const Packet* vbs0 = nth(ps, command::gfx3dstate_vertex_buffers::kHeader, 0);
    CHECK(vbs0 != nullptr);
    if (vbs0) {
      const uint64_t address = uint64_t{vbs0->dwords[2]} | uint64_t{vbs0->dwords[3]} << 32;
      float v[12];
      const uint8_t* p = resolve(*gt, address);
      CHECK(p != nullptr);
      if (p) {
        memcpy(v, p, sizeof(v));
        CHECK(v[0] == -1.0f && v[4] == 3.0f && v[9] == 3.0f && v[2] == 1.0f && v[3] == 1.0f);
      }
    }
    const Packet* cps0 = nth(ps, command::gfx3dstate_constant_ps::kHeader, 0);
    CHECK(cps0 != nullptr);
    // The draw's vertex buffer, index buffer and kernels.
    const Packet* vbs1 = nth(ps, command::gfx3dstate_vertex_buffers::kHeader, 1);
    CHECK(vbs1 && (vbs1->dwords[1] & 0xFFF) == 32 && (uint64_t{vbs1->dwords[2]} | uint64_t{vbs1->dwords[3]} << 32) == dev.gpu_address(vb));
    const Packet* index = nth(ps, command::gfx3dstate_index_buffer::kHeader, 0);
    CHECK(index && field_of(*index, command::gfx3dstate_index_buffer::kBufferStartingAddress) == dev.gpu_address(ib) + 2 &&
          field_of(*index, command::gfx3dstate_index_buffer::kBufferSize) == 62);
    const Packet* vsp = nth(ps, command::gfx3dstate_vs::kHeader, 1);
    const Packet* psp = nth(ps, command::gfx3dstate_ps::kHeader, 1);
    CHECK(vsp && field_of(*vsp, command::gfx3dstate_vs::kKernelStartPointer) << 6 == dev.code_offset(vs));
    CHECK(psp && field_of(*psp, command::gfx3dstate_ps::kKernelStartPointer0) << 6 == dev.code_offset(fs));
    // The kernels are in the heap where the pointers say.
    CHECK(resolve(*gt, kGdCodeAddress + dev.code_offset(vs)) == dev.code_memory().data() + dev.code_offset(vs));
    // The push constants: the second 3DSTATE_CONSTANT_PS points at the block that holds them.
    const Packet* cps1 = nth(ps, command::gfx3dstate_constant_ps::kHeader, count_of(ps, command::gfx3dstate_constant_ps::kHeader) - 1);
    CHECK(cps1 != nullptr);
    if (cps1) {
      bool found = false;
      for (uint32_t d = 1; d + 1 < cps1->dwords.size(); ++d) {
        const uint64_t a = (uint64_t{cps1->dwords[d]} | uint64_t{cps1->dwords[d + 1]} << 32) & ~uint64_t{31};
        if (a >= kGdJobAddress && a < kGdJobAddress + kGdJobBytes && read32(*gt, a + 16) == __builtin_bit_cast(uint32_t, 1.0f) &&
            read32(*gt, a + 28) == __builtin_bit_cast(uint32_t, 0.5f)) {
          found = true;
        }
      }
      CHECK(found);
    }
    // The texture's surface state through the binding table entry 8 of the draw's table.
    const Packet* btp = nth(ps, command::gfx3dstate_binding_table_pointers_ps::kHeader, 1);
    CHECK(btp != nullptr);
    if (btp) {
      const uint64_t table = kGdJobAddress + (btp->dwords[1] & 0xFFE0u);
      const uint32_t entry = read32(*gt, table + 4 * 8);
      const uint64_t state = kGdJobAddress + (entry & ~63u);
      const uint64_t base = uint64_t{read32(*gt, state + 32)} | uint64_t{read32(*gt, state + 36)} << 32;
      CHECK(base == dev.gpu_address(texture));
      // Entry 0, the target.
      const uint64_t target_state = kGdJobAddress + (read32(*gt, table) & ~63u);
      CHECK((uint64_t{read32(*gt, target_state + 32)} | uint64_t{read32(*gt, target_state + 36)} << 32) == dev.gpu_address(target));
    }
    // The depth buffer, once for the clear and once more for the draw's other test (after a depth stall).
    CHECK(count_of(ps, command::gfx3dstate_depth_buffer::kHeader) == 2);
    const Packet* db = nth(ps, command::gfx3dstate_depth_buffer::kHeader, 0);
    CHECK(db && field_of(*db, command::gfx3dstate_depth_buffer::kSurfaceBaseAddress) == dev.gpu_address(depth));
    // The job ends with the flushes and MI_BATCH_BUFFER_END.
    bool ended = false;
    for (uint64_t i = ps.size(); i-- > 0;) {
      if (ps[i].header == intel_mem::cmd::kMiBatchBufferEnd) {
        ended = i > 0 && is(ps[i - 1], command::pipe_control::kHeader) &&
                (ps[i - 1].dwords[1] & intel_mem::cmd::kPipeControlRenderTargetCacheFlush) != 0;
        break;
      }
    }
    CHECK(ended);

    // --- Failure paths of submit().
    cb->begin();
    cb->draw(3, 0, 1, 0);   // outside a pass
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::BadDraw && dev.last_submit_failure() != 0);
    cb->begin();
    cb->begin_render_pass(pass);
    cb->draw(3, 0, 1, 0);   // no pipeline
    cb->end_render_pass();
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::BadDraw);
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(vb, 0);
    cb->bind_index_buffer(ib, g::IndexType::Uint16, 0);
    cb->bind_texture(0, texture, sampler);
    cb->draw_indexed(40, 0, 0, 1, 0);   // past the index buffer
    cb->end_render_pass();
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::BadDraw);
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(vb, 0);
    cb->draw(3, 0, 1, 0);   // texture unit 0 unbound
    cb->end_render_pass();
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::TextureRefused);
    g::ImageDesc small = target_desc;
    small.extent = {16, 16};
    g::IImage* other = dev.create_image(small);
    g::RenderPassBegin mixed = pass;
    mixed.extra_colors[0] = other;   // another size
    cb->begin();
    cb->begin_render_pass(mixed);
    cb->end_render_pass();
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::BadPass);
    g::RenderPassBegin textured = pass;
    textured.color = texture;   // not an attachment
    cb->begin();
    cb->begin_render_pass(textured);
    cb->end_render_pass();
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::BadPass);
    cb->begin();
    cb->begin_render_pass(pass);
    cb->begin_query(0, g::QueryKind::Occlusion);
    cb->end_render_pass();
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::Unsupported);
    cb->begin();
    cb->begin_render_pass(pass);   // never ended
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::BadPass);
    CHECK(!dev.submit(nullptr) && dev.failure() == GdFailure::NotRecorded);
    // A depth-only pass without clears: no clear draw.
    g::RenderPassBegin depth_only;
    depth_only.depth = depth;
    depth_only.clear_depth = false;
    depth_only.clear_color = false;
    cb->begin();
    cb->begin_render_pass(depth_only);
    cb->end_render_pass();
    CHECK(dev.submit(cb) && dev.last_draws() == 0 && dev.jobs_run() == 2);

    // --- present(): nowhere to show it, then a display.
    CHECK(!dev.present(target) && dev.failure() == GdFailure::NoDisplay);
    FakeDisplay display;
    dev.set_display_source([](void* d) -> IGraphicsProcessingUnit* { return static_cast<FakeDisplay*>(d); }, &display);
    std::vector<uint32_t> picture(32 * 16, 0xFF00FF00u);
    CHECK(target->write_pixels(ArrayView<const uint32_t>(picture.data(), picture.size())));
    CHECK(dev.present(target) && display.presents == 1 && display.pixels[64 * 15 + 31] == 0xFF00FF00u && display.pixels[64 * 16] == 0);
    CHECK(!dev.present(texture) && dev.failure() == GdFailure::NoDisplay);   // not made to be shown

    // --- A job the engine never finishes.
    b.hung.insert(engine_info(IclEngine::Rcs0).base);
    cb->begin();
    cb->begin_render_pass(pass);
    cb->end_render_pass();
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::JobFailed);
    b.hung.clear();

    // --- Destroying gives the addresses back and unmaps.
    const uint64_t va = dev.gpu_address(vb);
    const uint64_t free_before = dev.addresses().free_bytes();
    dev.destroy_buffer(vb);
    CHECK(dev.addresses().free_bytes() == free_before + 4096 && !gt->ppgtt()->tables().translate(va).has_value());
    dev.destroy_buffer(vb);   // (twice: ignored)
    dev.destroy_pipeline(pipeline);
    dev.destroy_shader_module(vs);
    dev.destroy_shader_module(fs);
    dev.destroy_command_buffer(cb);
  }
  rig.icl->stop();
  CHECK(rig.icl->graphics_device() == nullptr);
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device_memory);
}

int main() {
  test_address_range();
  test_layouts();
  test_vertex_formats();
  test_device();
  if (g_failed) {
    printf("IntelIclGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclGraphicsDeviceTest: all passed\n");
  return 0;
}
