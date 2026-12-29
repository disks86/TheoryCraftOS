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

// Host test of the A8xx 3D device (AdrenoA8xxGraphicsDevice; docs/Hardware/Qualcomm/AdrenoA8xx.md section 11). Each job runs on the GMEM model of
// FakeAdrenoA8xxGmem.hpp (the loads, clears, draws and stores of every bin, the cache placement and bin-size rules, kernel-owned registers), and the
// draw buffer each job calls is decoded with FakeAdrenoA8xxStream.hpp (the registers at every draw). Checked: the format table and the device
// information; resources and their refusals; the pixel round trip of both colour formats with mip levels and their byte order in memory; a cleared
// pass over several bins with depth and stencil (the images in memory pixel by pixel, the GMEM-mode placement, LRZ off); a pass that loads; draws
// (program, raster, blend, viewport, vertex buffers, instancing, constants, textures and their descriptors in GPU memory, lines, points, indexed
// draws); the attachments' formats and swaps; pipeline refusals; every failure of submit(); GPU and host memory running out at every allocation;
// cache maintenance; present; chips without a 3D device; and the queue of a running AdrenoA8xxDevice on the whole-GPU model (its own address
// space, the pagetable switch, a pass run through the rings), with nothing left behind.
//
// The GMEM model does not apply the colour swap on a store (its assumption M2 models the surface's bytes as GMEM holds them): pixel checks after a
// job use R8G8B8A8 images (WZYX, the order GMEM holds), and the B8G8R8A8 swap is checked in RB_MRT_BUF_INFO and the resolve registers.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA8xxDeviceBoard.hpp"
#include "FakeAdrenoA8xxGmem.hpp"
#include "FakeAdrenoA8xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using namespace hardware::adreno_a8xx::reg::gpu;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA8xxDeviceBoard;
using drivertest::FakeA8xxGmemModel;
using drivertest::FakeA8xxStreamModel;
using graphics::Format;
namespace fmt = hardware::adreno_a8xx::hw::a6xx_format;
namespace swp = hardware::adreno_a8xx::hw::a3xx_color_swap;
namespace pm4 = hardware::adreno_a8xx::hw::adreno_pm4_type3_packets;
namespace prim = hardware::adreno_a8xx::hw::pc_di_primtype;
namespace op = hardware::adreno_cs::op;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA830 = 0x44050001, kA810 = 0x44010000, kA850 = 0x44051401;
constexpr uint64_t kMemBase = 0x100000000ull;   // the process space's first address (4 GiB)
constexpr uint64_t kPage = 4096;

uint32_t gmem_of(uint32_t chip) {
  const UserDevice* d = user_device(chip);
  return d ? d->gmem_bytes : 0;
}

// GPU memory inside the GMEM model's system-memory block: first-fit over pages, every live buffer recorded, an allocation that fails on request.
class FakeMemory final : public adreno_gmu::IAdrenoGmuGpuMemory {
 public:
  explicit FakeMemory(FakeA8xxGmemModel& model) : model_(model), used_(model.memory.size() / kPage, false) {}
  bool allocate_read_only(uint64_t bytes, adreno_gmu::GpuBuffer* out) override { return allocate_writable(bytes, false, out); }
  bool allocate_writable(uint64_t bytes, bool privileged, adreno_gmu::GpuBuffer* out) override {
    *out = adreno_gmu::GpuBuffer{};
    if (privileged || bytes == 0 || allocations++ == fail_at) return false;
    const uint64_t pages = (bytes + kPage - 1) / kPage;
    uint64_t run = 0;
    for (uint64_t p = 0; p < used_.size(); ++p) {
      run = used_[p] ? 0 : run + 1;
      if (run == pages) {
        const uint64_t first = p + 1 - pages;
        for (uint64_t k = first; k <= p; ++k) used_[k] = true;
        out->gpu_address = kMemBase + first * kPage;
        out->host = ByteView(model_.memory.data() + first * kPage, pages * kPage);
        out->host.fill(0);
        live[out->gpu_address] = pages * kPage;
        return true;
      }
    }
    return false;
  }
  void release(const adreno_gmu::GpuBuffer& buffer) override {
    auto it = live.find(buffer.gpu_address);
    if (it == live.end()) {
      ++bad_releases;
      return;
    }
    const uint64_t first = (it->first - kMemBase) / kPage;
    for (uint64_t k = 0; k < it->second / kPage; ++k) used_[first + k] = false;
    live.erase(it);
  }
  std::map<uint64_t, uint64_t> live;
  uint64_t allocations = 0, fail_at = ~uint64_t{0};
  uint32_t bad_releases = 0;

 private:
  FakeA8xxGmemModel& model_;
  std::vector<bool> used_;
};

// The queue: one GMEM model for its lifetime (memory, GMEM and the register file persist across jobs, as on the GPU); each job's counters reset.
class FakeQueue final : public IAdrenoA8xxGdQueue {
 public:
  FakeQueue(uint32_t gmem_bytes, uint64_t memory_bytes = 48ull << 20) : model(gmem_bytes, kMemBase, memory_bytes), memory_(model) {}
  adreno_gmu::IAdrenoGmuGpuMemory& memory() override { return memory_; }
  void clean(ConstByteView bytes) override {
    ++cleans;
    clean_bytes += bytes.size();
  }
  void invalidate(ConstByteView bytes) override {
    ++invalidates;
    (void)bytes;
  }
  bool run(uint64_t address, uint32_t dwords) override {
    ++runs;
    if (refuse) return false;
    main = words_at(address, dwords);
    // The draw buffer the pass calls (CP_INDIRECT_BUFFER: address low, high, size).
    draws = FakeA8xxStreamModel();
    model.draw_address = 0;
    for (size_t i = 0; i < main.size();) {
      const adreno_cs::PacketHeader h = adreno_cs::decode_header(adreno_cs::Generation::A8xx, main[i]);
      if (!h.ok() || h.total_dwords() > main.size() - i) break;
      if (h.is_opcode() && h.opcode == op::kCpIndirectBuffer && h.count == 3 && model.draw_address == 0) {
        model.draw_address = main[i + 1] | uint64_t{main[i + 2]} << 32;
        const std::vector<uint32_t> ib = words_at(model.draw_address, main[i + 3] & 0xfffff);
        if (!draws.run(ib.data(), ib.size())) {
          printf("draw buffer: %s\n", draws.error ? draws.error : "?");
          return false;
        }
      }
      i += h.total_dwords();
    }
    main_regs = FakeA8xxStreamModel();
    if (!main_regs.run(main.data(), main.size())) {
      printf("main buffer: %s\n", main_regs.error ? main_regs.error : "?");
      return false;
    }
    model.error = nullptr;
    model.loads = model.clears = model.stores = model.draws_run = 0;
    model.markers.clear();
    DmaArena arena;
    List<uint32_t> stream(arena);
    for (uint32_t w : main)
      if (!stream.push_back(w)) return false;
    if (!model.run(stream) || !model.finish()) {
      printf("model: %s\n", model.error ? model.error : "?");
      return false;
    }
    return true;
  }
  std::vector<uint32_t> words_at(uint64_t address, uint64_t dwords) {
    std::vector<uint32_t> out(dwords);
    if (address < kMemBase || address - kMemBase + dwords * 4 > model.memory.size()) return {};
    memcpy(out.data(), model.at(address), dwords * 4);
    return out;
  }
  uint32_t read32(uint64_t address) { return model.read32(address); }

