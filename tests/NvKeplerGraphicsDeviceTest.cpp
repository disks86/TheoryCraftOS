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

// NvKeplerGraphicsDevice (status file H3) on a whole NvKeplerDevice (the board model of NvKeplerDeviceTest, with FECS and its firmware)
// and a GPU model that runs both of its channels while the driver waits: whenever a channel's GP_PUT is ahead of GP_GET, the BAR1 pages
// of the device's VRAM range are made consistent (FakeNvKeplerVram keeps BAR1 as a buffer of its own: what the CPU wrote through BAR1 goes
// to VRAM, what the GPU then wrote to VRAM goes back to BAR1, byte by byte) and FakeNvKeplerHost runs the channel. Checked: the
// bring-up (3D class, initial state, constant bindings, the probe copy) to its fence; images in VRAM as block-linear surfaces, written
// and read back through the copy engine with the bytes where 9.8 puts them; a pass with a clear, a pipeline, vertex and index buffers,
// push constants in c[1], two textures (fresh TIC/TSC entries, the handles in c[2]), viewport, scissor and both draw kinds; present by
// a copy into a pitch surface; suspend and resume across a wipe of the device's VRAM; a GPU that stops answering (the device is lost);
// refusals of what the device does not offer; running out of VRAM; a device without context firmware; the teardown hook dropping the
// 3D device when NvKeplerDevice stops under it; nothing left allocated afterwards.
#include <stdio.h>
#include <string.h>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerFecs.hpp"
#include "FakeNvKeplerHost.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGraphicsDevice.hpp"

using namespace hardware::nv_kepler;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::driver::MemoryFirmwareSource;
using nvktest::FakeNvKeplerFecs;
using nvktest::FakeNvKeplerHost;
using nvktest::FakeNvKeplerVram;
namespace g = graphics;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kRangeStart = 32 * kMiB, kRangeBytes = 32 * kMiB;   // the device's VRAM in these tests
constexpr uint64_t kPresentAt = 8 * kMiB;                              // a scanout surface below it

