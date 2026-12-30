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

// NvFermiGraphicsDevice (status file I7) on a driving NvFermiDevice with PGRAPH up, against the board of FakeNvFermiGpu.hpp with the
// engines of FakeNvFermi3d.hpp behind its host:
//  - bring-up: the channel with its context, the areas (BAR1 pages of kind 0 for the CPU areas), the screen setup of 11.5 decoded on the
//    right subchannels (3D, compute, M2MF, 2D and their classes), the constant bindings, the 3D fence written where the device waits;
//    shutdown giving every allocation back;
//  - images: block-linear surfaces of kind 0xfe / 0x7b, written and read through a BAR1 mapping of that kind, each pixel where the model's
//    own block-linear addressing puts it (two independent implementations of 9.4), RGBA swapping red and blue; refusals;
//  - a pass: the clear executed by the model, a pipeline of real TGSI compiled by the ShaderIsa backend, textures, constants, viewport,
//    scissor and both kinds of draw decoded from the push buffer; present() as an M2MF copy into a pitch surface, checked pixel by pixel;
//  - failures: no PGRAPH, bad configurations, no BAR1 window, a fence the GPU never writes and a host that never runs (the device is lost
//    and refuses every later call), refusals of unsupported pipelines, modules and commands.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvFermi3d.hpp"
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClasses.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTexture.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
using nvfermitest::FakeFermi3d;
using nvfermitest::FakeFermiBar1Window;
using nvfermitest::FakeFermiBoard;
namespace g = graphics;
namespace m = hardware::nv_fermi::cls::fermi_a;

namespace {

struct Firmware {
  std::vector<uint8_t> fecs_code = std::vector<uint8_t>(0x400, 0x11), fecs_data = std::vector<uint8_t>(0x100, 0x22),
                       gpccs_code = std::vector<uint8_t>(0x300, 0x33), gpccs_data = std::vector<uint8_t>(0x80, 0x44);
  driver::MemoryFirmwareSource::Image images[4] = {
      {StringView("nouveau/nvc0_fuc409c"), ConstByteView(fecs_code.data(), fecs_code.size())},
      {StringView("nouveau/nvc0_fuc409d"), ConstByteView(fecs_data.data(), fecs_data.size())},
      {StringView("nouveau/nvc0_fuc41ac"), ConstByteView(gpccs_code.data(), gpccs_code.size())},
      {StringView("nouveau/nvc0_fuc41ad"), ConstByteView(gpccs_data.data(), gpccs_data.size())}};
  driver::MemoryFirmwareSource source{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 4)};
};

NvFermiGdConfig small_config() {
  NvFermiGdConfig c;
  c.pool_bytes = 16ull << 20;
  c.bar1_start = kNvfBar1Window + kNvfScanoutBytes;
  c.bar1_bytes = 32ull << 20;
  c.queue_methods = 0x1000;
  return c;
}

struct Rig {
  explicit Rig(bool pgraph = true, const NvFermiGdConfig& c = small_config()) : gd(board.arena, device, window, c) {
    if (pgraph) board.with_pgraph();
    board.host.device = &device;
    board.graph.device = &device;
    config = board.device_config();
    config.firmware = &firmware.source;
    gpu.install();
  }
  [[nodiscard]] bool start() {
    if (device.start(config) != NvFermiStatus::Ok) return false;
    heap_before = board.arena.live_heap_allocations();
    vram_before = device.vram_in_use();
    const bool ok = gd.initialize();
    if (!ok) printf("initialize: %s (%s)\n", gd.status(), gd.last_message());
    return ok;
  }
  FakeFermiBoard board{0xc0, 0x06c0};
  NvFermiDevice device{board.arena, board.bar0, board.time};
  Firmware firmware;
  NvFermiDeviceConfig config;
  FakeFermi3d gpu{board};
  FakeFermiBar1Window window{board, device};
  NvFermiGraphicsDevice gd;
  uint64_t heap_before = 0;
  uint64_t vram_before = 0;
};

g::ImageDesc colour(uint32_t w, uint32_t h, g::Format f = g::Format::B8G8R8A8Unorm, uint32_t usage = g::kImageColorAttachment | g::kImageSampled) {
  g::ImageDesc d;
  d.extent = {w, h};
  d.format = f;
  d.usage = usage;
  return d;
}