  FakeA8xxGmemModel model;
  FakeMemory memory_;
  std::vector<uint32_t> main;
  FakeA8xxStreamModel draws, main_regs;
  uint32_t runs = 0, cleans = 0, invalidates = 0;
  uint64_t clean_bytes = 0;
  bool refuse = false;
};

class FakeDisplay final : public hardware::IGraphicsProcessingUnit {
 public:
  const char* name() const override { return "test display"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 0; }
  bool mode_info(uint32_t, DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
  uint32_t width() const override { return w; }
  uint32_t height() const override { return h; }
  void put_pixel(uint32_t, uint32_t, uint32_t) override {}
  void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void clear(uint32_t) override {}
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
  void blit(uint32_t, uint32_t, uint32_t bw, uint32_t bh, const uint32_t* pixels, uint32_t stride) override {
    w = bw;
    h = bh;
    first = pixels[0];
    last = pixels[uint64_t{bh - 1} * stride + bw - 1];
  }
  void present() override { ++presents; }
  uint32_t w = 0, h = 0, first = 0, last = 0, presents = 0;
};

const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0]\n"
    "  0: ADD TEMP[0], IN[0], CONST[1]\n  1: MOV OUT[0], TEMP[0]\n  2: MOV OUT[1], IN[1]\n  3: END\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";
const char* kTextured = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
                        "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n  1: MUL OUT[0], TEMP[0], IN[0]\n  2: END\n";
const char* kAllTargets = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
const char* kKill = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: KILL_IF IN[0].xxxx\n  1: MOV OUT[0], IN[0]\n  2: END\n";

graphics::IShaderModule* module(AdrenoA8xxGraphicsDevice& d, graphics::ShaderStage stage, const char* text) {
  graphics::ShaderModuleDesc m;
  m.stage = stage;
  m.tgsi = text;
  graphics::IShaderModule* out = d.create_shader_module(m);
  if (!out) printf("shader: %s\n", d.last_shader_message());
  return out;
}

graphics::GraphicsPipelineDesc pipeline_desc(graphics::IShaderModule* vs, graphics::IShaderModule* fs) {
  graphics::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 32;
  p.attribute_count = 2;
  p.attributes[0] = {0, graphics::VertexFormat::Float4, 0};
  p.attributes[1] = {1, graphics::VertexFormat::Float4, 16};
  p.varying_count = 1;
  p.cull_mode = graphics::CullMode::None;
  return p;
}

graphics::IImage* image(AdrenoA8xxGraphicsDevice& d, uint32_t w, uint32_t h, Format f, uint32_t usage, uint32_t levels = 1, bool stencil = false) {
  graphics::ImageDesc desc;
  desc.extent = {w, h};
  desc.format = f;
  desc.usage = usage;
  desc.mip_levels = levels;
  desc.stencil = stencil;
  return d.create_image(desc);
}

graphics::RenderPassBegin clear_pass(graphics::IImage* color, float r, float g, float b, float a) {
  graphics::RenderPassBegin pass;
  pass.color = color;
  pass.clear_color = true;
  pass.clear_color_value = {r, g, b, a};
  return pass;
}

struct DrawSetup {
  graphics::IShaderModule* vs = nullptr;
  graphics::IShaderModule* fs = nullptr;
  graphics::IShaderModule* tex = nullptr;
  graphics::IBuffer* vertices = nullptr;
  graphics::IBuffer* indices = nullptr;
};
DrawSetup setup(AdrenoA8xxGraphicsDevice& d) {
  DrawSetup s;
  s.vs = module(d, graphics::ShaderStage::Vertex, kVertex);
  s.fs = module(d, graphics::ShaderStage::Fragment, kFragment);
  s.tex = module(d, graphics::ShaderStage::Fragment, kTextured);
  s.vertices = d.create_buffer(256, graphics::kBufferVertex);
  s.indices = d.create_buffer(64, graphics::kBufferIndex);
  return s;
}

uint32_t draw_reg(const FakeA8xxStreamModel::Draw& dr, uint32_t r) {
  auto it = dr.regs.find(r);
  return it == dr.regs.end() ? 0u : it->second;
}

void test_format_table_and_info() {
  const GdFormat* bgra = gd_format(Format::B8G8R8A8Unorm);
  const GdFormat* rgba = gd_format(Format::R8G8B8A8Unorm);
  const GdFormat* depth = gd_format(Format::D32Float);
  CHECK(bgra && bgra->fmt6 == fmt::kFmt6_8_8_8_8Unorm && bgra->swap == swp::kWxyz && bgra->cpp == 4 && bgra->color && !bgra->depth);
  CHECK(rgba && rgba->fmt6 == fmt::kFmt6_8_8_8_8Unorm && rgba->swap == swp::kWzyx && rgba->color);
  CHECK(depth && depth->fmt6 == fmt::kFmt6_32Float && depth->depth && !depth->color);
  CHECK(!gd_format(Format::R16G16B16A16Float) && !gd_format(Format::B8G8R8A8Srgb));

  DmaArena arena;
  FakeQueue queue(gmem_of(kA830));
  {
    AdrenoA8xxGraphicsDevice d(arena, kA830, gmem_of(kA830), queue);
    CHECK(!d.create_buffer(16, graphics::kBufferVertex));   // not initialised
    CHECK(!d.create_command_buffer());
    CHECK(d.initialize());
    CHECK(d.initialize());
    const graphics::DeviceInfo info = d.info();
    CHECK(strcmp(info.name, "Qualcomm Adreno 8xx") == 0);
    CHECK(info.kind == graphics::DeviceKind::Gpu && info.accelerated);
    CHECK_EQ(info.features, graphics::kFeatureLines | graphics::kFeatureBlendState | graphics::kFeatureInstancing | graphics::kFeatureMultipleTargets |
                                graphics::kFeatureIndependentBlend);
    CHECK((info.features & graphics::kFeatureCompute) == 0);
    CHECK(info.blend_constant && info.limits.stencil);
    CHECK_EQ(info.limits.color_targets, 8);
    CHECK_EQ(info.limits.vertex_buffers, 8);
    CHECK_EQ(info.limits.texture_units, 16);
    CHECK_EQ(info.max_push_constant_bytes, kGdPushConstantBytes);
    CHECK_EQ(d.max_image_dimension(), 16384);
    // The GMEM-mode cache placement of the A830 leaves its bins the space below the depth cache.
    GmemCacheLayout expected;
    CHECK(gmem_cache_layout(*user_device(kA830), gmem_of(kA830), true, &expected) == LayoutStatus::Ok);
    CHECK_EQ(d.caches().free_bytes, expected.free_bytes);
    CHECK(d.caches().free_bytes > 0 && d.caches().free_bytes < gmem_of(kA830));

    // Buffers.
    graphics::IBuffer* b = d.create_buffer(100, graphics::kBufferVertex | graphics::kBufferIndex);
    CHECK(b && b->size() == 100 && b->map().size() == 100);
    CHECK(d.gpu_address(b) >= kMemBase && d.gpu_address(b) % kPage == 0);
    const uint32_t cleans = queue.cleans;
    if (b) b->unmap();   // the CPU's writes go to memory
    CHECK_EQ(queue.cleans, cleans + 1);
    CHECK(!d.create_buffer(0, graphics::kBufferVertex));
    CHECK(!d.create_buffer(16, graphics::kBufferStorage));
    d.destroy_buffer(b);
    d.destroy_buffer(nullptr);

    // Images and their refusals.
    CHECK(!image(d, 0, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment));
    CHECK(!image(d, 16385, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment));
    CHECK(!image(d, 4, 4, Format::R16G16B16A16Float, graphics::kImageColorAttachment));
    CHECK(!image(d, 4, 4, Format::B8G8R8A8Srgb, graphics::kImageColorAttachment));
    CHECK(!image(d, 4, 4, Format::D32Float, graphics::kImageDepthAttachment | graphics::kImageSampled));
    CHECK(!image(d, 4, 4, Format::D32Float, graphics::kImageDepthAttachment, 2));
    CHECK(!image(d, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment, 4));   // 4 x 4 has 3 levels
    CHECK(!image(d, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImageStorage));
    CHECK(!image(d, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImageDepthAttachment));
    CHECK(!image(d, 4, 4, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment, 1, true));
    // A rendered mip-mapped image whose height is not a multiple of 4: the store's rows would reach level 1.
    CHECK(!image(d, 16, 6, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment, 2));
    CHECK(image(d, 16, 6, Format::B8G8R8A8Unorm, graphics::kImageSampled, 2));
    CHECK(image(d, 16, 8, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment, 2));
    graphics::ImageDesc ms;
    ms.extent = {4, 4};
    ms.format = Format::B8G8R8A8Unorm;
    ms.samples = 4;
    CHECK(!d.create_image(ms));
    graphics::IImage* depth_image = image(d, 64, 64, Format::D32Float, graphics::kImageDepthAttachment, 1, true);
    CHECK(depth_image && d.stencil_address(depth_image) != 0);
    if (depth_image) {
      CHECK(d.layout(depth_image)->tile_mode == hw::a6xx_tile_mode::kTile6_3);
      uint32_t px[16];
      CHECK(!depth_image->read_pixels(ArrayView<uint32_t>(px, 16)));
      CHECK(!depth_image->write_pixels(ArrayView<const uint32_t>(px, 16)));
    }
    d.destroy_image(depth_image);
    // A colour image whose height is not a multiple of 4 gets the rows the store writes.
    graphics::IImage* odd = image(d, 64, 6, Format::R8G8B8A8Unorm, graphics::kImageColorAttachment);
    CHECK(odd != nullptr);
    if (odd) {
      const SurfaceLayout* l = d.layout(odd);
      CHECK(l->tile_mode == hw::a6xx_tile_mode::kTile6Linear && l->level[0].rows == 6);
      CHECK(queue.memory_.live.at(d.gpu_address(odd)) >= uint64_t{l->level[0].pitch} * 8);
    }

    // Shader modules.
    CHECK(module(d, graphics::ShaderStage::Vertex, kVertex));
    graphics::ShaderModuleDesc m;
    m.stage = graphics::ShaderStage::Compute;
    m.tgsi = "COMP\nEND\n";
    CHECK(!d.create_shader_module(m));
    m.stage = graphics::ShaderStage::Fragment;
    m.tgsi = kFragment;
    m.sampler_constants = true;
    CHECK(!d.create_shader_module(m));
    m.sampler_constants = false;
    m.tgsi_gl = true;
    CHECK(!d.create_shader_module(m));
    m.tgsi_gl = false;
    m.tgsi = "FRAG\nNOT TGSI\n";
    CHECK(!d.create_shader_module(m));
    CHECK(strlen(d.last_shader_message()) > 0);
    m.tgsi = nullptr;
    CHECK(!d.create_shader_module(m));
    CHECK(d.create_command_buffer() != nullptr);
  }
  // Everything given back.
  CHECK(queue.memory_.live.empty());
  CHECK_EQ(queue.memory_.bad_releases, 0);
  CHECK_EQ(arena.live_heap_allocations(), 0);
}