std::vector<uint8_t> image(uint32_t bytes, uint8_t seed) {
  std::vector<uint8_t> out(bytes);
  for (uint32_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(i * 5 + seed);
  return out;
}

uint32_t bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

// The board of NvKeplerDeviceTest: a GK104/GK110 with 128 MiB, two GPCs of two TPCs, FECS with NVIDIA's firmware.
struct Board {
  explicit Board(uint16_t chipset)
      : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes), vram(bar0, 128 * kMiB, 64 * kMiB), fecs(bar0, vram, chip.mc_unk260),
        code(image(0x800, 1)), data(image(0x200, 2)) {
    bar0.poke(0x000000, (uint32_t{chipset} << 20) | 0xa1);
    bar0.poke(0x101000, 0x00400000);
    bar0.poke(0x02240c, 0x2);
    bar0.define(0x6013d4).width(1);
    bar0.define(0x6013d5).width(1);
    bar0.poke(0x000200, 0x0000110f);
    bar0.poke(0x100c80, 0x00ff8000u);
    bar0.define(0x000204).read_only(~uint64_t{0x7});
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    bar0.poke(0x022438, 2);
    bar0.poke(0x02243c, 2);
    bar0.poke(0x022554, 0);
    bar0.poke(0x11020c, 64);
    bar0.poke(0x11120c, 64);
    bar0.poke(0x17e8dc, 0x20000000);
    const bool two = chip.ppc_per_gpc == 2;
    bar0.poke(0x409604, (2u << 16) | 2u);
    for (uint32_t gpc = 0; gpc < 2; ++gpc) {
      bar0.poke(0x500000 + gpc * 0x8000 + 0x2608, 2);
      bar0.poke(0x500000 + gpc * 0x8000 + 0x0c30, two ? 0x1 : 0x3);
      if (two) bar0.poke(0x500000 + gpc * 0x8000 + 0x0c34, 0x2);
    }
    bar0.define(0x404170).on_write([this](uint64_t v) { bar0.poke(0x404170, v & ~uint64_t{0x10}); });
    bar0.poke(0x021100 + 0x1a8, 1);
    bar0.poke(0x020400, 47);
    vram.bar2_bytes = 16 * kMiB;
    prefixed = std::string("nouveau/") + chip.firmware_prefix + "_fuc409c";
    images[0] = {::StringView(prefixed.c_str()), ConstByteView(code.data(), code.size())};
    images[1] = {"nouveau/fuc409d", ConstByteView(data.data(), data.size())};
    images[2] = {"nouveau/fuc41ac", ConstByteView(code.data(), code.size())};
    images[3] = {"nouveau/fuc41ad", ConstByteView(data.data(), data.size())};
  }
  NvKeplerDeviceConfig config(hardware::driver::IFirmwareSource* source) {
    NvKeplerDeviceConfig c;
    c.allocator = &arena;
    c.bar0 = &bar0;
    c.time = &time;
    c.windows = &vram;
    c.firmware = source;
    c.bar1_bytes = 64 * kMiB;
    c.bar2_bytes = 16 * kMiB;
    c.pci_device = 0x1180;
    return c;
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerVram vram;
  FakeNvKeplerFecs fecs;
  std::vector<uint8_t> code, data;
  std::string prefixed;
  MemoryFirmwareSource::Image images[4];
};

// The GPU: runs the 3D device's channels during the driver's waits (every 10 us of fake time).
class Gpu {
 public:
  Gpu(Board& board, NvKeplerDevice& device) : b_(board), dev_(device), alive_(std::make_shared<bool>(true)) { schedule(); }
  ~Gpu() { *alive_ = false; }
  Gpu(const Gpu&) = delete;
  Gpu& operator=(const Gpu&) = delete;

  NvKeplerGraphicsDevice* gd = nullptr;
  bool hang = false;   // the GPU stops working: no entry is fetched any more
  int runs = 0;

  FakeNvKeplerHost* host(const NvKeplerChannel* channel) {
    const auto it = hosts_.find(channel != nullptr ? channel->instance().address : 0);
    return it == hosts_.end() ? nullptr : it->second.get();
  }
  int errors() const {
    int n = 0;
    for (const auto& h : hosts_) n += h.second->errors;
    return n;
  }
  int unsupported() const {
    int n = 0;
    for (const auto& h : hosts_) n += h.second->unsupported;
    return n;
  }
  // The BAR1 pages that show the device's VRAM range: (BAR1 offset, VRAM address).  (The rest of BAR1, USERD and the scanout, is the
  // host model's or the display's.)
  std::vector<std::pair<uint64_t, uint64_t>> bar1_pages() const {
    std::vector<std::pair<uint64_t, uint64_t>> out;
    const uint32_t binding = static_cast<uint32_t>(b_.bar0.peek(0x001704));
    if ((binding & 0x80000000u) == 0) return out;
    const uint64_t pd = b_.vram.directory_of_block((uint64_t{binding} & 0x0fffffff) << 12);
    const uint64_t bar1_bytes = b_.vram.bar1().size();
    const uint64_t lo = gd != nullptr ? gd->vram_start() : kRangeStart, hi = gd != nullptr ? gd->vram_end() : kRangeStart + kRangeBytes;
    for (uint64_t offset = 0; offset < bar1_bytes; offset += 0x1000) {
      const std::optional<nvktest::KeplerPte> pte = b_.vram.translate(pd, offset);
      if (pte && pte->aperture == 0 && pte->physical >= lo && pte->physical < hi) {
        out.emplace_back(offset, pte->physical);
      }
    }
    return out;
  }
  // The power goes: the device's VRAM (and what BAR1 shows of it) is lost.
  void wipe() {
    for (const auto& p : bar1_pages()) memset(b_.vram.bar1().data() + p.first, 0x5a, 0x1000);
    memset(b_.vram.data() + kRangeStart, 0x5a, kRangeBytes);
  }

 private:
  void schedule() {
    std::shared_ptr<bool> alive = alive_;
    b_.time.at(10, [this, alive] {
      if (!*alive) return;
      step();
      schedule();
    });
  }
  void step() {
    if (gd == nullptr || hang || !dev_.running() || dev_.fifo() == nullptr) return;
    const NvKeplerChannel* channels[2] = {gd->graphics_channel(), gd->copy_channel()};
    for (const NvKeplerChannel* ch : channels) {
      if (ch == nullptr || !ch->live()) continue;
      const uint64_t userd = dev_.fifo()->userd_bar1() + uint64_t{ch->id()} * 0x200;
      if (b_.vram.bar1_read32(userd + 0x88) == b_.vram.bar1_read32(userd + 0x8c)) continue;
      auto& slot = hosts_[ch->instance().address];
      if (!slot) slot = std::make_unique<FakeNvKeplerHost>(b_.vram, ch->instance().address, userd);
      // CPU writes through BAR1 reach VRAM; the GPU runs; its VRAM writes show through BAR1.
      const auto pages = bar1_pages();
      uint8_t* bar1 = b_.vram.bar1().data();
      uint8_t* vram = b_.vram.data();
      std::vector<uint8_t> before(pages.size() * 0x1000);
      for (size_t i = 0; i < pages.size(); ++i) {
        memcpy(vram + pages[i].second, bar1 + pages[i].first, 0x1000);
        memcpy(before.data() + i * 0x1000, vram + pages[i].second, 0x1000);
      }
      slot->run();
      ++runs;
      for (size_t i = 0; i < pages.size(); ++i) {
        for (uint32_t k = 0; k < 0x1000; ++k) {
          const uint8_t now = vram[pages[i].second + k];
          if (now != before[i * 0x1000 + k]) bar1[pages[i].first + k] = now;
        }
      }
    }
  }
  Board& b_;
  NvKeplerDevice& dev_;
  std::shared_ptr<bool> alive_;
  std::map<uint64_t, std::unique_ptr<FakeNvKeplerHost>> hosts_;
};

NvKeplerGdConfig small_config() {
  NvKeplerGdConfig c;
  c.vram_start = kRangeStart;
  c.vram_bytes = kRangeBytes;
  c.code_bytes = 0x10000;
  c.staging_bytes = 0x10000;
  return c;
}

// A started device with its 3D device.
struct Rig {
  explicit Rig(uint16_t chipset = 0xe4, NvKeplerGdConfig config = small_config(), bool firmware = true)
      : board(chipset), source(ArrayView<const MemoryFirmwareSource::Image>(board.images, 4)), heap_before(board.arena.live_heap_allocations()),
        device(board.config(firmware ? &source : nullptr)), gpu(board, device), gd(board.arena, device, board.time, nullptr, config) {}
  bool start() {
    if (device.start() != NvKeplerStatus::Ok) {
      printf("device: %s\n", device.status());
      return false;
    }
    gpu.gd = &gd;
    after_device = board.arena.live_heap_allocations();
    const bool ok = gd.initialize();
    if (!ok) printf("initialize: %s (%s, %s)\n", gd.status(), nvk_gd_failure_name(gd.failure()), gd.last_message());
    return ok;
  }
  Board board;
  MemoryFirmwareSource source;
  uint64_t heap_before, after_device = 0;
  NvKeplerDevice device;
  Gpu gpu;
  NvKeplerGraphicsDevice gd;
};

g::ImageDesc colour(uint32_t w, uint32_t h, g::Format f = g::Format::B8G8R8A8Unorm,
                    uint32_t usage = g::kImageColorAttachment | g::kImageSampled | g::kImagePresent) {
  g::ImageDesc d;
  d.extent = {w, h};
  d.format = f;
  d.usage = usage;
  return d;
}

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
Pipeline make_pipeline(NvKeplerGraphicsDevice& gd, const char* fragment = kFragment, uint32_t textures = 0) {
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
  p.pipeline = gd.create_graphics_pipeline(d);
  if (!p.pipeline) printf("pipeline: %s\n", gd.last_message());
  return p;
}

uint32_t load_word(ConstByteView v) {
  return v.size() < 4 ? 0 : uint32_t{v[0]} | uint32_t{v[1]} << 8 | uint32_t{v[2]} << 16 | uint32_t{v[3]} << 24;
}

// The word at a VRAM address.
uint32_t vram32(Board& b, uint64_t address) { return b.vram.read32(address); }

// Bring-up: the initial state to its fence on the 3D channel, the copy class with its probe copy, nothing refused by the model.
void bring_up() {
  Rig r;
  CHECK(r.start());
  CHECK(r.gd.ready() && std::string(r.gd.status()) == "ready" && r.gd.copies() == 1 && r.gd.fences_waited() == 2);
  CHECK(r.gpu.errors() == 0 && r.gpu.unsupported() == 0);
  FakeNvKeplerHost* host = r.gpu.host(r.gd.graphics_channel());
  CHECK(host != nullptr && host->reports == 1);
  if (host != nullptr) {
    CHECK(host->threed(0x1608) == static_cast<uint32_t>(r.gd.code_va() >> 32) || host->threed(0x160c) == static_cast<uint32_t>(r.gd.code_va()));
    // The fence word landed where the device waits for it.
    CHECK(host->read_va(r.gd.fence_va()) == 1);
  }
  CHECK(r.gd.graphics_channel()->runlist() == r.device.fifo()->engine_runlist(NvKeplerEngineKind::Gr).value());
  CHECK(r.gd.copy_channel()->runlist() == r.device.fifo()->engine_runlist(NvKeplerEngineKind::Ce0).value());
  CHECK(r.gd.context() != nullptr);
  const g::DeviceInfo info = r.gd.info();
  CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu && info.max_push_constant_bytes == 4096 && info.limits.texture_units == 16);
  CHECK((info.features & g::kFeatureBlendState) != 0 && r.gd.buffers_in_place() && r.gd.max_image_dimension() == 8192);
  CHECK(r.gd.vram_start() == kRangeStart && r.gd.vram_end() == kRangeStart + kRangeBytes);
  // A second initialize is refused; shutdown gives everything back.
  CHECK(!r.gd.initialize());
  r.gd.shutdown();
  CHECK(!r.gd.ready());
  if (r.board.arena.live_heap_allocations() != r.after_device)
    printf("  left: %lld\n", (long long)(r.board.arena.live_heap_allocations() - r.after_device));
  CHECK(r.board.arena.live_heap_allocations() == r.after_device);
  r.gpu.gd = nullptr;
  r.device.stop();
  CHECK(r.board.arena.live_heap_allocations() == r.heap_before);
}