uint32_t bits(float f) { return __builtin_bit_cast(uint32_t, f); }
uint32_t vram32(Rig& r, uint64_t at) { return r.board.bar0.vram32(at); }
uint32_t load32(ConstByteView v, uint64_t at) {
  return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8 | uint32_t{v[at + 2]} << 16 | uint32_t{v[at + 3]} << 24;
}
uint32_t swap_rb(uint32_t p) { return (p & 0xff00ff00u) | ((p >> 16) & 0xffu) | ((p & 0xffu) << 16); }

const char* const kVertex =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "DCL CONST[0]\n"
    "ADD OUT[0], IN[0], CONST[0]\n"
    "MOV OUT[1], IN[1]\n"
    "END\n";
const char* const kFragment =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "MOV OUT[0], IN[0]\n"
    "END\n";
const char* const kTextured =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0..1]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "DCL SVIEW[1], 2D, FLOAT\n"
    "DCL TEMP[0..1]\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D\n"
    "TEX TEMP[1], IN[0], SAMP[1], 2D\n"
    "ADD OUT[0], TEMP[0], TEMP[1]\n"
    "END\n";

struct Pipeline {
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* fs = nullptr;
  g::IPipeline* pipeline = nullptr;
};
g::GraphicsPipelineDesc pipeline_desc(const Pipeline& p, uint32_t textures) {
  g::GraphicsPipelineDesc d;
  d.vertex_shader = p.vs;
  d.fragment_shader = p.fs;
  d.vertex_stride = 32;
  d.attributes[0] = {0, g::VertexFormat::Float4, 0};
  d.attributes[1] = {1, g::VertexFormat::Float4, 16};
  d.attribute_count = 2;
  d.varying_count = 1;
  d.texture_count = textures;
  d.cull_mode = g::CullMode::Back;
  d.depth_test = true;
  d.depth_write = true;
  d.front_face = g::FrontFace::CounterClockwise;
  return d;
}
Pipeline make_pipeline(NvFermiGraphicsDevice& gd, const char* fragment = kFragment, uint32_t textures = 0) {
  Pipeline p;
  g::ShaderModuleDesc v;
  v.stage = g::ShaderStage::Vertex;
  v.tgsi = kVertex;
  g::ShaderModuleDesc f;
  f.stage = g::ShaderStage::Fragment;
  f.tgsi = fragment;
  p.vs = gd.create_shader_module(v);
  p.fs = gd.create_shader_module(f);
  if (!p.vs || !p.fs) {
    printf("module: %s\n", gd.last_message());
    return p;
  }
  p.pipeline = gd.create_graphics_pipeline(pipeline_desc(p, textures));
  if (!p.pipeline) printf("pipeline: %s\n", gd.last_message());
  return p;
}