void test_no_3d_device() {
  DmaArena arena;
  // The A850 and A845 have no Mesa device entry (no GMEM facts) and no Ir3 entry; a zero GMEM is refused.
  for (uint32_t id : {kA850, 0x44041400u}) {
    FakeQueue queue(1u << 20);
    AdrenoA8xxGraphicsDevice d(arena, id, 1u << 20, queue);
    CHECK(!d.initialize() && !d.ready());
    CHECK(!d.create_buffer(16, graphics::kBufferVertex));
  }
  FakeQueue queue(gmem_of(kA830));
  AdrenoA8xxGraphicsDevice zero(arena, kA830, 0, queue);
  CHECK(!zero.initialize());
  // A GMEM too small for the caches.
  AdrenoA8xxGraphicsDevice small(arena, kA830, 64 * 1024, queue);
  CHECK(!small.initialize());
  CHECK(queue.memory_.live.empty());
}

void test_pixels() {
  DmaArena arena;
  FakeQueue queue(gmem_of(kA830));
  AdrenoA8xxGraphicsDevice d(arena, kA830, gmem_of(kA830), queue);
  CHECK(d.initialize());
  for (Format f : {Format::B8G8R8A8Unorm, Format::R8G8B8A8Unorm}) {
    graphics::IImage* img = image(d, 40, 20, f, graphics::kImageSampled, 3);
    CHECK(img != nullptr);
    if (!img) continue;
    const SurfaceLayout* l = d.layout(img);
    CHECK(l && l->tile_mode == hw::a6xx_tile_mode::kTile6Linear && l->levels == 3);
    for (uint32_t level = 0; level < 3; ++level) {
      const uint32_t w = 40 >> level, h = 20 >> level;
      std::vector<uint32_t> in(w * h), out(w * h);
      for (uint32_t i = 0; i < w * h; ++i) in[i] = 0x80000000u | (i * 2654435761u) >> 8;
      const uint32_t cleans = queue.cleans, invalidates = queue.invalidates;
      CHECK(img->write_mip_pixels(level, ArrayView<const uint32_t>(in.data(), in.size())));
      CHECK(img->read_mip_pixels(level, ArrayView<uint32_t>(out.data(), out.size())));
      CHECK(queue.cleans == cleans + 1 && queue.invalidates == invalidates + 1);
      CHECK(in == out);
      // The level's pixel (1, 1) at its linear place.
      const uint64_t at = d.gpu_address(img) + l->level[level].offset + l->level[level].pitch + 4;
      const uint32_t raw = queue.read32(at);
      CHECK_EQ(f == Format::B8G8R8A8Unorm ? raw : ((raw & 0xff00ff00u) | (raw >> 16 & 0xff) | (raw & 0xff) << 16), in[w + 1]);
    }
    // B8G8R8A8 keeps B, G, R, A in memory, R8G8B8A8 R, G, B, A.
    std::vector<uint32_t> full(40 * 20, 0xff102030u);
    CHECK(img->write_pixels(ArrayView<const uint32_t>(full.data(), full.size())));
    const uint8_t* raw = queue.model.at(d.gpu_address(img));
    if (f == Format::B8G8R8A8Unorm) CHECK(raw[0] == 0x30 && raw[1] == 0x20 && raw[2] == 0x10 && raw[3] == 0xff);
    else CHECK(raw[0] == 0x10 && raw[1] == 0x20 && raw[2] == 0x30 && raw[3] == 0xff);
    CHECK(!img->write_pixels(ArrayView<const uint32_t>(full.data(), 10)));
    uint32_t small[4];
    CHECK(!img->read_pixels(ArrayView<uint32_t>(small, 4)));
    CHECK(!img->write_mip_pixels(3, ArrayView<const uint32_t>(full.data(), 1)));
    CHECK(!img->read_mip_pixels(3, ArrayView<uint32_t>(small, 4)));
    d.destroy_image(img);
  }
}