// Images: block-linear in VRAM, written and read back through the copy engine; RGBA swaps red and blue in memory.
void images() {
  Rig r;
  CHECK(r.start());
  for (const g::Format f : {g::Format::B8G8R8A8Unorm, g::Format::R8G8B8A8Unorm}) {
    const uint32_t usage = g::kImageColorAttachment | g::kImageSampled;
    g::IImage* img = r.gd.create_image(colour(70, 20, f, usage));
    CHECK(img != nullptr);
    if (!img) continue;
    const auto* nv = static_cast<const NvKeplerGdImage*>(img);
    // 20 rows: blocks of 4 GOBs (32 rows); 70 pixels are 280 bytes, 5 GOBs a row.
    CHECK(nv->kind() == kNvKeplerKindGeneric && nv->block_height() == 2 && nv->row_bytes() == 320 && (nv->vram() & 0x1ffff) == 0);
    CHECK(nv->vram() >= kRangeStart && nv->vram() < kRangeStart + kRangeBytes);
    std::vector<uint32_t> in(70 * 20), out(70 * 20, 0);
    for (size_t i = 0; i < in.size(); ++i) in[i] = 0x01020304u * static_cast<uint32_t>(i + 1) ^ 0xa5000000u;
    CHECK(img->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
    CHECK(img->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
    CHECK(in == out);
    // Pixel (37, 13) where 9.8 puts it, in the format's byte order.
    const uint64_t at = nv->vram() + FakeNvKeplerHost::blocklinear_offset(70, 2, 37, 13);
    const uint32_t want = in[13 * 70 + 37];
    CHECK(vram32(r.board, at) == (f == g::Format::B8G8R8A8Unorm ? want : ((want & 0xff00ff00u) | ((want >> 16) & 0xff) | ((want & 0xff) << 16))));
    CHECK(!img->read_pixels(ArrayView<uint32_t>(out.data(), out.size() - 1)));
    r.gd.destroy_image(img);
  }
  // An image taller than the staging area holds in one copy (0x10000 / (256 x 4) = 64 rows): several copies.
  {
    g::IImage* tall = r.gd.create_image(colour(256, 200));
    CHECK(tall != nullptr && static_cast<NvKeplerGdImage*>(tall)->block_height() == 4);
    std::vector<uint32_t> in(256 * 200), out(256 * 200, 0);
    for (size_t i = 0; i < in.size(); ++i) in[i] = static_cast<uint32_t>(i * 2654435761u);
    const uint32_t copies = r.gd.copies();
    CHECK(tall && tall->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())) && r.gd.copies() == copies + 4);
    CHECK(tall && tall->read_pixels(ArrayView<uint32_t>(out.data(), out.size())) && in == out);
    r.gd.destroy_image(tall);
  }
  CHECK(r.gpu.errors() == 0 && r.gpu.unsupported() == 0);
  // Refusals: formats, mips, layers, samples, stencil, sizes, present usage on RGBA; depth images are not read back.
  CHECK(r.gd.create_image(colour(16, 16, g::Format::R8Unorm)) == nullptr);
  g::ImageDesc mip = colour(16, 16);
  mip.mip_levels = 2;
  CHECK(r.gd.create_image(mip) == nullptr);
  g::ImageDesc ms = colour(16, 16);
  ms.samples = 4;
  CHECK(r.gd.create_image(ms) == nullptr);
  CHECK(r.gd.create_image(colour(8193, 4)) == nullptr && r.gd.create_image(colour(0, 4)) == nullptr);
  CHECK(r.gd.create_image(colour(4, 4, g::Format::R8G8B8A8Unorm, g::kImagePresent)) == nullptr);
  g::ImageDesc depth = colour(16, 16, g::Format::D32Float, g::kImageDepthAttachment);
  g::IImage* z = r.gd.create_image(depth);
  CHECK(z != nullptr && static_cast<NvKeplerGdImage*>(z)->kind() == kNvKeplerKindZ32f);
  std::vector<uint32_t> px(256);
  CHECK(z && !z->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  depth.stencil = true;
  CHECK(r.gd.create_image(depth) == nullptr);
  // Buffers: the CPU writes them in place, through BAR1.
  g::IBuffer* buffer = r.gd.create_buffer(100, g::kBufferVertex);
  CHECK(buffer != nullptr && buffer->map().size() == 100);
  CHECK(r.gd.create_buffer(16, g::kBufferStorage) == nullptr && r.gd.create_buffer(0, g::kBufferVertex) == nullptr);
}

// A pass: clear, pipeline, vertex and index buffers, push constants, two textures, viewport, scissor, both draws.
void draw_pass() {
  Rig r;
  CHECK(r.start());
  g::IImage* target = r.gd.create_image(colour(64, 32));
  g::IImage* depth = r.gd.create_image(colour(64, 32, g::Format::D32Float, g::kImageDepthAttachment));
  g::IImage* tex0 = r.gd.create_image(colour(8, 8));
  g::IImage* tex1 = r.gd.create_image(colour(16, 4, g::Format::R8G8B8A8Unorm, g::kImageSampled));
  Pipeline p = make_pipeline(r.gd, kTextured, 2);
  g::IBuffer* vb = r.gd.create_buffer(3 * 32, g::kBufferVertex);
  g::IBuffer* ib = r.gd.create_buffer(6 * 2, g::kBufferIndex);
  CHECK(target && depth && tex0 && tex1 && p.pipeline && vb && ib);
  if (!target || !depth || !tex0 || !tex1 || !p.pipeline || !vb || !ib) return;
  const uint16_t indices[6] = {0, 1, 2, 2, 1, 0};
  memcpy(ib->map().data(), indices, sizeof(indices));
  const auto* pl = static_cast<const NvKeplerGdPipeline*>(p.pipeline);
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  CHECK(cb != nullptr);
  g::SamplerDesc s;
  s.filter = g::Filter::Linear;
  s.address_u = g::AddressMode::ClampToEdge;
  cb->begin();
  cb->bind_texture(0, tex0, s);
  cb->bind_texture(1, tex1, g::SamplerDesc{});
  g::RenderPassBegin pass;
  pass.color = target;
  pass.depth = depth;
  pass.clear_color_value = {1.0f, 0.0f, 0.0f, 1.0f};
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
  CHECK(r.gd.submit(cb));
  if (r.gd.failure() != NvKeplerGdFailure::None) printf("submit: %s (%s)\n", nvk_gd_failure_name(r.gd.failure()), r.gd.last_message());
  CHECK(r.gd.fences_waited() == fences + 1);
  CHECK(r.gpu.errors() == 0 && r.gpu.unsupported() == 0);
  FakeNvKeplerHost* host = r.gpu.host(r.gd.graphics_channel());
  CHECK(host != nullptr);
  if (host == nullptr) return;
  // The clear: red in the target, 0.25 in the depth surface (pixel (10, 9), block-linear).
  std::vector<uint32_t> px(64 * 32);
  CHECK(target->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(px[0] == 0xffff0000u && px[64 * 32 - 1] == 0xffff0000u);
  const auto* zi = static_cast<const NvKeplerGdImage*>(depth);
  CHECK(vram32(r.board, zi->vram() + FakeNvKeplerHost::blocklinear_offset(64, zi->block_height(), 10, 9)) == bits(0.25f));
  // The colour target: A8R8G8B8 at the image's address; the depth target ZF32.
  CHECK(host->threed(0x0800 + 0x10) == 0xcf && host->threed(0x0fe8) == 0xa);
  CHECK(host->threed(0x0800 + 0x04) == static_cast<uint32_t>(static_cast<NvKeplerGdImage*>(target)->va()));
  // Two draws (the instanced one is BEGIN / END per instance), with the pipeline's programs and the vertex buffer.
  CHECK(host->draws.size() == 3);
  for (const FakeNvKeplerHost::Draw& d : host->draws) {
    CHECK(d.topology == 4 && d.vertex_program == pl->state().vertex.offset && d.pixel_program == pl->state().pixel.offset);
    CHECK(d.stream0 == static_cast<NvKeplerGdBuffer*>(vb)->va());
  }
  if (host->draws.size() == 3) {
    CHECK(!host->draws[0].indexed && host->draws[0].count == 3 && host->draws[0].base_instance == 1);
    CHECK(host->draws[2].indexed && host->draws[2].count == 6 && host->draws[2].index_address == static_cast<NvKeplerGdBuffer*>(ib)->va());
  }
  // The push constants in c[1], the handles in c[2]: entries 0 and 1 of the pools.
  CHECK(host->read_va(r.gd.constants_va()) == bits(0.5f) && host->read_va(r.gd.constants_va() + 4) == bits(-0.5f));
  uint32_t handle1 = 0;
  CHECK(nvk_texture_handle(1, 1, &handle1));
  CHECK(host->read_va(r.gd.constants_va() + kNvKeplerGdPushConstantBytes) == 0 &&
        host->read_va(r.gd.constants_va() + kNvKeplerGdPushConstantBytes + 4) == handle1);
  // The TIC entry of unit 1 (RGBA: no swap) and the TSC entry of unit 0 (clamp to edge, linear) as nvk_tic_entry / nvk_tsc_entry make them.
  NvKeplerTextureView view;
  view.address = static_cast<NvKeplerGdImage*>(tex1)->va();
  view.components = texhead::kTexhead0_ComponentSizes_A8b8g8r8;
  view.width = 16;
  view.height = 4;
  view.block_height = 0;
  NvKeplerTicEntry tic;
  CHECK(nvk_tic_entry(view, &tic) == NvKeplerStatus::Ok);
  for (uint32_t w = 0; w < kNvKeplerTicWords; ++w) CHECK(vram32(r.board, r.gd.pools_vram() + kNvKeplerTicBytes + 4 * w) == tic.words[w]);
  const uint32_t tsc0 = vram32(r.board, r.gd.pools_vram() + kNvKeplerGdPoolEntries * kNvKeplerTicBytes);
  CHECK((tsc0 & 7) == texhead::kTexsamp0_AddressU_ClampToEdge);
  // Viewport 0: scale (16, 8), offset (24, 12); the scissor's exclusive maximum.
  CHECK(host->threed(0x0a00) == bits(16.0f) && host->threed(0x0a04) == bits(8.0f));
  CHECK(host->threed(0x0a0c) == bits(24.0f) && host->threed(0x0a10) == bits(12.0f));
  CHECK(host->threed(0x0e04) == ((42u << 16) | 2u) && host->threed(0x0e08) == ((23u << 16) | 3u));
  // The programs are in the program heap at their offsets.
  const auto* vs = static_cast<const NvKeplerGdShaderModule*>(p.vs);
  CHECK(vram32(r.board, r.gd.code_vram() + pl->state().vertex.offset) == load_word(vs->binary().code.view()));
  // Refusals inside a recording: a texture that is the pass's target, a draw outside a pass, a missing texture.
  cb->begin();
  g::RenderPassBegin pass2;
  pass2.color = target;
  cb->begin_render_pass(pass2);
  cb->bind_texture(0, target, s);
  cb->end_render_pass();
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvKeplerGdFailure::BadPass && r.gd.ready());
  cb->begin();
  cb->bind_pipeline(p.pipeline);
  cb->draw(3);
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvKeplerGdFailure::BadDraw && r.gd.ready());
  s.max_anisotropy = 4;
  cb->begin();
  cb->bind_texture(0, tex0, s);
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvKeplerGdFailure::TextureRefused);
  r.gd.destroy_command_buffer(cb);
  CHECK(r.gd.ready() && r.gpu.errors() == 0);
}