void bring_up() {
  Rig r;
  CHECK(r.start());
  CHECK(r.gd.ready() && std::string(r.gd.status()) == "ready" && r.gd.fences_waited() == 1 && r.gd.sequence() == 1);
  CHECK(r.gpu.fences == 1 && r.gpu.faults == 0);
  // The 3D fence word where the device waits for it (a VRAM area, written by SET_REPORT_SEMAPHORE through the channel's tables).
  CHECK(r.gpu.state(0, m::kSetReportSemaphoreC) == 1);
  CHECK(r.gpu.state(0, m::kSetReportSemaphoreB) == static_cast<uint32_t>(r.gd.fence_va()));
  // The objects of 11.5 on their subchannels: FERMI_A, the compute class, M2MF and 2D.
  CHECK((r.gpu.state(0, 0) & 0xffff) == 0x9097 && (r.gpu.state(1, 0) & 0xffff) == 0x90c0 && (r.gpu.state(2, 0) & 0xffff) == 0x9039 &&
        (r.gpu.state(3, 0) & 0xffff) == 0x902d);
  // The pools and the code segment at the device's addresses; c[1] bound in groups 0 and 4.
  CHECK(r.gpu.state(0, m::kSetTexHeaderPoolA + 4) == static_cast<uint32_t>(r.gd.pool_va()));
  CHECK(r.gpu.sent(0, m::kBindGroupConstantBuffer) + r.gpu.sent(0, m::kBindGroupConstantBuffer + 4 * 0x20) >= 2);
  // The CPU areas went through BAR1 with kind 0; nothing in the channel is in system memory but the push buffer.
  bool all_pitch = !r.window.kinds.empty();
  for (uint8_t k : r.window.kinds) all_pitch &= k == 0;
  CHECK(all_pitch);
  CHECK(r.gd.pool_bytes() == (16ull << 20) && r.gd.local_bytes() != 0);
  const g::DeviceInfo info = r.gd.info();
  CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu && info.max_push_constant_bytes == 4096 && info.limits.texture_units == 16);
  CHECK((info.features & g::kFeatureBlendState) != 0 && r.gd.buffers_in_place() && r.gd.max_image_dimension() == kNvfGdMaxDimension);
  // NvFermiDevice::map_bar1 refuses system memory, the USERD array, ranges past BAR1 and empty ranges.
  NvFermiMapping bad;
  bad.va = kNvfBar1Window + kNvfScanoutBytes;
  bad.bytes = 4096;
  bad.aperture = hardware::nv_memfifo::NvMemFifoAperture::Vram;
  bad.page_shift = 12;
  NvFermiMapped mapped;
  bad.aperture = hardware::nv_memfifo::NvMemFifoAperture::SystemCoherent;
  CHECK(r.device.map_bar1(bad, &mapped) == NvFermiStatus::BadArgument);
  bad.aperture = hardware::nv_memfifo::NvMemFifoAperture::Vram;
  bad.va = 0;
  CHECK(r.device.map_bar1(bad, &mapped) == NvFermiStatus::BadArgument);
  bad.va = r.device.bar1_bytes() - 4096;
  bad.bytes = 8192;
  CHECK(r.device.map_bar1(bad, &mapped) == NvFermiStatus::BadArgument);
  bad.bytes = 0;
  CHECK(r.device.map_bar1(bad, &mapped) == NvFermiStatus::BadArgument && r.device.unmap_bar1(0, 4096, mapped) == NvFermiStatus::BadArgument);
  CHECK(!r.gd.initialize());   // a second initialize is refused
  r.gd.shutdown();
  CHECK(!r.gd.ready() && !r.gd.has_channel());
  CHECK(r.board.arena.live_heap_allocations() == r.heap_before && r.device.vram_in_use() == r.vram_before);
  // initialize again after shutdown.
  CHECK(r.gd.initialize() && r.gd.ready());
  r.gd.shutdown();
  r.device.stop();
}