// A cleared pass over several bins with a depth image and its stencil plane; then a pass that loads what the first stored.
void test_clear_and_load() {
  for (uint32_t chip : {kA830, kA810}) {
    DmaArena arena;
    FakeQueue queue(gmem_of(chip), 64ull << 20);
    AdrenoA8xxGraphicsDevice d(arena, chip, gmem_of(chip), queue);
    CHECK(d.initialize());
    const uint32_t w = 1990, h = 1102;   // not a multiple of the bin size
    graphics::IImage* color = image(d, w, h, Format::R8G8B8A8Unorm, graphics::kImageColorAttachment | graphics::kImagePresent);
    graphics::IImage* depth = image(d, w, h, Format::D32Float, graphics::kImageDepthAttachment, 1, true);
    CHECK(color && depth);
    if (!color || !depth) continue;
    graphics::ICommandBuffer* cb = d.create_command_buffer();
    cb->begin();
    graphics::RenderPassBegin pass = clear_pass(color, 1.0f, 0.5f, 0.0f, 1.0f);
    pass.depth = depth;
    pass.clear_depth_value = 0.25f;
    pass.clear_stencil_value = 0x5a;
    cb->begin_render_pass(pass);
    cb->end_render_pass();
    CHECK(cb->end());
    CHECK(d.submit(cb));
    CHECK(d.failure() == GdFailure::None);
    CHECK_EQ(d.jobs_run(), 1);
    const uint32_t bins = d.last_bins().bins();
    CHECK(bins > 1);
    CHECK_EQ(queue.model.clears, 3 * bins);   // colour, depth, stencil in every bin
    CHECK_EQ(queue.model.stores, 3 * bins);
    CHECK_EQ(queue.model.loads, 0);
    CHECK_EQ(queue.model.draws_run, 0);
    // The colour (1, 0.5, 0, 1) as R, G, B, A bytes: 0xff 0x80 0x00 0xff; the depth 0.25; the stencil 0x5a.
    std::vector<uint32_t> px(uint64_t{w} * h);
    CHECK(color->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
    uint32_t wrong = 0;
    for (uint32_t v : px) wrong += v != 0xffff8000u;
    CHECK_EQ(wrong, 0);
    const SurfaceLayout* dl = d.layout(depth);
    wrong = 0;
    for (uint32_t y = 0; y < h; y += 7)
      for (uint32_t x = 0; x < w; x += 5) wrong += queue.read32(d.gpu_address(depth) + uint64_t{y} * dl->level[0].pitch + x * 4u) != 0x3e800000u;
    CHECK_EQ(wrong, 0);
    CHECK_EQ(*queue.model.at(d.stencil_address(depth) + 3 * 2048 + 999), 0x5a);   // (999, 3): the S8 plane's pitch is 2048 bytes (128-byte aligned)
    // The main buffer: LRZ off, the attachments' formats and swaps, the GMEM-mode placement.
    CHECK(queue.main_regs.has(kGrasLrzCntl) && queue.main_regs.reg(kGrasLrzCntl) == 0);
    CHECK(queue.main_regs.has(kRbLrzCntl) && queue.main_regs.reg(kRbLrzCntl) == 0);
    CHECK_EQ(kRbMrtBufInfo_ColorFormat.take(queue.main_regs.reg(kRbMrtBufInfo.at(0))), fmt::kFmt6_8_8_8_8Unorm);
    uint32_t ccu = 0;
    CHECK(rb_ccu_cache_cntl(d.caches(), &ccu));
    CHECK_EQ(queue.main_regs.reg(kRbCcuCacheCntl), ccu);
    // No draws: no draw buffer.
    CHECK_EQ(queue.model.draw_address, 0);

    // The second pass loads: what the first stored survives the round trip through GMEM.
    std::vector<uint32_t> pattern(uint64_t{w} * h);
    for (uint32_t i = 0; i < pattern.size(); ++i) pattern[i] = 0xff000000u | i * 2654435761u >> 8;
    CHECK(color->write_pixels(ArrayView<const uint32_t>(pattern.data(), pattern.size())));
    cb->begin();
    graphics::RenderPassBegin load;
    load.color = color;
    load.clear_color = false;
    cb->begin_render_pass(load);
    cb->end_render_pass();
    CHECK(cb->end());
    CHECK(d.submit(cb));
    CHECK_EQ(queue.model.loads, d.last_bins().bins());
    CHECK_EQ(queue.model.clears, 0);
    CHECK(color->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
    CHECK(px == pattern);
    // Present: the image's pixels to the display.
    FakeDisplay display;
    CHECK(!d.present(color));   // no display yet
    d.set_display(&display);
    CHECK(d.present(color));
    CHECK(display.w == w && display.h == h && display.presents == 1);
    CHECK_EQ(display.first, pattern[0]);
    CHECK_EQ(display.last, pattern.back());
    CHECK(!d.present(depth));
    graphics::IImage* hidden = image(d, 16, 16, Format::R8G8B8A8Unorm, graphics::kImageColorAttachment);
    CHECK(!d.present(hidden));
    CHECK(!d.present(nullptr));
  }
}

void test_draws() {
  DmaArena arena;
  FakeQueue queue(gmem_of(kA830));
  AdrenoA8xxGraphicsDevice d(arena, kA830, gmem_of(kA830), queue);
  CHECK(d.initialize());
  DrawSetup s = setup(d);
  CHECK(s.vs && s.fs && s.tex && s.vertices && s.indices);
  graphics::IImage* color = image(d, 256, 128, Format::R8G8B8A8Unorm, graphics::kImageColorAttachment);
  graphics::IImage* color2 = image(d, 256, 128, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
  graphics::IImage* depth = image(d, 256, 128, Format::D32Float, graphics::kImageDepthAttachment, 1, true);
  graphics::IImage* texture = image(d, 64, 64, Format::B8G8R8A8Unorm, graphics::kImageSampled, 7);
  CHECK(color && color2 && depth && texture);

  // Pipeline 1: textured, depth LESS, stencil, back culling, alpha blending, a per-instance attribute with step rate 2.
  graphics::GraphicsPipelineDesc pd = pipeline_desc(s.vs, s.tex);
  pd.texture_count = 1;
  pd.depth_test = true;
  pd.depth_write = true;
  pd.depth_compare = graphics::CompareOp::Less;
  pd.cull_mode = graphics::CullMode::Back;
  pd.front_face = graphics::FrontFace::Clockwise;
  pd.stencil.enable = true;
  pd.stencil.compare = graphics::CompareOp::Equal;
  pd.stencil.pass_op = graphics::StencilOp::IncrementWrap;
  pd.stencil.reference = 7;
  pd.alpha_blend = true;
  pd.attributes[1].per_instance = true;
  pd.attributes[1].step_rate = 2;
  pd.attributes[1].slot = 1;
  pd.attributes[1].offset = 0;
  pd.slot_strides[1] = 16;
  graphics::IPipeline* textured = d.create_graphics_pipeline(pd);
  CHECK(textured != nullptr);
  // Pipeline 2: two targets, independent blending with the constant factors.
  graphics::IShaderModule* all = module(d, graphics::ShaderStage::Fragment, kAllTargets);
  graphics::GraphicsPipelineDesc pd2 = pipeline_desc(s.vs, all);
  pd2.color_target_count = 2;
  pd2.independent_blend = true;
  pd2.blend.custom = true;
  pd2.blend.enable = true;
  pd2.blend.src_color = graphics::BlendFactor::ConstantColor;
  pd2.blend.dst_color = graphics::BlendFactor::Zero;
  pd2.blend.constant[0] = 0.5f;
  pd2.target_blend[0].custom = true;
  pd2.target_blend[0].enable = true;
  pd2.target_blend[0].color_op = graphics::BlendOp::Max;
  pd2.target_blend[0].write_mask = 0x3;
  graphics::IPipeline* two = d.create_graphics_pipeline(pd2);
  CHECK(two != nullptr);
  // Pipeline 3: a fragment shader that discards (late Z).
  graphics::GraphicsPipelineDesc pd3 = pipeline_desc(s.vs, module(d, graphics::ShaderStage::Fragment, kKill));
  pd3.depth_test = true;
  graphics::IPipeline* kill = d.create_graphics_pipeline(pd3);
  CHECK(kill != nullptr);

  graphics::ICommandBuffer* cb = d.create_command_buffer();
  cb->begin();
  graphics::SamplerDesc sampler;
  sampler.filter = graphics::Filter::Linear;
  sampler.mip_filter = graphics::MipFilter::Linear;
  sampler.address_u = graphics::AddressMode::ClampToEdge;
  sampler.address_v = graphics::AddressMode::MirrorRepeat;
  sampler.max_lod = 3.5f;
  sampler.lod_bias = -1.0f;
  cb->bind_texture(0, texture, sampler);
  graphics::RenderPassBegin pass = clear_pass(color, 0, 0, 0, 1);
  pass.extra_colors[0] = color2;
  pass.depth = depth;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(textured);
  cb->bind_vertex_buffer_slot(0, s.vertices, 0);
  cb->bind_vertex_buffer_slot(1, s.vertices, 64);
  const float constants[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  cb->push_constants(constants, sizeof(constants));
  cb->set_viewport({0, 0, 256, 128, 0, 1});
  cb->draw(3, 0, 4, 1);
  cb->bind_pipeline(two);
  cb->set_primitive_topology(graphics::PrimitiveTopology::LineList);
  cb->set_scissor({10, 20, 30, 40});
  cb->bind_index_buffer(s.indices, graphics::IndexType::Uint32, 8);
  cb->draw_indexed(4, 2, -1, 1, 0);
  cb->set_primitive_topology(graphics::PrimitiveTopology::PointList);
  cb->draw(5, 1);
  cb->set_primitive_topology(graphics::PrimitiveTopology::TriangleList);
  cb->bind_pipeline(kill);
  cb->set_viewport({0, 0, 256, 128, 1, 0});   // max below min
  cb->draw(0);                                 // a draw of nothing
  cb->draw(6);
  cb->end_render_pass();
  CHECK(cb->end());
  CHECK(d.submit(cb));
  if (d.failure() != GdFailure::None) printf("failure %s at line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
  const uint32_t bins = d.last_bins().bins();
  CHECK_EQ(queue.model.draws_run, bins);   // the draw buffer in every bin
  const FakeA8xxStreamModel& m = queue.draws;
  CHECK_EQ(m.draws.size(), 4);
  if (m.draws.size() < 4) return;
  const auto& a = m.draws[0];
  // Draw 1: triangles, 4 instances from 1, two buffers, the second per instance with step rate 2.
  CHECK_EQ(a.payload[0] & 0x3f, prim::kDiPtTrilist);
  CHECK_EQ(a.payload[1], 4);
  CHECK_EQ(a.payload[2], 3);
  CHECK_EQ(draw_reg(a, kVfdInstanceStartOffset), 1);
  CHECK_EQ(draw_reg(a, kVfdVertexBufferBase.at(0)) | uint64_t{draw_reg(a, kVfdVertexBufferBase.at(0) + 1)} << 32, d.gpu_address(s.vertices));
  CHECK_EQ(draw_reg(a, kVfdVertexBufferStride.at(0)), 32);
  CHECK_EQ(draw_reg(a, kVfdVertexBufferSize.at(0)), 256);
  CHECK_EQ(draw_reg(a, kVfdVertexBufferBase.at(1)) | uint64_t{draw_reg(a, kVfdVertexBufferBase.at(1) + 1)} << 32, d.gpu_address(s.vertices) + 64);
  CHECK_EQ(draw_reg(a, kVfdVertexBufferStride.at(1)), 16);
  CHECK_EQ(draw_reg(a, kVfdVertexBufferSize.at(1)), 256 - 64);
  const uint32_t fetch1 = draw_reg(a, kVfdFetchInstrInstr.at(1));
  CHECK_EQ(kVfdFetchInstrInstr_Instanced.take(fetch1), 1);
  CHECK_EQ(kVfdFetchInstrInstr_Idx.take(fetch1), 1);
  CHECK_EQ(kVfdFetchInstrInstr_Format.take(fetch1), fmt::kFmt6_32_32_32_32Float);
  CHECK_EQ(draw_reg(a, kVfdFetchInstrStepRate.at(1)), 2);
  // Raster and depth/stencil (the pass has the S8 plane).
  CHECK_EQ(kGrasSuCntl_CullBack.take(draw_reg(a, kGrasSuCntl)), 1);
  CHECK_EQ(kGrasSuCntl_FrontCw.take(draw_reg(a, kGrasSuCntl)), 1);
  CHECK_EQ(kRbDepthCntl_Zfunc.take(draw_reg(a, kRbDepthCntl)), hw::adreno_compare_func::kFuncLess);
  CHECK_EQ(kRbDepthCntl_ZTestEnable.take(draw_reg(a, kRbDepthCntl)), 1);
  CHECK_EQ(kRbDepthCntl_ZWriteEnable.take(draw_reg(a, kRbDepthCntl)), 1);
  CHECK_EQ(kRbStencilCntl_Func.take(draw_reg(a, kRbStencilCntl)), hw::adreno_compare_func::kFuncEqual);
  CHECK_EQ(kRbStencilCntl_Zpass.take(draw_reg(a, kRbStencilCntl)), hw::adreno_stencil_op::kStencilIncrWrap);
  CHECK_EQ(kRbStencilRefCntl_Ref.take(draw_reg(a, kRbStencilRefCntl)), 7);
  // Alpha blending on target 0.
  CHECK_EQ(kRbMrtBlendControl_RgbSrcFactor.take(draw_reg(a, kRbMrtBlendControl.at(0))), hw::adreno_rb_blend_factor::kFactorSrcAlpha);
  CHECK_EQ(kRbMrtControl_ColorBlendEn.take(draw_reg(a, kRbMrtControl.at(0))), 1);
  // The viewport: scale (128, 64, 1), offset (128, 64, 0).
  CHECK_EQ(draw_reg(a, kGrasClViewportXoffset.at(0)), 0x43000000);
  CHECK_EQ(draw_reg(a, kGrasClViewportXoffset.at(0) + 1), 0x43000000);
  CHECK_EQ(draw_reg(a, kGrasClViewportXoffset.at(0) + 3), 0x42800000);
  CHECK_EQ(draw_reg(a, kGrasClViewportXoffset.at(0) + 5), 0x3f800000);
  CHECK_EQ(draw_reg(a, kGrasClViewportZclampMax.at(0)), 0x3f800000);
  CHECK_EQ(draw_reg(a, kGrasScViewportScissorBr.at(0)), 255u | 127u << 16);
  CHECK_EQ(draw_reg(a, kGrasScScreenScissorBr.at(0)), 255u | 127u << 16);
  // The texture: its descriptor in GPU memory names the image's address, format, swap, pitch and levels; the sampler the filters and wraps.
  CHECK_EQ(draw_reg(a, kSpPsTsize), 1);
  const uint64_t tex_base = draw_reg(a, kSpPsTexmemobjBase) | uint64_t{draw_reg(a, kSpPsTexmemobjBase + 1)} << 32;
  const std::vector<uint32_t> td = queue.words_at(tex_base, desc::memobj::kDwords);
  CHECK(td.size() == desc::memobj::kDwords);
  if (td.size() == desc::memobj::kDwords) {
    const ArrayView<const uint32_t> v(td.data(), td.size());
    CHECK_EQ(get_field(v, desc::memobj::kFmt), fmt::kFmt6_8_8_8_8Unorm);
    CHECK_EQ(get_field(v, desc::memobj::kSwap), swp::kWxyz);
    CHECK_EQ(get_field(v, desc::memobj::kMiplvls), 6);
    CHECK_EQ(get_field(v, desc::memobj::kWidth), 64);
    CHECK_EQ(get_field(v, desc::memobj::kBaseLo) | get_field(v, desc::memobj::kBaseHi) << 32, d.gpu_address(texture));
    CHECK_EQ(get_field(v, desc::memobj::kType), hw::a6xx_tex_type::kA6xxTex2d);
  }
  const uint64_t samp_base = draw_reg(a, kSpPsSamplerBase) | uint64_t{draw_reg(a, kSpPsSamplerBase + 1)} << 32;
  const std::vector<uint32_t> sd = queue.words_at(samp_base, desc::samp::kDwords);
  CHECK(sd.size() == desc::samp::kDwords);
  if (sd.size() == desc::samp::kDwords) {
    const ArrayView<const uint32_t> v(sd.data(), sd.size());
    CHECK_EQ(get_field(v, desc::samp::kMipfilterLinearNear), 1);
    CHECK_EQ(get_field(v, desc::samp::kMipmapingDis), 0);
    CHECK_EQ(get_field(v, desc::samp::kXyMin), hw::a6xx_tex_filter::kA6xxTexLinear);
    CHECK_EQ(get_field(v, desc::samp::kWrapS), hw::a6xx_tex_clamp::kA6xxTexClampToEdge);
    CHECK_EQ(get_field(v, desc::samp::kWrapT), hw::a6xx_tex_clamp::kA6xxTexMirrorRepeat);
    CHECK_EQ(get_field(v, desc::samp::kMaxLod), 3 * 256 + 128);
    CHECK_EQ(get_field(v, desc::samp::kLodBias), 0x1fff & static_cast<uint32_t>(-256));
  }
  // The constants reached both stages (direct CP_LOAD_STATE6_GEOM and _FRAG loads carry 1.0, 2.0, ...).
  bool geom = false, frag = false;
  for (const auto& o : m.ops) {
    const bool carries = o.payload.size() >= 5 && o.payload[3] == 0x3f800000u && o.payload[4] == 0x40000000u;
    geom |= carries && o.opcode == pm4::kCpLoadState6Geom;
    frag |= carries && o.opcode == pm4::kCpLoadState6Frag;
  }
  CHECK(geom);
  (void)frag;   // (the fragment shader of pipeline 1 reads no constant: its constlen may be 0)
  // Draw 2: lines, indexed 32-bit from offset 8 + 2 * 4, base vertex -1; two targets with independent blending and the constant.
  const auto& b = m.draws[1];
  CHECK_EQ(b.payload[0] & 0x3f, prim::kDiPtLinelist);
  CHECK_EQ(b.payload.size(), 7);
  CHECK_EQ(b.payload[4] | uint64_t{b.payload[5]} << 32, d.gpu_address(s.indices) + 16);
  CHECK_EQ(b.payload[6], (64 - 16) / 4);
  CHECK_EQ(draw_reg(b, kVfdIndexOffset), 0xffffffffu);
  CHECK_EQ(kRbMrtBlendControl_RgbSrcFactor.take(draw_reg(b, kRbMrtBlendControl.at(0))), hw::adreno_rb_blend_factor::kFactorConstantColor);
  CHECK_EQ(kRbMrtControl_ComponentEnable.take(draw_reg(b, kRbMrtControl.at(1))), 0x3);
  CHECK_EQ(kRbBlendCntl_IndependentBlend.take(draw_reg(b, kRbBlendCntl)), 1);
  CHECK_EQ(draw_reg(b, kRbBlendConstantRedFp32), 0x3f000000);
  CHECK_EQ(draw_reg(b, kGrasScScreenScissorTl.at(0)), 10u | 20u << 16);
  CHECK_EQ(draw_reg(b, kGrasScScreenScissorBr.at(0)), 39u | 59u << 16);
  // Draw 3: points. Draw 4: the discarding shader with late Z, the Z clamp ordered although the viewport gives max < min.
  CHECK_EQ(m.draws[2].payload[0] & 0x3f, prim::kDiPtPointlist);
  const auto& k = m.draws[3];
  CHECK_EQ(k.payload[2], 6);
  CHECK_EQ(draw_reg(k, kGrasClViewportZclampMax.at(0)), 0x3f800000);
  CHECK_EQ(draw_reg(k, kGrasClViewportZclampMax.at(0) - 1), 0);
  CHECK_EQ(draw_reg(k, kGrasClViewportXoffset.at(0) + 5), 0xbf800000);   // Z scale max - min = -1
  CHECK(draw_reg(k, kRbDepthPlaneCntl) != draw_reg(a, kRbDepthPlaneCntl));   // late Z against early Z
  // Both colour targets with their formats and swaps (B8G8R8A8: WXYZ), the depth and stencil planes, every target stored in every bin.
  CHECK_EQ(kRbMrtBufInfo_ColorFormat.take(queue.main_regs.reg(kRbMrtBufInfo.at(1))), fmt::kFmt6_8_8_8_8Unorm);
  CHECK_EQ(kRbMrtBufInfo_ColorSwap.take(queue.main_regs.reg(kRbMrtBufInfo.at(1))), swp::kWxyz);
  CHECK_EQ(kRbMrtBufInfo_ColorSwap.take(queue.main_regs.reg(kRbMrtBufInfo.at(0))), swp::kWzyx);
  CHECK_EQ(queue.model.stores, 4 * bins);
  // The draw and descriptor buffers were written back for the GPU, and released with the job.
  CHECK(queue.cleans > 0);
  const size_t live = queue.memory_.live.size();
  CHECK(d.submit(cb));
  CHECK_EQ(queue.memory_.live.size(), live);
  CHECK_EQ(queue.memory_.bad_releases, 0);
}

// The draw the GMEM model carries out lands in the image (R8G8B8A8: the order GMEM holds), with the clear around it.
uint32_t model_color(uint32_t x, uint32_t y) { return 0xff000000u | x << 12 | y; }
void test_draw_pixels() {
  DmaArena arena;
  FakeQueue queue(gmem_of(kA810));
  AdrenoA8xxGraphicsDevice d(arena, kA810, gmem_of(kA810), queue);
  CHECK(d.initialize());
  DrawSetup s = setup(d);
  graphics::IImage* color = image(d, 500, 300, Format::R8G8B8A8Unorm, graphics::kImageColorAttachment);
  graphics::IPipeline* p = d.create_graphics_pipeline(pipeline_desc(s.vs, s.fs));
  CHECK(color && p);
  queue.model.draw_rect = {20, 10, 480, 290};
  queue.model.draw_color = model_color;
  graphics::ICommandBuffer* cb = d.create_command_buffer();
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 1, 1));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  CHECK(d.submit(cb));
  CHECK(d.last_bins().bins() > 1);
  CHECK_EQ(queue.model.draws_run, d.last_bins().bins());
  std::vector<uint32_t> px(500 * 300);
  CHECK(color->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  uint32_t wrong = 0;
  for (uint32_t y = 0; y < 300; ++y) {
    for (uint32_t x = 0; x < 500; ++x) {
      const bool in = x >= 20 && x <= 480 && y >= 10 && y <= 290;
      const uint32_t memory_order = in ? model_color(x, y) : 0xffff0000u;   // the clear (0, 0, 1, 1) as R, G, B, A bytes
      const uint32_t cpu = (memory_order & 0xff00ff00u) | (memory_order >> 16 & 0xff) | (memory_order & 0xff) << 16;
      wrong += px[uint64_t{y} * 500 + x] != cpu;
    }
  }
  CHECK_EQ(wrong, 0);
}

void test_pipeline_refusals() {
  DmaArena arena;
  FakeQueue queue(gmem_of(kA830));
  AdrenoA8xxGraphicsDevice d(arena, kA830, gmem_of(kA830), queue);
  CHECK(d.initialize());
  DrawSetup s = setup(d);
  graphics::GraphicsPipelineDesc p = pipeline_desc(s.vs, s.fs);
  CHECK(d.create_graphics_pipeline(p) != nullptr);
  p.geometry_shader = s.vs;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.attributes[0].format = graphics::VertexFormat::Unorm8x4;   // kFeatureVertexFormats is not offered
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.blend.custom = p.blend.enable = true;
  p.blend.src_color = graphics::BlendFactor::Src1Color;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.color_target_count = 9;
  CHECK(!d.create_graphics_pipeline(p));
  p.color_target_count = 0;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.tex);   // samples unit 0 without declaring it
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.fs, s.vs);    // stages swapped
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.multisample = true;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.attributes[1].slot = 8;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.attributes[1].offset = 0x1000;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.fill_mode = graphics::FillMode::Wireframe;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(s.vs, s.fs);
  p.logic_op_enable = true;
  CHECK(!d.create_graphics_pipeline(p));
  p = pipeline_desc(nullptr, s.fs);
  CHECK(!d.create_graphics_pipeline(p));
  d.destroy_pipeline(nullptr);
  d.destroy_shader_module(nullptr);
}

void test_submit_failures() {
  DmaArena arena;
  FakeQueue queue(gmem_of(kA830));
  AdrenoA8xxGraphicsDevice d(arena, kA830, gmem_of(kA830), queue);
  CHECK(d.initialize());
  DrawSetup s = setup(d);
  graphics::IImage* color = image(d, 64, 64, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImageSampled);
  graphics::IImage* other = image(d, 32, 64, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
  graphics::IImage* depth = image(d, 32, 64, Format::D32Float, graphics::kImageDepthAttachment);
  graphics::IImage* sampled_only = image(d, 64, 64, Format::B8G8R8A8Unorm, graphics::kImageSampled);
  graphics::IPipeline* p = d.create_graphics_pipeline(pipeline_desc(s.vs, s.fs));
  graphics::GraphicsPipelineDesc td = pipeline_desc(s.vs, s.tex);
  td.texture_count = 1;
  graphics::IPipeline* tp = d.create_graphics_pipeline(td);
  graphics::GraphicsPipelineDesc twod = pipeline_desc(s.vs, module(d, graphics::ShaderStage::Fragment, kAllTargets));
  twod.color_target_count = 2;
  graphics::IPipeline* two = d.create_graphics_pipeline(twod);
  CHECK(color && other && depth && sampled_only && p && tp && two);
  graphics::ICommandBuffer* cb = d.create_command_buffer();
  const auto expect = [&](GdFailure f, int line) {
    if (d.submit(cb) || d.failure() != f) {
      printf("FAILED line %d: failure %s, expected %s\n", line, gd_failure_name(d.failure()), gd_failure_name(f));
      ++g_failed;
    }
    CHECK(d.last_submit_failure() != 0);
  };
  // Not this device's command buffer.
  CHECK(!d.submit(nullptr) && d.failure() == GdFailure::NotRecorded);
  CHECK(strcmp(gd_failure_name(GdFailure::NotRecorded), "not recorded") == 0);
  // A draw outside a pass; a draw without a pipeline.
  cb->begin();
  cb->bind_pipeline(p);
  cb->draw(3);
  CHECK(cb->end());
  expect(GdFailure::BadDraw, __LINE__);
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadDraw, __LINE__);
  // A pass that never ends; an end without a pass; a pass inside a pass.
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  // A pass without a colour image, or with one that is not a target; a depth image of another size.
  cb->begin();
  cb->begin_render_pass(clear_pass(nullptr, 0, 0, 0, 0));
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  cb->begin();
  cb->begin_render_pass(clear_pass(sampled_only, 0, 0, 0, 0));
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  cb->begin();
  graphics::RenderPassBegin with_depth = clear_pass(color, 0, 0, 0, 0);
  with_depth.depth = depth;
  cb->begin_render_pass(with_depth);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  // Targets of different sizes.
  cb->begin();
  graphics::RenderPassBegin mixed = clear_pass(color, 0, 0, 0, 0);
  mixed.extra_colors[0] = other;
  cb->begin_render_pass(mixed);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  // Sampling the pass's target (bound inside the pass, and bound before it).
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_texture(0, color, graphics::SamplerDesc());
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  cb->begin();
  cb->bind_texture(0, color, graphics::SamplerDesc());
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  // A pipeline with two targets in a pass with one.
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(two);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadPass, __LINE__);
  // A draw without its vertex buffer, or with an offset past it.
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(p);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadDraw, __LINE__);
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(s.vertices, 256);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadDraw, __LINE__);
  // An unbound texture unit, an address mode that is not offered, a depth image or a non-sampled image as a texture.
  graphics::IImage* tex = image(d, 16, 16, Format::B8G8R8A8Unorm, graphics::kImageSampled);
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(tp);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::TextureRefused, __LINE__);
  graphics::SamplerDesc border;
  border.address_u = graphics::AddressMode::ClampToBorder;
  cb->begin();
  cb->bind_texture(0, tex, border);
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(tp);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::TextureRefused, __LINE__);
  cb->begin();
  cb->bind_texture(0, depth, graphics::SamplerDesc());
  CHECK(cb->end());
  expect(GdFailure::TextureRefused, __LINE__);
  cb->begin();
  cb->bind_texture(0, other, graphics::SamplerDesc());
  CHECK(cb->end());
  expect(GdFailure::TextureRefused, __LINE__);
  // An indexed draw past its index buffer, and one without an index buffer.
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_index_buffer(s.indices, graphics::IndexType::Uint16, 0);
  cb->draw_indexed(33);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadDraw, __LINE__);
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw_indexed(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::BadDraw, __LINE__);
  // Patches need tessellation; compute is not offered.
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(s.vertices);
  cb->set_primitive_topology(graphics::PrimitiveTopology::PatchList);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::Unsupported, __LINE__);
  cb->begin();
  cb->dispatch(1, 1, 1);
  CHECK(cb->end());
  expect(GdFailure::Unsupported, __LINE__);
  // A pass too large for any bin layout the GMEM holds is refused, not drawn wrongly: eight 16384-wide targets with depth and stencil.
  // (Skipped: such images would need 8 GiB; the refusal path of gmem_layout is covered by the layout test.)
  // The queue refuses the job.
  queue.refuse = true;
  cb->begin();
  cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
  cb->end_render_pass();
  CHECK(cb->end());
  expect(GdFailure::JobFailed, __LINE__);
  queue.refuse = false;
  CHECK(d.submit(cb));
  CHECK(d.failure() == GdFailure::None);
  // Nothing of the jobs stays allocated.
  const size_t live = queue.memory_.live.size();
  CHECK(d.submit(cb));
  CHECK_EQ(queue.memory_.live.size(), live);
  CHECK_EQ(queue.memory_.bad_releases, 0);
  // Another device's command buffer.
  AdrenoA8xxGraphicsDevice d2(arena, kA830, gmem_of(kA830), queue);
  CHECK(d2.initialize());
  CHECK(!d2.submit(cb) && d2.failure() == GdFailure::NotRecorded);
}