// Many draws in a small push segment: the segment runs to a fence when it fills, and every draw still arrives.
void spill() {
  NvKeplerGdConfig c = small_config();
  c.push_words = 1024;
  Rig r(0xf0, c);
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
  CHECK(r.gd.fences_waited() > before + 2);
  FakeNvKeplerHost* host = r.gpu.host(r.gd.graphics_channel());
  CHECK(host && host->draws.size() == 300 && r.gpu.errors() == 0);
  // The last constants written are the last draw's.
  CHECK(host && host->read_va(r.gd.constants_va()) == bits(299.0f));
}

// Present: a copy of the image into the pitch surface the owner names.
void present() {
  Rig r;
  CHECK(r.start());
  g::IImage* img = r.gd.create_image(colour(20, 10, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment | g::kImagePresent));
  CHECK(img != nullptr);
  if (!img) return;
  std::vector<uint32_t> in(200);
  for (size_t i = 0; i < in.size(); ++i) in[i] = 0xff000000u | static_cast<uint32_t>(i * 977);
  CHECK(img->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
  CHECK(!r.gd.present(img) && r.gd.failure() == NvKeplerGdFailure::BadPass);   // no surface yet
  // Refused surfaces: misaligned, a pitch below the width, outside VRAM.
  CHECK(!r.gd.set_present_surface({kPresentAt + 4, 128, 20, 10}) && !r.gd.set_present_surface({kPresentAt, 64, 20, 10}) &&
        !r.gd.set_present_surface({128 * kMiB, 128, 20, 10}) && !r.gd.has_present_surface());
  CHECK(r.gd.set_present_surface({kPresentAt, 128, 16, 8}));   // smaller than the image: clipped
  CHECK(r.gd.present(img));
  for (uint32_t y = 0; y < 10; ++y) {
    for (uint32_t x = 0; x < 20; ++x) {
      const uint32_t got = vram32(r.board, kPresentAt + uint64_t{y} * 128 + x * 4);
      if (x < 16 && y < 8) CHECK(got == in[y * 20 + x]);
    }
  }
  // An image without present usage, and one of another device, are refused.
  g::IImage* other = r.gd.create_image(colour(4, 4, g::Format::B8G8R8A8Unorm, g::kImageSampled));
  CHECK(other && !r.gd.present(other) && r.gd.failure() == NvKeplerGdFailure::BadPass);
  CHECK(r.gpu.errors() == 0 && r.gpu.unsupported() == 0);
}

// Suspend and resume (15.8): the device's VRAM is wiped while the device sleeps, and comes back.
void suspend_and_resume() {
  Rig r;
  CHECK(r.start());
  g::IImage* img = r.gd.create_image(colour(40, 24));
  g::IBuffer* buffer = r.gd.create_buffer(64, g::kBufferVertex);
  Pipeline p = make_pipeline(r.gd);
  CHECK(img && buffer && p.pipeline);
  if (!img || !buffer || !p.pipeline) return;
  std::vector<uint32_t> in(40 * 24), out(40 * 24, 0);
  for (size_t i = 0; i < in.size(); ++i) in[i] = static_cast<uint32_t>(i * 40503u) | 0xff000000u;
  CHECK(img->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
  for (uint32_t i = 0; i < 64; ++i) buffer->map()[i] = static_cast<uint8_t>(i * 3 + 1);
  const uint64_t code = r.gd.code_vram();
  const uint32_t code_word = vram32(r.board, code + static_cast<const NvKeplerGdPipeline*>(p.pipeline)->state().vertex.offset);

  CHECK(r.gd.suspend() && r.gd.suspended());
  CHECK(r.gd.create_image(colour(4, 4)) == nullptr && r.gd.create_command_buffer() == nullptr);   // nothing new while suspended
  CHECK(r.device.suspend() == NvKeplerStatus::Ok);
  r.gpu.wipe();
  CHECK(r.device.resume() == NvKeplerStatus::Ok);
  CHECK(r.gd.resume() && !r.gd.suspended() && r.gd.ready());
  // Everything is back: the image, the buffer, the programs; and work continues.
  CHECK(img->read_pixels(ArrayView<uint32_t>(out.data(), out.size())) && in == out);
  bool same = true;
  for (uint32_t i = 0; i < 64; ++i) same &= buffer->map()[i] == static_cast<uint8_t>(i * 3 + 1);
  CHECK(same);
  CHECK(vram32(r.board, code + static_cast<const NvKeplerGdPipeline*>(p.pipeline)->state().vertex.offset) == code_word);
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = img;
  pass.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
  cb->begin_render_pass(pass);
  cb->bind_pipeline(p.pipeline);
  cb->bind_vertex_buffer(buffer);
  cb->draw(1);
  cb->end_render_pass();
  cb->end();
  CHECK(r.gd.submit(cb));
  CHECK(img->read_pixels(ArrayView<uint32_t>(out.data(), out.size())) && out[0] == 0xff0000ffu && out[40 * 24 - 1] == 0xff0000ffu);
  CHECK(r.gpu.errors() == 0 && r.gpu.unsupported() == 0);
  // The owner's calls in the wrong state are refused.
  CHECK(!r.gd.resume());
  r.gd.shutdown();
  CHECK(r.board.arena.live_heap_allocations() == r.after_device);
}

// A GPU that stops answering: the wait runs out, the device is lost and refuses everything after.
void hang() {
  NvKeplerGdConfig c = small_config();
  c.wait_us = 50'000;
  Rig r(0xe4, c);
  CHECK(r.start());
  g::IImage* target = r.gd.create_image(colour(16, 16));
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  CHECK(target && cb);
  if (!target || !cb) return;
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = target;
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  cb->end();
  r.gpu.hang = true;
  const uint64_t before = r.board.time.now_us();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvKeplerGdFailure::GpuFailed && r.gd.lost() && !r.gd.ready());
  CHECK(r.board.time.now_us() - before >= 50'000 && std::string(r.gd.last_message()) == "the fence did not arrive");
  CHECK(r.gd.last_submit_failure() != 0);
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvKeplerGdFailure::NotReady);
  CHECK(r.gd.create_image(colour(4, 4)) == nullptr && !r.gd.suspend());
  std::vector<uint32_t> px(256);
  CHECK(!target->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  r.gpu.hang = false;
  r.gd.shutdown();
  CHECK(r.board.arena.live_heap_allocations() == r.after_device);
}

// A recovered channel (15.7): the device is lost at once instead of waiting out the fence.
void recovered_channel() {
  Rig r;
  CHECK(r.start());
  g::IImage* target = r.gd.create_image(colour(16, 16));
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  CHECK(target && cb);
  if (!target || !cb) return;
  cb->begin();
  g::RenderPassBegin pass;
  pass.color = target;
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  cb->end();
  r.gpu.hang = true;
  NvKeplerRecovery recovery;
  CHECK(r.device.fifo()->recover_channel(r.gd.graphics_channel()->id(), true, &recovery) == NvKeplerStatus::Ok);
  const uint64_t before = r.board.time.now_us();
  CHECK(!r.gd.submit(cb) && r.gd.lost() && r.board.time.now_us() - before < 1000);
  CHECK(std::string(r.gd.last_message()) == "the channel was recovered" || std::string(r.gd.last_message()) == "the submission was refused");
}

// Pipelines and modules the device does not offer are refused, not ignored.
void refusals() {
  Rig r;
  CHECK(r.start());
  Pipeline p = make_pipeline(r.gd);
  CHECK(p.pipeline != nullptr);
  g::ShaderModuleDesc geometry;
  geometry.stage = g::ShaderStage::Geometry;
  geometry.tgsi = kVertex;
  CHECK(r.gd.create_shader_module(geometry) == nullptr);
  g::ShaderModuleDesc broken;
  broken.stage = g::ShaderStage::Vertex;
  broken.tgsi = "VERT\nFOO OUT[0]\nEND\n";
  CHECK(r.gd.create_shader_module(broken) == nullptr);
  g::GraphicsPipelineDesc d;
  d.vertex_shader = p.vs;
  d.fragment_shader = p.fs;
  d.vertex_stride = 32;
  d.attributes[0] = {0, g::VertexFormat::Float4, 0};
  d.attribute_count = 1;
  g::GraphicsPipelineDesc stencil = d;
  stencil.stencil.enable = true;
  CHECK(r.gd.create_graphics_pipeline(stencil) == nullptr);
  g::GraphicsPipelineDesc ms = d;
  ms.multisample = true;
  CHECK(r.gd.create_graphics_pipeline(ms) == nullptr);
  g::GraphicsPipelineDesc swapped = d;
  swapped.vertex_shader = p.fs;
  swapped.fragment_shader = p.vs;
  CHECK(r.gd.create_graphics_pipeline(swapped) == nullptr);
  g::GraphicsPipelineDesc wide = d;
  wide.vertex_stride = 4096;
  CHECK(r.gd.create_graphics_pipeline(wide) == nullptr);
  // A blend state with every non-dual-source factor is offered.
  g::GraphicsPipelineDesc blend = d;
  blend.blend.custom = true;
  blend.blend.enable = true;
  blend.blend.src_color = g::BlendFactor::ConstantColor;
  blend.blend.dst_color = g::BlendFactor::InvDstAlpha;
  g::IPipeline* bp = r.gd.create_graphics_pipeline(blend);
  CHECK(bp != nullptr);
  if (bp) {
    const NvKepler3dBlendTarget& t = static_cast<const NvKeplerGdPipeline*>(bp)->state().blend.target[0];
    CHECK(t.enable && t.color_src == 0xc001 && t.color_dst == 0x4305);
  }
  // Commands the device does not offer.
  g::IImage* target = r.gd.create_image(colour(16, 16));
  g::ICommandBuffer* cb = r.gd.create_command_buffer();
  cb->begin();
  cb->set_primitive_topology(g::PrimitiveTopology::PatchList);
  cb->end();
  CHECK(!r.gd.submit(cb) && r.gd.failure() == NvKeplerGdFailure::Unsupported && r.gd.ready());
  (void)target;
  // Program heap exhaustion: pipelines until the 64 KiB heap is full, then refusal; destroying them gives the space back.
  std::vector<g::IPipeline*> made;
  for (int i = 0; i < 1000; ++i) {
    g::IPipeline* pp = r.gd.create_graphics_pipeline(d);
    if (pp == nullptr) break;
    made.push_back(pp);
  }
  CHECK(made.size() > 4 && made.size() < 1000 && std::string(r.gd.last_message()) == "the program heap is full");
  for (g::IPipeline* pp : made) r.gd.destroy_pipeline(pp);
  CHECK(r.gd.create_graphics_pipeline(d) != nullptr);
}

// Out of VRAM: images until the range is full; destroying one makes room again.
void out_of_vram() {
  NvKeplerGdConfig c = small_config();
  c.vram_bytes = 8 * kMiB;
  Rig r(0xe4, c);
  CHECK(r.start());
  std::vector<g::IImage*> made;
  for (int i = 0; i < 200; ++i) {
    g::IImage* img = r.gd.create_image(colour(256, 256));   // 256 KiB, block-linear
    if (img == nullptr) break;
    made.push_back(img);
  }
  CHECK(made.size() > 4 && made.size() < 200);
  const uint64_t free_bytes = r.gd.vram_free();
  r.gd.destroy_image(made.back());
  CHECK(r.gd.vram_free() > free_bytes && r.gd.create_image(colour(256, 256)) != nullptr);
  // A heap allocation failing at each step of initialize leaves nothing behind.
  for (uint32_t n = 0; n < 40; ++n) {
    NvKeplerGraphicsDevice gd(r.board.arena, r.device, r.board.time, nullptr, small_config());
    r.board.arena.fail_after(n);
    const bool ok = gd.initialize();
    r.board.arena.clear_failures();
    if (ok) break;
    CHECK(!gd.ready());
  }
}

// Without PGRAPH's context firmware there is no 3D device; nor with a range overlapping the tag RAM.
void without_contexts() {
  Rig r(0xe4, small_config(), false);
  CHECK(r.device.start() == NvKeplerStatus::Ok && !r.device.graphics_contexts());
  CHECK(!r.gd.initialize() && std::string(r.gd.status()) == "PGRAPH has no context firmware");
  Rig s;
  CHECK(s.device.start() == NvKeplerStatus::Ok);
  NvKeplerGdConfig c = small_config();
  c.vram_start = s.device.tag_ram() & ~uint64_t{0x1ffff};
  c.vram_bytes = 16 * kMiB;
  NvKeplerGraphicsDevice gd(s.board.arena, s.device, s.board.time, nullptr, c);
  CHECK(!gd.initialize() && std::string(gd.status()) == "no VRAM range for the device");
  // The default range: above the first heap's start, up to the tag RAM.
  NvKeplerGraphicsDevice whole(s.board.arena, s.device, s.board.time);
  s.gpu.gd = &whole;
  const bool whole_ok = whole.initialize();
  if (!whole_ok) printf("  default range: %s (%s)\n", whole.status(), whole.last_message());
  CHECK(whole_ok && whole.vram_end() <= s.device.tag_ram());
  s.gpu.gd = nullptr;
}

// The teardown hook: NvKeplerDevice stopping under a live 3D device drops it first (the owner's hook), so its channels go while the FIFO
// is there.
struct HookOwner {
  UniquePointer<NvKeplerGraphicsDevice> gd;
  int calls = 0;
  static void hook(void* context) {
    HookOwner* self = static_cast<HookOwner*>(context);
    ++self->calls;
    self->gd.reset();
  }
};
void teardown_hook() {
  Rig r;
  CHECK(r.device.start() == NvKeplerStatus::Ok);
  HookOwner owner;
  owner.gd = UniquePointer<NvKeplerGraphicsDevice>::make(r.board.arena, r.board.arena, r.device, r.board.time, nullptr, small_config());
  r.gpu.gd = owner.gd.get();
  CHECK(owner.gd && owner.gd->initialize());
  CHECK(owner.gd && owner.gd->create_image(colour(32, 32)) != nullptr);
  r.device.set_teardown_hook(&HookOwner::hook, &owner);
  r.gpu.gd = nullptr;
  r.device.stop();
  CHECK(owner.calls == 1 && !owner.gd && r.board.arena.live_heap_allocations() == r.heap_before);
}

}  // namespace

int main() {
  bring_up();
  images();
  draw_pass();
  spill();
  present();
  suspend_and_resume();
  hang();
  recovered_channel();
  refusals();
  out_of_vram();
  without_contexts();
  teardown_hook();
  return nvktest::report("NvKeplerGraphicsDeviceTest");
}