void images() {
  Rig r;
  CHECK(r.start());
  for (const g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
    g::IImage* img = r.gd.create_image(colour(70, 20, f));
    CHECK(img != nullptr);
    if (!img) continue;
    const auto* nv = static_cast<const NvFermiGdImage*>(img);
    // 70 pixels are 280 bytes: 5 GOBs a row; 20 rows: blocks of 4 GOBs (Mesa's choice).
    CHECK(nv->kind() == kNvfKindGeneric && nv->pitch() == 320 && nv->block_height() == 2);
    std::vector<uint32_t> in(70 * 20), out(70 * 20, 0);
    for (size_t i = 0; i < in.size(); ++i) in[i] = 0x01020304u * static_cast<uint32_t>(i + 1) ^ 0xa5000000u;
    r.window.kinds.clear();
    CHECK(img->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
    // The transfer went through a BAR1 mapping of the image's kind.
    CHECK(!r.window.kinds.empty() && r.window.kinds[0] == kNvfKindGeneric);
    CHECK(img->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
    CHECK(in == out);
    for (const uint32_t y : {0u, 7u, 8u, 13u, 19u}) {
      for (const uint32_t x : {0u, 15u, 16u, 37u, 69u}) {
        const uint64_t at = nv->vram() + FakeFermi3d::bl_offset(70 * 4, nv->block_height(), x * 4, y);
        const uint32_t want = in[y * 70 + x];
        CHECK(vram32(r, at) == (f == g::Format::B8G8R8A8Unorm ? want : swap_rb(want)));
      }
    }
    CHECK(!img->read_pixels(ArrayView<uint32_t>(out.data(), out.size() - 1)) && r.gd.failure() == NvFermiGdFailure::BadPass);
    r.gd.destroy_image(img);
  }
  // Refusals: formats, mips, layers, samples, stencil, sizes, present usage on RGBA; depth images are not read back.
  CHECK(r.gd.create_image(colour(16, 16, g::Format::R8Unorm)) == nullptr);
  g::ImageDesc mip = colour(16, 16);
  mip.mip_levels = 2;
  CHECK(r.gd.create_image(mip) == nullptr);
  g::ImageDesc ms = colour(16, 16);
  ms.samples = 4;
  CHECK(r.gd.create_image(ms) == nullptr);
  g::ImageDesc layers = colour(16, 16);
  layers.layers = 2;
  CHECK(r.gd.create_image(layers) == nullptr);
  CHECK(r.gd.create_image(colour(kNvfGdMaxDimension + 1, 4)) == nullptr && r.gd.create_image(colour(0, 4)) == nullptr);
  CHECK(r.gd.create_image(colour(4, 4, g::Format::R8G8B8A8Unorm, g::kImagePresent)) == nullptr);
  g::ImageDesc depth = colour(16, 16, g::Format::D32Float, g::kImageDepthAttachment);
  g::IImage* z = r.gd.create_image(depth);
  CHECK(z != nullptr && static_cast<NvFermiGdImage*>(z)->kind() == kNvfKindZ32f);
  std::vector<uint32_t> px(256);
  CHECK(z && !z->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  depth.stencil = true;
  CHECK(r.gd.create_image(depth) == nullptr);
  // Buffers: the CPU writes them in place through BAR1, and the GPU sees the same VRAM.
  g::IBuffer* buffer = r.gd.create_buffer(100, g::kBufferVertex);
  CHECK(buffer != nullptr && buffer->map().size() == 100);
  if (buffer) {
    buffer->map()[8] = 0x5a;
    CHECK(r.board.bar0.vram[static_cast<NvFermiGdBuffer*>(buffer)->vram() + 8] == 0x5a);
  }
  CHECK(r.gd.create_buffer(16, g::kBufferStorage) == nullptr && r.gd.create_buffer(0, g::kBufferVertex) == nullptr);
  // A BAR1 window that shows nothing: the transfer fails, the device stays usable.
  g::IImage* img = r.gd.create_image(colour(8, 8));
  r.window.refuse = true;
  std::vector<uint32_t> small(64);
  CHECK(img && !img->read_pixels(ArrayView<uint32_t>(small.data(), small.size())) && r.gd.failure() == NvFermiGdFailure::OutOfMemory);
  r.window.refuse = false;
  CHECK(r.gd.ready());
  // Every image and buffer still alive is given back by shutdown.
  r.gd.shutdown();
  CHECK(r.board.arena.live_heap_allocations() == r.heap_before && r.device.vram_in_use() == r.vram_before);
  r.device.stop();
}

// A pass: clear, pipeline, vertex and index buffers, push constants, two textures, viewport, scissor, both draws; then present.
void draw_and_present() {
  Rig r;
  CHECK(r.start());
  g::IImage* target = r.gd.create_image(colour(64, 32, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImagePresent));
  g::IImage* depth = r.gd.create_image(colour(64, 32, g::Format::D32Float, g::kImageDepthAttachment));
  g::IImage* tex0 = r.gd.create_image(colour(8, 8));
  g::IImage* tex1 = r.gd.create_image(colour(16, 4, g::Format::R8G8B8A8Unorm, g::kImageSampled));
  Pipeline p = make_pipeline(r.gd, kTextured, 2);
  g::IBuffer* vb = r.gd.create_buffer(3 * 32, g::kBufferVertex);
  g::IBuffer* ib = r.gd.create_buffer(6 * 2, g::kBufferIndex);
  CHECK(target && depth && tex0 && tex1 && p.pipeline && vb && ib);
  if (!target || !depth || !tex0 || !tex1 || !p.pipeline || !vb || !ib) return;
  const uint8_t indices[12] = {0, 0, 1, 0, 2, 0, 2, 0, 1, 0, 0, 0};
  for (uint32_t i = 0; i < 12; ++i) ib->map()[i] = indices[i];
  const auto* pl = static_cast<const NvFermiGdPipeline*>(p.pipeline);
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  CHECK(cb != nullptr);
  if (!cb) return;
  g::SamplerDesc s;
  s.filter = g::Filter::Linear;
  s.address_u = g::AddressMode::ClampToEdge;
  cb->begin();
  cb->bind_texture(0, tex0, s);
  cb->bind_texture(1, tex1, g::SamplerDesc{});
  g::RenderPassBegin pass;
  pass.color = target;
  pass.depth = depth;
  pass.clear_color_value = {0.0f, 1.0f, 0.0f, 1.0f};
  pass.clear_depth_value = 0.25f;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb, 0);
  const float constants[4] = {0.5f, -0.5f, 0, 0};
  cb->push_constants(constants, sizeof(constants));
  g::Viewport v;
  v.x = 8, v.y = 4, v.width = 32, v.height = 16;
  cb->set_viewport(v);
  cb->set_scissor({2, 3, 40, 20});
  cb->set_primitive_topology(g::PrimitiveTopology::TriangleList);
  cb->draw(3, 0, 2, 1);
  cb->bind_index_buffer(ib, g::IndexType::Uint16, 0);
  cb->draw_indexed(6, 0, 0);
  cb->end_render_pass();
  cb->end();
  const uint32_t fences = r.gd.fences_waited();
  const uint32_t invalidates = r.gpu.sent(0, m::kInvalidateTextureHeaderCache);
  CHECK(r.gd.submit(cb));
  if (r.gd.failure() != NvFermiGdFailure::None) printf("submit: %s (%s)\n", nvf_gd_failure_name(r.gd.failure()), r.gd.last_message());
  CHECK(r.gd.fences_waited() == fences + 1 && r.gpu.faults == 0);
  // The clear, executed by the model on the block-linear target: green everywhere.
  std::vector<uint32_t> px(64 * 32);
  CHECK(target->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(px[0] == 0xff00ff00u && px[64 * 32 - 1] == 0xff00ff00u && r.gpu.clears == 1);
  // The colour target: A8R8G8B8 at the image's address with its block height; the depth target ZF32.
  const auto* ti = static_cast<const NvFermiGdImage*>(target);
  CHECK(r.gpu.state(0, m::kSetColorTargetFormat) == 0xcf && r.gpu.state(0, m::kSetColorTargetB) == static_cast<uint32_t>(ti->va()));
  CHECK(((r.gpu.state(0, m::kSetColorTargetMemory) >> 4) & 0xf) == ti->block_height());
  CHECK(r.gpu.state(0, m::kSetColorClearValue + 4) == bits(1.0f));
  // The programs at their offsets (SET_PIPELINE_PROGRAM of stage 1, the vertex program B, and of stage 5, the pixel program).
  CHECK(r.gpu.state(0, m::kSetPipelineProgram + 1 * m::kSetPipelineProgramStride) == pl->state().vertex.offset);
  CHECK(r.gpu.state(0, m::kSetPipelineProgram + 5 * m::kSetPipelineProgramStride) == pl->state().pixel.offset);
  CHECK(r.gpu.sent(0, m::kInvalidateShaderCaches) >= 1);
  // The program code in the code segment, the push constants loaded into c[1] (LOAD_CONSTANT_BUFFER words).
  const auto* vsm = static_cast<const NvFermiGdShaderModule*>(p.vs);
  hardware::nv_fermi::NvFermiVm* vm = r.board.host.channel_vm(r.gd.channel());
  CHECK(vm != nullptr);
  if (vm) {
    const uint8_t* code = r.board.host.byte_pointer(*vm, r.gd.code_va() + pl->state().vertex.offset);
    CHECK(code != nullptr && load32(ConstByteView(code, 4), 0) == load32(vsm->binary().code.view(), 0));
  }
  std::vector<uint32_t> loaded;
  for (const nvfermitest::FakeFermiMethod& mm : r.gpu.log) {
    if (mm.subchannel == 0 && mm.method == m::kLoadConstantBuffer) loaded.push_back(mm.value);
  }
  CHECK(loaded.size() >= 2 && loaded[loaded.size() - 4] == bits(0.5f) && loaded[loaded.size() - 3] == bits(-0.5f));
  // Textures: entries 0 and 1 of the pools written by the CPU, bound in slots 0 and 1 of the pixel group.
  CHECK(load32(r.gd.pool_cpu(), 0) != 0 && load32(r.gd.pool_cpu(), 32) != 0);
  const uint32_t tsc0 = load32(r.gd.pool_cpu(), kNvfTscPoolOffset);
  CHECK((tsc0 & 7) == cls::tsc::k0_AddressU_CLAMP_TO_EDGE);
  CHECK(r.gpu.sent(0, m::kInvalidateTextureHeaderCache) == invalidates + 2);   // one per bind
  // Viewport 0: scale (16, 8), offset (24, 12); the scissor's exclusive maximum.
  CHECK(r.gpu.state(0, m::kSetViewportScaleX) == bits(16.0f) && r.gpu.state(0, m::kSetViewportScaleX + 4) == bits(8.0f));
  CHECK(r.gpu.state(0, m::kSetScissorHorizontal) == ((42u << 16) | 2u) && r.gpu.state(0, m::kSetScissorHorizontal + 4) == ((23u << 16) | 3u));
  // The vertex stream at the buffer's address; three BEGINs (the instanced draw is one per instance, then the indexed one).
  CHECK(r.gpu.state(0, m::kSetVertexStreamALocationB) == static_cast<uint32_t>(static_cast<NvFermiGdBuffer*>(vb)->va()));
  CHECK(r.gpu.sent(0, m::kBegin) == 3 && r.gpu.sent(0, m::kEnd) == 3);
  CHECK(r.gpu.state(0, m::kSetIndexBufferA + 4) == static_cast<uint32_t>(static_cast<NvFermiGdBuffer*>(ib)->va()));

  // Present: an M2MF copy into the pitch surface (B8G8R8A8, 96 x 40, pitch 512) in VRAM the test owns.
  hardware::nv_memfifo::NvMemFifoVramRequest req;
  req.bytes = 128 * 1024;
  req.page_bytes = 128 * 1024;
  const Optional<hardware::nv_memfifo::NvMemFifoVramBlock> scan = r.device.allocate_vram(req);
  CHECK(scan.has_value());
  if (!scan.has_value()) return;
  NvFermiGdPresentSurface surface{scan.value().address + 0x100, 512, 96, 40};
  CHECK(!r.gd.present(target) && r.gd.failure() == NvFermiGdFailure::BadPass);   // no surface yet
  CHECK(r.gd.set_present_surface(surface) && r.gd.has_present_surface());
  NvFermiGdPresentSurface bad = surface;
  bad.pitch = 100;
  CHECK(!r.gd.set_present_surface(bad) && r.gd.present_surface() == surface);
  std::vector<uint32_t> pattern(64 * 32);
  for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = static_cast<uint32_t>(i * 2654435761u) | 0xff000000u;
  CHECK(target->write_pixels(ArrayView<const uint32_t>(pattern.data(), pattern.size())));
  const uint32_t copies = r.gpu.copies;
  CHECK(r.gd.present(target) && r.gpu.copies == copies + 1 && r.gpu.faults == 0);
  bool same = true;
  for (uint32_t y = 0; y < 32; ++y) {
    for (uint32_t x = 0; x < 64; ++x) same &= vram32(r, surface.vram_offset + uint64_t{y} * 512 + x * 4) == pattern[y * 64 + x];
  }
  CHECK(same);
  CHECK(vram32(r, surface.vram_offset + 64 * 4) == 0);   // nothing past the image's width
  CHECK(!r.gd.present(tex0) && r.gd.failure() == NvFermiGdFailure::BadPass);   // not a presentable image
  r.gd.shutdown();
  (void)r.device.release_vram(scan.value().address);
  CHECK(r.board.arena.live_heap_allocations() == r.heap_before && r.device.vram_in_use() == r.vram_before);
  r.device.stop();
}

// Refusals inside a recording and of the resource calls; the device stays usable after each.
void refusals() {
  Rig r;
  CHECK(r.start());
  g::IImage* target = r.gd.create_image(colour(16, 16));
  g::IImage* tex = r.gd.create_image(colour(8, 8));
  Pipeline p = make_pipeline(r.gd);
  g::IBuffer* vb = r.gd.create_buffer(96, g::kBufferVertex);
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  CHECK(target && tex && p.pipeline && vb && cb);
  if (!target || !tex || !p.pipeline || !vb || !cb) return;
  g::SamplerDesc s;
  // A texture that is the pass's target.
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = target;
  cb->begin_render_pass(pass);
  cb->bind_texture(0, target, s);
  cb->end_render_pass();
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvFermiGdFailure::BadPass && r.gd.ready());
  // A draw outside a pass.
  cb->begin();
  cb->bind_pipeline(p.pipeline);
  cb->draw(3);
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvFermiGdFailure::BadDraw && r.gd.ready());
  // A draw without its vertex buffer.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvFermiGdFailure::BadDraw && r.gd.ready());
  // Anisotropy, a comparison sampler: refused.
  s.max_anisotropy = 4;
  cb->begin();
  cb->bind_texture(0, tex, s);
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvFermiGdFailure::TextureRefused);
  // An index range past the buffer.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb);
  cb->bind_index_buffer(vb, g::IndexType::Uint32, 0);
  cb->draw_indexed(100, 0, 0);
  cb->end_render_pass();
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvFermiGdFailure::BadDraw && r.gd.ready());
  // A patch list (no tessellation).
  cb->begin();
  cb->set_primitive_topology(g::PrimitiveTopology::PatchList);
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvFermiGdFailure::Unsupported);
  // Not this device's command buffer.
  CHECK(!r.gd.submit(nullptr) && r.gd.failure() == NvFermiGdFailure::NotRecorded);
  // Pipelines: stencil, several targets, dual-source blending, a geometry stage; modules: no TGSI, a compute stage, bad text.
  g::GraphicsPipelineDesc d = pipeline_desc(p, 0);
  d.stencil.enable = true;
  CHECK(r.gd.create_graphics_pipeline(d) == nullptr);
  d = pipeline_desc(p, 0);
  d.color_target_count = 2;
  CHECK(r.gd.create_graphics_pipeline(d) == nullptr);
  d = pipeline_desc(p, 0);
  d.blend.custom = true;
  d.blend.enable = true;
  d.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(r.gd.create_graphics_pipeline(d) == nullptr);
  d = pipeline_desc(p, 0);
  d.vertex_shader = p.fs;
  CHECK(r.gd.create_graphics_pipeline(d) == nullptr);
  g::ShaderModuleDesc mod;
  mod.stage = g::ShaderStage::Vertex;
  CHECK(r.gd.create_shader_module(mod) == nullptr);
  mod.tgsi = "VERT\nNOT AN INSTRUCTION\nEND\n";
  CHECK(r.gd.create_shader_module(mod) == nullptr);
  mod.stage = g::ShaderStage::Compute;
  mod.tgsi = kVertex;
  CHECK(r.gd.create_shader_module(mod) == nullptr);
  // A pipeline is destroyed with its code: the heap takes it back.
  r.gd.destroy_pipeline(p.pipeline);
  Pipeline again = make_pipeline(r.gd);
  CHECK(again.pipeline != nullptr);
  // Everything here was refused before reaching the GPU: the device still works.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  cb->end();
  CHECK(r.gd.submit(cb) && r.gd.ready() && r.gpu.faults == 0);
  r.gd.shutdown();
  r.device.stop();
}