// GPU memory running out at every allocation of a textured draw's submit, then of the device's resources; the host allocator at every allocation
// of initialise.
void test_out_of_memory() {
  DmaArena arena;
  for (uint32_t fail = 0; fail < 8; ++fail) {
    FakeQueue queue(gmem_of(kA830));
    {
      AdrenoA8xxGraphicsDevice d(arena, kA830, gmem_of(kA830), queue);
      CHECK(d.initialize());
      DrawSetup s = setup(d);
      graphics::IImage* color = image(d, 64, 64, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
      graphics::IImage* tex = image(d, 16, 16, Format::B8G8R8A8Unorm, graphics::kImageSampled);
      graphics::GraphicsPipelineDesc td = pipeline_desc(s.vs, s.tex);
      td.texture_count = 1;
      graphics::IPipeline* tp = d.create_graphics_pipeline(td);
      graphics::ICommandBuffer* cb = d.create_command_buffer();
      cb->begin();
      cb->bind_texture(0, tex, graphics::SamplerDesc());
      cb->begin_render_pass(clear_pass(color, 0, 0, 0, 0));
      cb->bind_pipeline(tp);
      cb->bind_vertex_buffer(s.vertices);
      cb->draw(3);
      cb->end_render_pass();
      CHECK(cb->end());
      const size_t live = queue.memory_.live.size();
      queue.memory_.fail_at = queue.memory_.allocations + fail;
      const bool ok = d.submit(cb);
      CHECK(ok || d.failure() == GdFailure::OutOfMemory);
      CHECK(fail < 3 ? !ok : ok);   // descriptors, draw buffer, main buffer
      CHECK_EQ(queue.memory_.live.size(), live);
      queue.memory_.fail_at = ~uint64_t{0};
      CHECK(d.submit(cb));
    }
    CHECK(queue.memory_.live.empty());
  }
  // Resources: each one's allocations failing.
  {
    FakeQueue queue(gmem_of(kA830));
    AdrenoA8xxGraphicsDevice d(arena, kA830, gmem_of(kA830), queue);
    CHECK(d.initialize());
    queue.memory_.fail_at = queue.memory_.allocations;
    CHECK(!d.create_buffer(16, graphics::kBufferVertex));
    queue.memory_.fail_at = queue.memory_.allocations;
    CHECK(!image(d, 16, 16, Format::B8G8R8A8Unorm, graphics::kImageSampled));
    queue.memory_.fail_at = queue.memory_.allocations + 1;   // the stencil plane
    CHECK(!image(d, 16, 16, Format::D32Float, graphics::kImageDepthAttachment, 1, true));
    queue.memory_.fail_at = queue.memory_.allocations;
    CHECK(!module(d, graphics::ShaderStage::Vertex, kVertex));
    queue.memory_.fail_at = ~uint64_t{0};
    graphics::IShaderModule* vs = module(d, graphics::ShaderStage::Vertex, kVertex);
    graphics::IShaderModule* all = module(d, graphics::ShaderStage::Fragment, kAllTargets);
    graphics::GraphicsPipelineDesc twod = pipeline_desc(vs, all);
    twod.color_target_count = 3;   // compiles a fragment shader of its own
    queue.memory_.fail_at = queue.memory_.allocations;
    CHECK(!d.create_graphics_pipeline(twod));
    queue.memory_.fail_at = ~uint64_t{0};
    CHECK(d.create_graphics_pipeline(twod));
    d.destroy_shader_module(vs);
    d.destroy_shader_module(all);
  }
  // The host allocator failing at every allocation of initialise.
  for (int64_t fail = 0; fail < 256; ++fail) {
    DmaArena limited;
    limited.fail_after(static_cast<uint32_t>(fail));
    FakeQueue queue(gmem_of(kA830));
    bool done = false;
    {
      AdrenoA8xxGraphicsDevice d(limited, kA830, gmem_of(kA830), queue);
      done = d.initialize();
    }
    CHECK_EQ(limited.live_heap_allocations(), 0);
    if (done) break;
  }
  CHECK_EQ(arena.live_heap_allocations(), 0);
}

// The queue of a running device on the whole-GPU model: the 3D device's own address space on the device's context bank, jobs on ring 0 with the
// pagetable switch to it, and everything given back before the device stops.
void test_device_queue() {
  FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
  {
    AdrenoA8xxDeviceQueue early(board.arena, board.device);
    CHECK(!early.initialize());   // the device is not running
    CHECK(!early.run(0x100000000ull, 4));
  }
  CHECK(board.device.start(board.config()) == DeviceStep::None);
  {
    AdrenoA8xxDeviceQueue queue(board.arena, board.device, 1'000'000);
    CHECK(queue.initialize());
    CHECK(queue.initialize());
    CHECK(queue.ttbr0() != 0 && queue.ttbr0() != board.device.kernel_space()->ttbr());
    adreno_gmu::GpuBuffer buffer;
    CHECK(queue.memory().allocate_writable(64, false, &buffer));
    CHECK(!queue.memory().allocate_writable(64, true, &buffer));   // nothing privileged in this space
    CHECK(queue.memory().allocate_writable(64, false, &buffer));
    // Below the 49-bit limit of the 3D packets (a TTBR0 address), page aligned, and the buffer reachable through the space.
    CHECK(buffer.gpu_address >> 49 == 0 && buffer.gpu_address % kPage == 0 && buffer.gpu_address >= (4ull << 30));
    const uint32_t nop = adreno_cs::pkt7(adreno_cs::op::kCpNop, 0);
    for (uint32_t i = 0; i < 4; ++i) buffer.host[i] = static_cast<uint8_t>(nop >> (8 * i));
    CHECK(queue.run(buffer.gpu_address, 1));
    CHECK(queue.run(buffer.gpu_address, 1));
    CHECK(board.device.recoveries() == 0);
    queue.memory().release(buffer);
    CHECK_EQ(queue.live_buffers(), 1);   // the first allocation is still live (released with the queue)

    // The whole 3D device over it: a cleared pass runs through the rings.
    AdrenoA8xxGraphicsDevice d(board.arena, board.device.chip_id(), board.device.gmem_bytes(), queue);
    CHECK(d.initialize());
    graphics::IImage* color = image(d, 64, 64, Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
    CHECK(color != nullptr);
    graphics::ICommandBuffer* cb = d.create_command_buffer();
    cb->begin();
    cb->begin_render_pass(clear_pass(color, 1, 0, 0, 1));
    cb->end_render_pass();
    CHECK(cb->end());
    CHECK(d.submit(cb));
    CHECK_EQ(d.jobs_run(), 1);
  }
  board.device.stop();
  CHECK_EQ(board.arena.live_device_allocations(), 0);
  CHECK_EQ(board.arena.live_heap_allocations(), 0);
}

}  // namespace

int main() {
  test_format_table_and_info();
  test_no_3d_device();
  test_pixels();
  test_clear_and_load();
  test_draws();
  test_draw_pixels();
  test_pipeline_refusals();
  test_submit_failures();
  test_out_of_memory();
  test_device_queue();
  if (g_failed) {
    printf("AdrenoA8xxGraphicsDeviceTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxGraphicsDeviceTest: all passed\n");
  return 0;
}