// Many draws: the queue runs to a fence when it fills, and every draw still arrives.
void spill() {
  NvFermiGdConfig c = small_config();
  c.queue_methods = 1024;
  Rig r(true, c);
  CHECK(r.start());
  g::IImage* target = r.gd.create_image(colour(16, 16));
  Pipeline p = make_pipeline(r.gd);
  g::IBuffer* vb = r.gd.create_buffer(3 * 32, g::kBufferVertex);
  CHECK(target && p.pipeline && vb);
  if (!target || !p.pipeline || !vb) return;
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = target;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(vb);
  for (int i = 0; i < 300; ++i) {
    const float k[4] = {static_cast<float>(i), 0, 0, 0};
    cb->push_constants(k, sizeof(k));
    cb->draw(3);
  }
  cb->end_render_pass();
  cb->end();
  const uint32_t before = r.gd.fences_waited();
  CHECK(r.gd.submit(cb));
  CHECK(r.gd.fences_waited() > before + 2 && r.gpu.sent(0, m::kBegin) == 300 && r.gpu.faults == 0);
  r.gd.shutdown();
  r.device.stop();
}

// The GPU fails: the 3D fence never written, then a host that never runs; the device is lost and refuses everything after.
void lost() {
  for (int mode = 0; mode < 2; ++mode) {
    Rig r;
    CHECK(r.start());
    g::IImage* target = r.gd.create_image(colour(16, 16));
    g::ICommandBuffer* cb = r.gd.create_command_buffer();
    CHECK(target && cb);
    if (!target || !cb) continue;
    cb->begin();
    g::RenderPassBegin pass;
    pass.color = target;
    cb->begin_render_pass(pass);
    cb->end_render_pass();
    cb->end();
    if (mode == 0) r.gpu.drop_fences = true;
    else r.board.host.halted = true;
    CHECK(!r.gd.submit(cb) && r.gd.failure() == NvFermiGdFailure::GpuFailed && r.gd.lost() && !r.gd.ready());
    CHECK(r.gd.create_buffer(16, g::kBufferVertex) == nullptr && r.gd.create_image(colour(4, 4)) == nullptr);
    CHECK(!r.gd.submit(cb) && r.gd.failure() == NvFermiGdFailure::NotReady);
    r.board.host.halted = false;
    r.gd.shutdown();
    CHECK(r.board.arena.live_heap_allocations() == r.heap_before);
    r.device.stop();
  }
}

// Initialisation that cannot succeed leaves nothing behind.
void init_failures() {
  {
    Rig r(false);   // PGRAPH never comes up: no firmware answer
    CHECK(r.device.start(r.config) == NvFermiStatus::Ok);
    const uint64_t heap = r.board.arena.live_heap_allocations();
    CHECK(!r.gd.initialize() && !r.gd.ready() && r.board.arena.live_heap_allocations() == heap);
    r.device.stop();
  }
  {
    Rig r;   // the NvFermiDevice was never started
    CHECK(!r.gd.initialize());
  }
  const auto refused = [](NvFermiGdConfig c) {
    Rig r(true, c);
    if (r.device.start(r.config) != NvFermiStatus::Ok) return false;
    const uint64_t heap = r.board.arena.live_heap_allocations();
    const uint64_t vram = r.device.vram_in_use();
    const bool ok = !r.gd.initialize() && r.board.arena.live_heap_allocations() == heap && r.device.vram_in_use() == vram;
    r.device.stop();
    return ok;
  };
  NvFermiGdConfig c = small_config();
  c.pool_bytes = 1 << 20;
  CHECK(refused(c));
  c = small_config();
  c.pool_bytes = 1ull << 30;   // more than the board has
  CHECK(refused(c));
  c = small_config();
  c.bar1_start = kNvfBar1Window - 4096;
  CHECK(refused(c));
  c = small_config();
  c.bar1_start = 250ull << 20;   // past the 256 MiB aperture
  CHECK(refused(c));
  c = small_config();
  c.wait_us = 0;
  CHECK(refused(c));
  c = small_config();
  c.queue_methods = 10;
  CHECK(refused(c));
  {
    Rig r;   // a BAR1 window that shows nothing
    CHECK(r.device.start(r.config) == NvFermiStatus::Ok);
    const uint64_t heap = r.board.arena.live_heap_allocations();
    const uint64_t vram = r.device.vram_in_use();
    r.window.refuse = true;
    CHECK(!r.gd.initialize() && r.board.arena.live_heap_allocations() == heap && r.device.vram_in_use() == vram);
    r.window.refuse = false;
    CHECK(r.gd.initialize());
    r.gd.shutdown();
    r.device.stop();
  }
  {
    Rig r;   // the GPU never answers the first fence
    CHECK(r.device.start(r.config) == NvFermiStatus::Ok);
    const uint64_t heap = r.board.arena.live_heap_allocations();
    r.board.host.halted = true;
    CHECK(!r.gd.initialize() && r.board.arena.live_heap_allocations() == heap);
    r.board.host.halted = false;
    r.device.stop();
  }
  {
    Rig r;   // the NvFermiDevice stops first: shutdown only forgets
    CHECK(r.start());
    r.device.stop();
    r.gd.shutdown();
    CHECK(!r.gd.ready() && !r.gd.has_channel());
  }
}

}  // namespace

int main() {
  bring_up();
  images();
  draw_and_present();
  refusals();
  spill();
  lost();
  init_failures();
  return nvfermitest::report("NvFermiGraphicsDeviceTest");
}
