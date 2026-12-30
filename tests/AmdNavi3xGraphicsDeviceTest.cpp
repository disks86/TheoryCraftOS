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

// The GC 11 3D device (AmdNavi3xGraphicsDevice, status file G8) over a fake queue: host memory at made-up GPU addresses and a PM4 reader
// that keeps every register the IB writes and a snapshot at each draw. Checks initialize (the ISA target, the scratch block, the
// attribute ring and its registers, every allocation failing in turn), the resources (pitches, 64 KiB depth surfaces with a stencil
// plane, the CPU pixel paths with their red/blue order), the shaders (GFX11 code in 256-byte aligned memory), the pipelines' registers
// (the NGG stage enable, the GS-slot program, the pixel input links and export format, depth-stencil and blend), the IB of a pass (the
// cache acquire first, the fixed state, CB_COLOR0 and the depth target, the clear and the draws with their user SGPRs, the V#, T# and
// S# in the table, the draw packets, the end-of-pass barrier), present(), and each refusal. Then the ring queue (AmdNavi3xGdRingQueue)
// over a fake GTT and job ring (chunks, dedicated blocks, give-back, ring failures), and the device end to end over the kernel gfx ring
// (AmdNavi3xKernelRings) on the fake command processor, whose IB memory is the fake GTT.
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi3xCp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRenderRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
namespace g = graphics;
namespace ac = hardware::amd_core;
namespace r = hardware::amd_navi3x::reg::render;
namespace en = r::enums;
using drivertest::FakeAmdNavi3xCp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override { free(p); }
};
TestAllocator g_alloc;

uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }

constexpr uint64_t kGpuBase = 0x0000008000000000ull;
constexpr uint64_t kPoolBytes = 48ull << 20;
constexpr uint8_t kSetShReg = 0x76, kSetContextReg = 0x69, kSetUconfigReg = 0x79, kSetUconfigRegIndex = 0x7A;
constexpr uint8_t kDrawIndexAuto = 0x2D, kDrawIndex2 = 0x27, kNumInstances = 0x2F, kAcquireMem = 0x58, kReleaseMem = 0x49, kWaitRegMem = 0x3C;

// A register's byte offset in the register file (the keys of the reader's map).
template <class R> constexpr uint32_t off() { return R::kOffset; }

struct Draw {
  uint8_t opcode = 0;
  uint32_t count = 0, max_indices = 0, instances = 0;
  uint64_t address = 0;
  std::map<uint32_t, uint32_t> regs;
};

// Host memory as GPU memory, aligned to 64 KiB, with a bump allocator.
class Pool {
 public:
  Pool() : pool_(kPoolBytes + 65536) {
    const uintptr_t raw = reinterpret_cast<uintptr_t>(pool_.data());
    base_ = pool_.data() + ((65536 - (raw & 65535)) & 65535);
  }
  bool take(uint64_t bytes, uint64_t alignment, ByteView* cpu, uint64_t* gpu) {
    const uint64_t at = (used_ + alignment - 1) & ~(alignment - 1);
    if (at + bytes > kPoolBytes) return false;
    used_ = at + bytes;
    for (uint64_t i = 0; i < bytes; ++i) base_[at + i] = 0;
    *cpu = ByteView(base_ + at, bytes);
    *gpu = kGpuBase + at;
    return true;
  }
  uint8_t* cpu(uint64_t gpu) { return gpu >= kGpuBase && gpu < kGpuBase + kPoolBytes ? base_ + (gpu - kGpuBase) : nullptr; }
  const uint32_t* words(uint64_t gpu, uint64_t count) {
    if ((gpu & 3) != 0 || gpu < kGpuBase || gpu + 4 * count > kGpuBase + kPoolBytes) return nullptr;
    return reinterpret_cast<const uint32_t*>(cpu(gpu));
  }
  uint32_t word(uint64_t gpu) {
    const uint32_t* w = words(gpu, 1);
    return w != nullptr ? *w : 0xDEADBEEFu;
  }
  ArrayView<uint32_t> all_words() { return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(base_), kPoolBytes / 4); }

 private:
  std::vector<uint8_t> pool_;
  uint8_t* base_ = nullptr;
  uint64_t used_ = 0;
};

// The PM4 reader: registers by byte offset, the draws with a snapshot of the registers.
struct Reader {
  std::map<uint32_t, uint32_t> regs;
  std::vector<Draw> draws;
  std::vector<uint8_t> opcodes;
  std::vector<std::vector<uint32_t>> packets;
  bool ok = true;
  void read(const uint32_t* w, uint32_t dwords) {
    regs.clear();
    draws.clear();
    opcodes.clear();
    packets.clear();
    ok = w != nullptr;
    uint32_t instances = 0;
    uint32_t i = 0;
    while (ok && i < dwords) {
      const uint32_t h = w[i];
      if (h >> 30 != 3) {
        ok = false;
        break;
      }
      const uint8_t op = (h >> 8) & 0xFF;
      const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
      if (i + 1 + n > dwords) {
        ok = false;
        break;
      }
      const uint32_t* p = w + i + 1;
      opcodes.push_back(op);
      packets.emplace_back(p, p + n);
      if (op == kSetShReg || op == kSetContextReg || op == kSetUconfigReg) {
        const uint32_t base = op == kSetShReg ? 0xB000 : op == kSetContextReg ? 0x28000 : 0x30000;
        for (uint32_t k = 1; k < n; ++k) regs[base + 4 * (p[0] + k - 1)] = p[k];
      } else if (op == kSetUconfigRegIndex) {
        regs[0x30000 + 4 * (p[0] & 0xFFFF)] = p[1];
      } else if (op == kNumInstances) {
        instances = p[0];
      } else if (op == kDrawIndexAuto) {
        draws.push_back(Draw{op, p[0], 0, instances, 0, regs});
      } else if (op == kDrawIndex2) {
        draws.push_back(Draw{op, p[3], p[0], instances, uint64_t{p[1]} | uint64_t{p[2]} << 32, regs});
      }
      i += 1 + n;
    }
  }
};

class FakeQueue final : public IAmdNavi3xGdQueue {
 public:
  bool allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) override {
    ++allocations;
    if (fail_allocations_after == 0) return false;
    if (fail_allocations_after > 0) --fail_allocations_after;
    if (bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment > kGdMaxAlignment) {
      ++bad_requests;
      return false;
    }
    if (!pool.take(bytes, alignment, &out->cpu, &out->gpu)) return false;
    live[out->gpu] = bytes;
    return true;
  }
  void release(GdMemory& memory) override {
    if (!memory.valid()) return;
    if (live.erase(memory.gpu) == 0) ++bad_releases;
    memory = GdMemory();
  }
  bool run(uint64_t address, uint32_t dwords) override {
    ++runs;
    reader.read(pool.words(address, dwords), dwords);
    // The tables and constants of each draw while they are live.
    tables.clear();
    for (const Draw& d : reader.draws) {
      const auto lo = d.regs.find(off<r::SpiShaderUserDataGs0>() + 8), hi = d.regs.find(off<r::SpiShaderUserDataGs0>() + 12);
      const uint64_t table = lo == d.regs.end() || hi == d.regs.end() ? 0 : (lo->second | uint64_t{hi->second} << 32);
      const uint32_t* t = pool.words(table, kGdTableBytes / 4);
      tables.push_back(t != nullptr ? std::vector<uint32_t>(t, t + kGdTableBytes / 4) : std::vector<uint32_t>());
      const auto clo = d.regs.find(off<r::SpiShaderUserDataGs0>()), chi = d.regs.find(off<r::SpiShaderUserDataGs0>() + 4);
      const uint64_t c = clo == d.regs.end() || chi == d.regs.end() ? 0 : (clo->second | uint64_t{chi->second} << 32);
      const uint32_t* cw = pool.words(c, 4);
      constants.push_back(cw != nullptr ? std::vector<uint32_t>(cw, cw + 4) : std::vector<uint32_t>());
    }
    return !fail_run;
  }

  Pool pool;
  Reader reader;
  std::map<uint64_t, uint64_t> live;
  std::vector<std::vector<uint32_t>> tables, constants;
  int64_t fail_allocations_after = -1;
  bool fail_run = false;
  uint32_t runs = 0, allocations = 0, bad_releases = 0, bad_requests = 0;
};

class FakeScreen final : public hardware::IGraphicsProcessingUnit {
 public:
  FakeScreen(uint32_t w, uint32_t h) : width_(w), height_(h), pixels(uint64_t{w} * h, 0) {}
  const char* name() const override { return "fake screen"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 1; }
  bool mode_info(uint32_t, hardware::DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
  uint32_t width() const override { return width_; }
  uint32_t height() const override { return height_; }
  void put_pixel(uint32_t x, uint32_t y, uint32_t color) override {
    if (x < width_ && y < height_) pixels[uint64_t{y} * width_ + x] = color;
  }
  void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void clear(uint32_t) override {}
  void blit(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint32_t* source, uint32_t pitch) override {
    ++blits;
    for (uint32_t j = 0; j < h; ++j)
      for (uint32_t i = 0; i < w; ++i) put_pixel(x + i, y + j, source[uint64_t{j} * pitch + i]);
  }
  void present() override { ++presents; }
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}

  uint32_t width_, height_;
  std::vector<uint32_t> pixels;
  uint32_t blits = 0, presents = 0;
};

GdChip navi31() {
  GdChip chip;
  chip.info = &chip_info(Chip::kNavi31);
  chip.shader_engines = 6;
  chip.render_backends = 24;
  chip.good_cus_per_array = 8;
  chip.l2_bytes = 6ull << 20;
  return chip;
}

GdChip phoenix() {
  GdChip chip;
  chip.info = &chip_info(Chip::kPhoenix1);
  chip.shader_engines = 1;
  chip.render_backends = 4;
  chip.good_cus_per_array = 2;   // no late allocation
  chip.l2_bytes = 2ull << 20;
  return chip;
}

constexpr const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\n"
    "  0: MOV OUT[0], IN[0]\n  1: MUL OUT[1], IN[1], CONST[0]\n  2: END\n";
constexpr const char* kFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";
constexpr const char* kMrtFs =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\n  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[0]\n  2: END\n";
constexpr const char* kTexFs =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
    "  0: TEX OUT[0], IN[0], SAMP[0], 2D\n  1: END\n";

g::IShaderModule* shader(AmdNavi3xGraphicsDevice& d, g::ShaderStage stage, const char* text) {
  g::ShaderModuleDesc desc;
  desc.stage = stage;
  desc.tgsi = text;
  return d.create_shader_module(desc);
}

g::GraphicsPipelineDesc pipeline_desc(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc d;
  d.vertex_shader = vs;
  d.fragment_shader = fs;
  d.vertex_stride = 32;
  d.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  d.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
  d.attribute_count = 2;
  d.cull_mode = g::CullMode::None;
  return d;
}

uint32_t reg(ArrayView<const state::RegWrite> list, hardware::amd_core::pm4::RegisterSpace space, uint32_t index) {
  for (const state::RegWrite& w : list)
    if (w.space == space && w.index == index) return w.value;
  return 0xDEADBEEFu;
}
template <class R> uint32_t reg(ArrayView<const state::RegWrite> list) { return reg(list, R::kSpace, R::kIndex); }

uint32_t at(const std::map<uint32_t, uint32_t>& regs, uint32_t offset) {
  const auto it = regs.find(offset);
  return it == regs.end() ? 0xDEADBEEFu : it->second;
}
uint64_t user_address(const std::map<uint32_t, uint32_t>& regs, uint32_t user0, uint32_t index) {
  return uint64_t{at(regs, user0 + 4 * index)} | uint64_t{at(regs, user0 + 4 * (index + 1))} << 32;
}

// --- tests ----------------------------------------------------------------------------------------------------------------------------

void test_initialize() {
  {
    FakeQueue q;
    GdChip none;
    AmdNavi3xGraphicsDevice d(g_alloc, none, q);
    CHECK(!d.initialize() && !d.ready());
    GdChip no_rbs = navi31();
    no_rbs.render_backends = 0;
    AmdNavi3xGraphicsDevice d2(g_alloc, no_rbs, q);
    CHECK(!d2.initialize());
    GdChip many_se = navi31();
    many_se.shader_engines = 9;
    AmdNavi3xGraphicsDevice d3(g_alloc, many_se, q);
    CHECK(!d3.initialize());
    CHECK(d.create_buffer(64, g::kBufferVertex) == nullptr && d.create_command_buffer() == nullptr && !d.submit(nullptr));
    CHECK(q.live.empty());
  }
  // Out of memory at every step (the scratch block, the attribute ring, the two clear shaders' code): refused, nothing kept.
  for (int64_t n = 0; n < 4; ++n) {
    FakeQueue q;
    q.fail_allocations_after = n;
    AmdNavi3xGraphicsDevice d(g_alloc, navi31(), q);
    CHECK(!d.initialize() && !d.ready());
    CHECK(q.live.empty() && q.bad_releases == 0);
  }
  FakeQueue q;
  AmdNavi3xGraphicsDevice d(g_alloc, navi31(), q);
  CHECK(d.initialize() && d.ready() && d.initialize());
  CHECK(q.bad_requests == 0);
  CHECK(d.isa().level == hardware::amd_isa::GfxLevel::Gfx11);
  const g::DeviceInfo info = d.info();
  CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu);
  CHECK((info.features & g::kFeatureBlendState) && (info.features & g::kFeatureLines) && (info.features & g::kFeatureAddressModes));
  CHECK((info.features & g::kFeatureInstancing) == 0 && (info.features & g::kFeatureMultisample) == 0 &&
        (info.features & g::kFeatureMultipleTargets) == 0);
  CHECK(info.max_push_constant_bytes == kGdPushConstantBytes && info.limits.color_targets == 1 && info.limits.texture_units == 16);
  CHECK(info.blend_constant && info.limits.stencil && d.buffers_in_place() && d.max_image_dimension() == 16384);
  CHECK(d.scratch_address() % 256 == 0 && d.attribute_ring_address() % 65536 == 0);
  // The attribute ring: 1400 KiB rounded to 64 KiB (1408 KiB) per SE on a chip with MALL, times 6 SEs.
  CHECK(q.live.count(d.attribute_ring_address()) == 1 && q.live[d.attribute_ring_address()] == 6ull * 1408 * 1024);
  // An APU with 2 MiB of L2: 768 KiB, one SE.
  FakeQueue pq;
  AmdNavi3xGraphicsDevice p(g_alloc, phoenix(), pq);
  CHECK(p.initialize() && pq.live[p.attribute_ring_address()] == 768ull * 1024);
}

void test_resources() {
  FakeQueue q;
  AmdNavi3xGraphicsDevice d(g_alloc, navi31(), q);
  CHECK(d.initialize());
  g::ImageDesc desc;
  desc.extent = {100, 30};
  desc.usage = g::kImageColorAttachment | g::kImageSampled | g::kImagePresent;
  g::IImage* bgra = d.create_image(desc);
  CHECK(bgra != nullptr && d.image_pitch(bgra) == 128 && d.gpu_address(bgra) % 256 == 0);
  desc.format = g::Format::R8G8B8A8Unorm;
  desc.extent = {64, 2};
  g::IImage* rgba = d.create_image(desc);
  CHECK(rgba != nullptr && d.image_pitch(rgba) == 64);
  // The CPU paths: 0xAARRGGBB in and out; in memory B8G8R8A8 is the word itself, R8G8B8A8 has red and blue exchanged.
  std::vector<uint32_t> pixels(128, 0xFF112233u);
  pixels[1] = 0x80AABBCCu;
  CHECK(rgba->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  CHECK(q.pool.word(d.gpu_address(rgba)) == 0xFF332211u && q.pool.word(d.gpu_address(rgba) + 4) == 0x80CCBBAAu);
  std::vector<uint32_t> back(128, 0);
  CHECK(rgba->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == pixels);
  const uint32_t one = 0x12345678u;
  CHECK(bgra->write_rect(g::Rect2D{99, 29, 1, 1}, ArrayView<const uint32_t>(&one, 1), 1));
  CHECK(q.pool.word(d.gpu_address(bgra) + 4ull * (29 * 128 + 99)) == 0x12345678u);
  CHECK(!bgra->write_rect(g::Rect2D{99, 29, 2, 1}, ArrayView<const uint32_t>(pixels.data(), 2), 2));   // outside
  CHECK(!bgra->write_rect(g::Rect2D{-1, 0, 1, 1}, ArrayView<const uint32_t>(&one, 1), 1));
  CHECK(!rgba->read_pixels(ArrayView<uint32_t>(back.data(), 3)));
  // Depth: D32Float in 64KB_Z_X blocks of 128 x 128, 64 KiB aligned; the stencil plane (256 x 256 blocks) after it.
  g::ImageDesc depth;
  depth.extent = {300, 100};
  depth.format = g::Format::D32Float;
  depth.usage = g::kImageDepthAttachment;
  g::IImage* z = d.create_image(depth);
  CHECK(z != nullptr && d.gpu_address(z) % 65536 == 0 && d.image_pitch(z) == 384 && q.live[d.gpu_address(z)] == 384ull * 128 * 4);
  depth.stencil = true;
  g::IImage* zs = d.create_image(depth);
  CHECK(zs != nullptr && q.live[d.gpu_address(zs)] == 384ull * 128 * 4 + 512ull * 256);
  std::vector<uint32_t> depth_pixels(300 * 100, 0);
  CHECK(!z->write_pixels(ArrayView<const uint32_t>(depth_pixels.data(), depth_pixels.size())));   // swizzled: the CPU never touches it
  // Refusals.
  g::ImageDesc bad = desc;
  bad.samples = 4;
  CHECK(d.create_image(bad) == nullptr);
  bad = desc;
  bad.mip_levels = 2;
  CHECK(d.create_image(bad) == nullptr);
  bad = desc;
  bad.format = g::Format::R16G16B16A16Float;
  CHECK(d.create_image(bad) == nullptr);
  bad = desc;
  bad.extent = {16385, 1};
  CHECK(d.create_image(bad) == nullptr);
  bad = desc;
  bad.stencil = true;
  CHECK(d.create_image(bad) == nullptr);
  bad = depth;
  bad.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(d.create_image(bad) == nullptr);
  // Buffers: mapped in place.
  g::IBuffer* b = d.create_buffer(10, g::kBufferVertex);
  CHECK(b != nullptr && b->size() == 10 && b->map().size() == 10 && d.gpu_address(b) % 256 == 0);
  CHECK(d.create_buffer(0, g::kBufferVertex) == nullptr && d.create_buffer(16, 1u << 20) == nullptr);
  const uint64_t live = q.live.size();
  d.destroy_buffer(b);
  d.destroy_image(zs);
  CHECK(q.live.size() == live - 2);
  d.destroy_buffer(b);   // twice: ignored
  CHECK(q.live.size() == live - 2 && q.bad_releases == 0);
  q.fail_allocations_after = 0;
  CHECK(d.create_buffer(64, g::kBufferVertex) == nullptr && d.create_image(desc) == nullptr);
}

void test_pipelines() {
  FakeQueue q;
  AmdNavi3xGraphicsDevice d(g_alloc, navi31(), q);
  CHECK(d.initialize());
  g::IShaderModule* vs = shader(d, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(d, g::ShaderStage::Fragment, kFs);
  CHECK(vs != nullptr && fs != nullptr);
  if (vs == nullptr || fs == nullptr) {
    printf("shader: %s\n", d.last_shader_message());
    return;
  }
  CHECK(d.gpu_address(vs) % 256 == 0 && q.pool.word(d.gpu_address(vs)) != 0);
  CHECK(shader(d, g::ShaderStage::Fragment, kMrtFs) == nullptr);   // one colour target
  CHECK(shader(d, g::ShaderStage::Fragment, "FRAG\n  0: BOGUS\n") == nullptr);
  CHECK(shader(d, g::ShaderStage::Geometry, kVs) == nullptr);
  g::GraphicsPipelineDesc desc = pipeline_desc(vs, fs);
  desc.cull_mode = g::CullMode::Back;
  desc.front_face = g::FrontFace::Clockwise;
  desc.depth_test = desc.depth_write = true;
  desc.depth_compare = g::CompareOp::Less;
  desc.alpha_blend = true;
  g::IPipeline* p = d.create_graphics_pipeline(desc);
  CHECK(p != nullptr);
  const ArrayView<const state::RegWrite> regs = d.pipeline_registers(p);
  using St = r::VgtShaderStagesEn;
  const uint32_t stages = reg<St>(regs);
  CHECK(St::kEsEn.take(stages) == en::VgtStagesEsEn::kEsStageReal && St::kPrimgenEn.take(stages) == 1 && St::kGsW32En.take(stages) == 1 &&
        St::kPrimgenPassthruEn.take(stages) == 1 && St::kPrimgenPassthruNoMsg.take(stages) == 1);
  CHECK(reg<r::SpiShaderPgmLoEs>(regs) == static_cast<uint32_t>(d.gpu_address(vs) >> 8));
  CHECK(reg<r::SpiShaderPgmLoPs>(regs) == static_cast<uint32_t>(d.gpu_address(fs) >> 8));
  CHECK(r::SpiShaderPgmRsrc2Gs::kUserSgpr.take(reg<r::SpiShaderPgmRsrc2Gs>(regs)) == 6);
  CHECK(r::SpiShaderPgmRsrc4Gs::kSpiShaderLateAllocGs.take(reg<r::SpiShaderPgmRsrc4Gs>(regs)) == 32);   // 8 CUs x 4
  CHECK(r::SpiShaderPgmRsrc2Ps::kUserSgpr.take(reg<r::SpiShaderPgmRsrc2Ps>(regs)) == 4);
  CHECK(r::SpiVsOutConfig::kVsExportCount.take(reg<r::SpiVsOutConfig>(regs)) == 0);   // one parameter
  CHECK(r::SpiPsInputCntl0::kOffsetField.take(reg<r::SpiPsInputCntl0>(regs)) == 0);    // GENERIC[0] reads parameter 0
  CHECK(reg<r::SpiShaderColFormat>(regs) == en::SpiShaderExFormat::kSpiShaderFp16Abgr && reg<r::CbShaderMask>(regs) == 0xF);
  CHECK(r::PaSuScModeCntl::kCullBack.take(reg<r::PaSuScModeCntl>(regs)) == 1 && r::PaSuScModeCntl::kFace.take(reg<r::PaSuScModeCntl>(regs)) == 1);
  CHECK(r::DbDepthControl::kZfunc.take(reg<r::DbDepthControl>(regs)) == en::CompareFrag::kFragLess &&
        r::DbDepthControl::kZWriteEnable.take(reg<r::DbDepthControl>(regs)) == 1);
  CHECK(r::CbBlend0Control::kEnable.take(reg<r::CbBlend0Control>(regs)) == 1 &&
        r::CbBlend0Control::kColorSrcblend.take(reg<r::CbBlend0Control>(regs)) == en::BlendOp::kBlendSrcAlpha);
  CHECK(reg<r::DbShaderControl>(regs) != 0xDEADBEEFu);
  // Custom blend with constants, the stencil test.
  g::GraphicsPipelineDesc custom = pipeline_desc(vs, fs);
  custom.blend.custom = true;
  custom.blend.enable = true;
  custom.blend.src_color = g::BlendFactor::ConstantColor;
  custom.blend.dst_color = g::BlendFactor::Zero;
  custom.blend.color_op = g::BlendOp::Max;
  custom.blend.constant[1] = 0.5f;
  custom.stencil.enable = true;
  custom.stencil.compare = g::CompareOp::Equal;
  custom.stencil.pass_op = g::StencilOp::IncrementWrap;
  custom.stencil.reference = 7;
  g::IPipeline* cp = d.create_graphics_pipeline(custom);
  CHECK(cp != nullptr);
  const ArrayView<const state::RegWrite> cr = d.pipeline_registers(cp);
  CHECK(r::CbBlend0Control::kColorSrcblend.take(reg<r::CbBlend0Control>(cr)) == en::BlendOp::kBlendConstantColor &&
        r::CbBlend0Control::kColorCombFcn.take(reg<r::CbBlend0Control>(cr)) == en::CombFunc::kCombMaxDstSrc);
  CHECK(reg<r::CbBlendGreen>(cr) == fbits(0.5f));
  CHECK(r::DbDepthControl::kStencilEnable.take(reg<r::DbDepthControl>(cr)) == 1 &&
        r::DbStencilControl::kStencilzpass.take(reg<r::DbStencilControl>(cr)) == en::StencilOp::kStencilAddWrap &&
        r::DbStencilrefmask::kStenciltestval.take(reg<r::DbStencilrefmask>(cr)) == 7);
  // Refusals: what the device does not offer.
  const auto refused = [&](auto change) {
    g::GraphicsPipelineDesc x = pipeline_desc(vs, fs);
    change(x);
    return d.create_graphics_pipeline(x) == nullptr;
  };
  CHECK(refused([](g::GraphicsPipelineDesc& x) { x.multisample = true; }));
  CHECK(refused([](g::GraphicsPipelineDesc& x) { x.color_target_count = 2; }));
  CHECK(refused([](g::GraphicsPipelineDesc& x) { x.depth_bias.constant = 1.0f; }));
  CHECK(refused([](g::GraphicsPipelineDesc& x) { x.fill_mode = g::FillMode::Wireframe; }));
  CHECK(refused([](g::GraphicsPipelineDesc& x) { x.attribute_count = 1; }));   // IN[1] fed by nothing
  CHECK(refused([](g::GraphicsPipelineDesc& x) { x.attributes[1].per_instance = true; }));
  CHECK(refused([](g::GraphicsPipelineDesc& x) { x.attributes[1].format = g::VertexFormat::Unorm8x4; }));
  CHECK(refused([&](g::GraphicsPipelineDesc& x) { x.fragment_shader = vs; }));
  CHECK(refused([](g::GraphicsPipelineDesc& x) {
    x.blend.custom = true;
    x.blend.src_color = g::BlendFactor::Src1Color;
  }));
  // The texture pipeline needs its texture unit counted.
  g::IShaderModule* tfs = shader(d, g::ShaderStage::Fragment, kTexFs);
  CHECK(tfs != nullptr && refused([&](g::GraphicsPipelineDesc& x) { x.fragment_shader = tfs; }));
  g::GraphicsPipelineDesc tex = pipeline_desc(vs, tfs);
  tex.texture_count = 1;
  CHECK(d.create_graphics_pipeline(tex) != nullptr);
  d.destroy_pipeline(p);
  CHECK(d.pipeline_registers(p).size() == 0);
}

struct Scene {
  FakeQueue& q;
  AmdNavi3xGraphicsDevice& d;
  g::IShaderModule *vs = nullptr, *fs = nullptr, *tfs = nullptr;
  g::IPipeline *colour = nullptr, *textured = nullptr;
  g::IImage *target = nullptr, *texture = nullptr, *depth = nullptr;
  g::IBuffer *vertices = nullptr, *indices = nullptr;
  bool ok = false;
  Scene(FakeQueue& queue, AmdNavi3xGraphicsDevice& device) : q(queue), d(device) {
    vs = shader(d, g::ShaderStage::Vertex, kVs);
    fs = shader(d, g::ShaderStage::Fragment, kFs);
    tfs = shader(d, g::ShaderStage::Fragment, kTexFs);
    if (vs == nullptr || fs == nullptr || tfs == nullptr) return;
    g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
    pd.depth_test = pd.depth_write = true;
    pd.depth_compare = g::CompareOp::LessEqual;
    colour = d.create_graphics_pipeline(pd);
    g::GraphicsPipelineDesc td = pipeline_desc(vs, tfs);
    td.texture_count = 1;
    textured = d.create_graphics_pipeline(td);
    g::ImageDesc id;
    id.extent = {64, 32};
    id.usage = g::kImageColorAttachment | g::kImagePresent;
    target = d.create_image(id);
    id.extent = {16, 16};
    id.format = g::Format::R8G8B8A8Unorm;
    id.usage = g::kImageSampled;
    texture = d.create_image(id);
    g::ImageDesc zd;
    zd.extent = {64, 32};
    zd.format = g::Format::D32Float;
    zd.usage = g::kImageDepthAttachment;
    zd.stencil = true;
    depth = d.create_image(zd);
    vertices = d.create_buffer(32 * 6, g::kBufferVertex);
    indices = d.create_buffer(12, g::kBufferIndex);
    ok = colour != nullptr && textured != nullptr && target != nullptr && texture != nullptr && depth != nullptr && vertices != nullptr &&
         indices != nullptr;
  }
};

void record_frame(Scene& s, g::ICommandBuffer* c) {
  c->begin();
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.depth = s.depth;
  pass.clear_color_value = g::Vec4{0.25f, 0.5f, 0.75f, 1.0f};
  pass.clear_depth_value = 1.0f;
  pass.clear_stencil_value = 9;
  c->begin_render_pass(pass);
  c->bind_pipeline(s.colour);
  c->bind_vertex_buffer(s.vertices, 32);
  const float tint[4] = {1, 0, 0, 1};
  c->push_constants(tint, sizeof(tint));
  c->draw(3, 1);
  c->bind_pipeline(s.textured);
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Linear;
  sampler.address_u = g::AddressMode::Repeat;
  sampler.address_v = g::AddressMode::ClampToBorder;
  sampler.border = g::BorderColor::OpaqueWhite;
  c->bind_texture(0, s.texture, sampler);
  c->bind_index_buffer(s.indices, g::IndexType::Uint16, 2);
  c->set_viewport(g::Viewport{0, 0, 32, 16, 0, 1});
  c->draw_indexed(3, 1, 2);
  c->end_render_pass();
}

void test_submit() {
  FakeQueue q;
  AmdNavi3xGraphicsDevice d(g_alloc, navi31(), q);
  CHECK(d.initialize());
  Scene s(q, d);
  CHECK(s.ok);
  if (!s.ok) return;
  g::ICommandBuffer* c = d.create_command_buffer();
  record_frame(s, c);
  const uint64_t live = q.live.size();
  CHECK(d.submit(c));
  if (d.failure() != GdFailure::None) printf("failure %s line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
  CHECK(q.live.size() == live && q.reader.ok);   // the IB and data blocks given back
  CHECK(d.last_job().passes == 1 && d.last_job().draws == 2 && d.last_job().clears == 1 && d.jobs_run() == 1);
  const Reader& rd = q.reader;
  CHECK(!rd.opcodes.empty() && rd.opcodes[0] == kAcquireMem);
  // The fixed state: the attribute ring and the border-colour table.
  CHECK(at(rd.regs, off<r::SpiAttributeRingBase>()) == static_cast<uint32_t>(d.attribute_ring_address() >> 16));
  CHECK(at(rd.regs, off<r::TaBcBaseAddr>()) == static_cast<uint32_t>(d.scratch_address() >> 8));
  // The targets.
  CHECK(at(rd.regs, off<r::CbColor0Base>()) == static_cast<uint32_t>(d.gpu_address(s.target) >> 8));
  CHECK(at(rd.regs, off<r::DbZReadBase>()) == static_cast<uint32_t>(d.gpu_address(s.depth) >> 8));
  CHECK(r::DbZInfo::kFormat.take(at(rd.regs, off<r::DbZInfo>())) == en::ZFormat::kZ32Float);
  CHECK(r::DbStencilInfo::kFormat.take(at(rd.regs, off<r::DbStencilInfo>())) == 1);
  CHECK(at(rd.regs, off<r::DbStencilReadBase>()) == static_cast<uint32_t>((d.gpu_address(s.depth) + 128 * 128 * 4) >> 8));
  // The clear, then the two draws.
  CHECK(rd.draws.size() == 3);
  if (rd.draws.size() != 3) return;
  const Draw& clear = rd.draws[0];
  CHECK(clear.opcode == kDrawIndexAuto && clear.count == 6 && clear.instances == 1);
  CHECK(q.constants[0].size() == 4 && q.constants[0][0] == fbits(0.25f) && q.constants[0][2] == fbits(0.75f));
  CHECK(r::DbStencilrefmask::kStenciltestval.take(at(clear.regs, off<r::DbStencilrefmask>())) == 9);
  CHECK(r::DbDepthControl::kZEnable.take(at(clear.regs, off<r::DbDepthControl>())) == 1);
  CHECK(at(clear.regs, off<r::VgtPrimitiveType>()) == en::VgtDiPrimType::kDiPtTrilist);
  const Draw& first = rd.draws[1];
  CHECK(first.opcode == kDrawIndexAuto && first.count == 3);
  CHECK(at(first.regs, off<r::SpiShaderPgmLoEs>()) == static_cast<uint32_t>(d.gpu_address(s.vs) >> 8));
  // The user SGPRs: constants, table, the attribute ring (RDNA 3 ABI); the pixel stage: constants and table.
  const uint32_t gs0 = off<r::SpiShaderUserDataGs0>(), ps0 = off<r::SpiShaderUserDataPs0>();
  CHECK(user_address(first.regs, gs0, 4) == d.attribute_ring_address());
  CHECK(user_address(first.regs, gs0, 0) == user_address(first.regs, ps0, 0) && user_address(first.regs, gs0, 2) == user_address(first.regs, ps0, 2));
  CHECK(q.constants[1].size() == 4 && q.constants[1][0] == fbits(1.0f) && q.constants[1][1] == 0);
  // V# 0 and 1: the buffer at its offset, moved by the first vertex (1 x 32), and the attribute's own offset.
  const std::vector<uint32_t>& t1 = q.tables[1];
  CHECK(t1.size() == kGdTableBytes / 4);
  if (t1.size() == kGdTableBytes / 4) {
    const uint64_t base0 = t1[0] | uint64_t{t1[1] & 0xFFFF} << 32, base1 = t1[4] | uint64_t{t1[5] & 0xFFFF} << 32;
    CHECK(base0 == d.gpu_address(s.vertices) + 32 + 32 && base1 == d.gpu_address(s.vertices) + 64 + 16);
    CHECK(((t1[1] >> 16) & 0x3FFF) == 32);   // stride
    CHECK(t1[2] == 4);                        // (192 - 64 - 16) / 32 + 1 whole elements for attribute 0
  }
  const Draw& indexed = rd.draws[2];
  CHECK(indexed.opcode == kDrawIndex2 && indexed.count == 3 && indexed.address == d.gpu_address(s.indices) + 2 + 2 && indexed.max_indices == 4);
  CHECK(at(indexed.regs, off<r::VgtIndexType>()) == en::VgtIndexTypeMode::kVgtIndex16);
  CHECK(at(indexed.regs, off<r::SpiShaderPgmLoPs>()) == static_cast<uint32_t>(d.gpu_address(s.tfs) >> 8));
  // The viewport of the second draw: 32 x 16.
  CHECK(at(indexed.regs, off<r::PaClVportXscale>()) == fbits(16.0f) && at(indexed.regs, off<r::PaClVportYoffset>()) == fbits(8.0f));
  // The T# and S# of unit 0.
  const std::vector<uint32_t>& t2 = q.tables[2];
  if (t2.size() == kGdTableBytes / 4) {
    CHECK(t2[64] == static_cast<uint32_t>(d.gpu_address(s.texture) >> 8));
    const uint32_t s0 = t2[192], s2 = t2[194], s3 = t2[195];
    CHECK((s0 & 7) == 0 && ((s0 >> 3) & 7) == 6);                // wrap, clamp to border
    CHECK(((s2 >> 20) & 3) == 1 && ((s2 >> 22) & 3) == 1);        // bilinear
    CHECK((s3 >> 30) == 2);                                       // opaque white
  }
  // The end-of-pass barrier: RELEASE_MEM of the counter, then WAIT_REG_MEM on it.
  CHECK(rd.opcodes.size() >= 2 && rd.opcodes[rd.opcodes.size() - 2] == kReleaseMem && rd.opcodes.back() == kWaitRegMem);
  const std::vector<uint32_t>& rm = rd.packets[rd.packets.size() - 2];
  CHECK(rm.size() >= 5 && (rm[2] | uint64_t{rm[3]} << 32) == d.scratch_address() + kGdBorderTableBytes && rm[4] == 1);
  // A second frame: the counter advances, the registers are re-emitted in the new IB.
  CHECK(d.submit(c) && q.reader.packets[q.reader.packets.size() - 2][4] == 2 && q.reader.draws.size() == 3);
  // present(): the image in the screen.
  FakeScreen screen(32, 16);
  CHECK(!d.present(s.target));   // no screen yet
  d.set_screen(&screen);
  const uint32_t px = 0xFF00FF00u;
  CHECK(s.target->write_rect(g::Rect2D{3, 2, 1, 1}, ArrayView<const uint32_t>(&px, 1), 1));
  CHECK(d.present(s.target) && screen.presents == 1 && screen.pixels[2 * 32 + 3] == px);
  CHECK(!d.present(s.texture));   // not presentable
}

void test_submit_failures() {
  FakeQueue q;
  AmdNavi3xGraphicsDevice d(g_alloc, navi31(), q);
  CHECK(d.initialize());
  Scene s(q, d);
  CHECK(s.ok);
  if (!s.ok) return;
  g::ICommandBuffer* c = d.create_command_buffer();
  const uint64_t live = q.live.size();
  const auto expect = [&](GdFailure failure, auto record) {
    c->begin();
    record();
    const bool ok = d.submit(c);
    return !ok && d.failure() == failure && q.live.size() == live;
  };
  g::RenderPassBegin pass;
  pass.color = s.target;
  CHECK(expect(GdFailure::BadDraw, [&] { c->draw(3, 0); }));   // outside a pass
  CHECK(expect(GdFailure::BadDraw, [&] {
    c->begin_render_pass(pass);
    c->draw(3, 0);   // no pipeline
    c->end_render_pass();
  }));
  CHECK(expect(GdFailure::BadPass, [&] { c->begin_render_pass(pass); }));   // not ended
  CHECK(expect(GdFailure::BadPass, [&] {
    c->begin_render_pass(pass);
    c->begin_render_pass(pass);
  }));
  CHECK(expect(GdFailure::BadPass, [&] {
    g::RenderPassBegin p = pass;
    p.color = s.texture;   // not a colour attachment
    c->begin_render_pass(p);
    c->end_render_pass();
  }));
  CHECK(expect(GdFailure::BadDraw, [&] {
    c->begin_render_pass(pass);
    c->bind_pipeline(s.colour);
    c->draw(3, 0);   // no vertex buffer
    c->end_render_pass();
  }));
  CHECK(expect(GdFailure::BadDraw, [&] {
    c->begin_render_pass(pass);
    c->bind_pipeline(s.colour);
    c->bind_vertex_buffer(s.vertices);
    c->draw(3, 6);   // past the buffer's end
    c->end_render_pass();
  }));
  CHECK(expect(GdFailure::BadDraw, [&] {
    c->begin_render_pass(pass);
    c->bind_pipeline(s.colour);
    c->bind_vertex_buffer(s.vertices);
    c->bind_index_buffer(s.indices, g::IndexType::Uint32);
    c->draw_indexed(4, 0, 0);   // 16 bytes of a 12-byte buffer
    c->end_render_pass();
  }));
  CHECK(expect(GdFailure::TextureRefused, [&] {
    c->begin_render_pass(pass);
    c->bind_pipeline(s.textured);
    c->bind_vertex_buffer(s.vertices);
    c->draw(3, 0);   // texture unit 0 empty
    c->end_render_pass();
  }));
  CHECK(expect(GdFailure::TextureRefused, [&] {
    c->begin_render_pass(pass);
    c->bind_texture(0, s.target, g::SamplerDesc{});   // not sampleable
    c->end_render_pass();
  }));
  CHECK(expect(GdFailure::Unsupported, [&] {
    c->begin_render_pass(pass);
    c->bind_pipeline(s.textured);
    c->bind_vertex_buffer(s.vertices);
    g::SamplerDesc aniso;
    aniso.max_anisotropy = 8;
    c->bind_texture(0, s.texture, aniso);
    c->draw(3, 0);
    c->end_render_pass();
  }));
  CHECK(expect(GdFailure::BadDraw, [&] {
    c->begin_render_pass(pass);   // no depth image: the stencil pipeline has no plane to test
    g::GraphicsPipelineDesc sd = pipeline_desc(s.vs, s.fs);
    sd.stencil.enable = true;
    c->bind_pipeline(d.create_graphics_pipeline(sd));
    c->bind_vertex_buffer(s.vertices);
    c->draw(3, 0);
    c->end_render_pass();
  }));
  // Out of memory: the IB, then the data block.
  for (int64_t n = 0; n < 2; ++n) {
    q.fail_allocations_after = n;
    CHECK(expect(GdFailure::OutOfMemory, [&] { record_frame(s, c); }));
  }
  q.fail_allocations_after = -1;
  // The job fails.
  q.fail_run = true;
  CHECK(expect(GdFailure::JobFailed, [&] { record_frame(s, c); }));
  q.fail_run = false;
  // Not this device's command buffer.
  AmdNavi3xGdCommands foreign(g_alloc);
  CHECK(!d.submit(&foreign) && d.failure() == GdFailure::NotRecorded);
  c->begin();
  record_frame(s, c);
  CHECK(d.submit(c) && d.failure() == GdFailure::None);
  CHECK(q.bad_releases == 0);
}

// GC 11.7: the GcnIsa unit's own compiler (kAbiTgsiNgg): 8 GS user SGPRs with the attribute ring's whole descriptor, the shader's own
// allocation request (no PRIMGEN_PASSTHRU_NO_MSG), the export formats from the compiler.
void test_unit_compiler_abi() {
  FakeQueue q;
  GdChip chip = navi31();
  chip.info = &chip_info(Chip::kGfx1170);
  AmdNavi3xGraphicsDevice d(g_alloc, chip, q);
  CHECK(d.initialize() && d.isa().level == hardware::amd_isa::GfxLevel::Gfx11_7);
  if (!d.ready()) return;
  Scene s(q, d);
  CHECK(s.ok);
  if (!s.ok) {
    printf("shader: %s\n", d.last_shader_message());
    return;
  }
  const ArrayView<const state::RegWrite> regs = d.pipeline_registers(s.colour);
  CHECK(r::VgtShaderStagesEn::kPrimgenPassthruNoMsg.take(reg<r::VgtShaderStagesEn>(regs)) == 0);
  CHECK(r::SpiShaderPgmRsrc2Gs::kUserSgpr.take(reg<r::SpiShaderPgmRsrc2Gs>(regs)) == 8);
  CHECK(reg<r::SpiShaderColFormat>(regs) != 0 && reg<r::SpiShaderColFormat>(regs) != 0xDEADBEEFu);
  g::ICommandBuffer* c = d.create_command_buffer();
  record_frame(s, c);
  CHECK(d.submit(c));
  if (d.failure() != GdFailure::None) printf("failure %s line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
  CHECK(q.reader.draws.size() == 3);
  if (q.reader.draws.size() != 3) return;
  const std::map<uint32_t, uint32_t>& dr = q.reader.draws[1].regs;
  const uint32_t gs0 = off<r::SpiShaderUserDataGs0>();
  // The descriptor: base = the ring, stride 16 x the parameters (one), NUM_RECORDS all ones.
  const uint64_t base = at(dr, gs0 + 16) | uint64_t{at(dr, gs0 + 20) & 0xFFFF} << 32;
  CHECK(base == d.attribute_ring_address() && ((at(dr, gs0 + 20) >> 16) & 0x3FFF) == 16 && at(dr, gs0 + 24) == 0xFFFFFFFFu);
  CHECK(user_address(dr, gs0, 2) == user_address(dr, off<r::SpiShaderUserDataPs0>(), 2));
}

// --- the ring queue -------------------------------------------------------------------------------------------------------------------

class FakeGtt final : public IGdGttMemory {
 public:
  bool allocate(uint64_t bytes, uint64_t alignment, GttBuffer* out) override {
    ++allocations;
    if (fail) return false;
    ByteView cpu;
    uint64_t gpu = 0;
    if (!pool.take(bytes, alignment, &cpu, &gpu)) return false;
    out->cpu = cpu;
    out->gpu = gpu;
    out->bus = gpu;
    out->id = next_id++;
    live[out->id] = bytes;
    return true;
  }
  void release(const GttBuffer& buffer) override {
    if (live.erase(buffer.id) == 0) ++bad_releases;
  }
  Pool pool;
  std::map<uint32_t, uint64_t> live;
  bool fail = false;
  uint32_t allocations = 0, bad_releases = 0, next_id = 1;
};

class FakeJobRing final : public IGdJobRing {
 public:
  RingSubmitStatus run(const JobIb& ib, uint64_t timeout_us) override {
    ++runs;
    last = ib;
    last_timeout = timeout_us;
    return status;
  }
  RingSubmitStatus status = RingSubmitStatus::kOk;
  JobIb last{};
  uint64_t last_timeout = 0;
  uint32_t runs = 0;
};

void test_ring_queue() {
  FakeGtt gtt;
  FakeJobRing ring;
  {
    AmdNavi3xGdRingQueue q(gtt, ring, 1234);
    GdMemory a, b, big;
    CHECK(q.allocate(1000, 256, &a) && q.allocate(5000, 4096, &b));
    CHECK(q.chunks() == 1 && q.blocks() == 2 && gtt.live.size() == 1);   // one 4 MiB chunk holds both
    CHECK(a.gpu % 256 == 0 && b.gpu % 4096 == 0 && a.cpu.size() == 1000 && b.cpu.size() == 5000);
    CHECK((b.gpu >= a.gpu + 1000) || (a.gpu >= b.gpu + 5000));
    a.cpu[0] = 7;
    CHECK(q.allocate(3ull << 20, 65536, &big) && q.dedicated() == 1 && gtt.live.size() == 2);   // more than 2 MiB: its own buffer
    // A block given back is zeroed when handed out again.
    q.release(a);
    CHECK(!a.valid() && q.blocks() == 2);
    GdMemory again;
    CHECK(q.allocate(1000, 256, &again) && again.cpu[0] == 0);
    // Alignment refusals: zero size, not a power of two, above 64 KiB.
    GdMemory bad;
    CHECK(!q.allocate(0, 256, &bad) && !q.allocate(64, 3, &bad) && !q.allocate(64, 1ull << 17, &bad));
    // Unknown releases are counted and ignored.
    GdMemory stranger{ByteView(), 0};
    q.release(stranger);   // invalid: ignored
    alignas(4) uint8_t junk[8];
    GdMemory foreign{ByteView(junk, 8), 0x1234};
    q.release(foreign);
    CHECK(q.unknown_releases() == 1);
    // Every chunk block given back: the chunk goes back to the GTT.
    q.release(b);
    q.release(again);
    CHECK(q.chunks() == 0 && gtt.live.size() == 1);
    q.release(big);
    CHECK(q.dedicated() == 0 && gtt.live.empty());
    // The GTT is full: no block, nothing kept.
    gtt.fail = true;
    CHECK(!q.allocate(64, 256, &bad) && !q.allocate(3ull << 20, 256, &bad) && q.blocks() == 0);
    gtt.fail = false;
    // run(): the IB as one job with the queue's time-out, the ring's status kept.
    CHECK(q.run(0x1000, 16) && ring.last.gpu == 0x1000 && ring.last.words == 16 && ring.last_timeout == 1234);
    ring.status = RingSubmitStatus::kTimeout;
    CHECK(!q.run(0x1000, 16) && q.last_run() == RingSubmitStatus::kTimeout);
    ring.status = RingSubmitStatus::kOk;
    // Many small blocks fill a chunk's range table and open a second chunk.
    std::vector<GdMemory> many(kGdChunkRanges + 8);
    bool all = true;
    for (GdMemory& m : many) all &= q.allocate(256, 256, &m);
    CHECK(all && q.chunks() == 2);
    q.release_all();
    CHECK(q.chunks() == 0 && q.blocks() == 0 && gtt.live.empty());
  }
  CHECK(gtt.bad_releases == 0);
}

// --- end to end over the kernel gfx ring ---------------------------------------------------------------------------------------------

constexpr uint64_t kBarBytes = 0x100000;
constexpr uint64_t kWbGpu = 0x0000800000100000ull, kRingGpu = 0x0000800000200000ull;

ac::RingConfig ring_config() {
  ac::RingConfig c;
  c.type = ac::RingType::kGfx;
  c.wptr_64 = true;
  c.use_doorbell = true;
  c.doorbell_slot = 0x10;
  c.doorbell_64 = true;
  return c;
}

void test_kernel_ring() {
  RegisterModel mmio{"gc", kBarBytes};
  RegisterModel doorbells{"doorbells", 0x2000};
  FakeDriverTime time;
  std::vector<uint32_t> wb_words(ac::AmdCoreWriteback::kWords, 0), gfx_words(4096, 0);
  ac::AmdCoreMmio core{mmio, time};
  ac::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  ac::AmdCoreRing gfx{ring_config(), ArrayView<uint32_t>(gfx_words.data(), gfx_words.size()), kRingGpu, wb, core, &doorbells};
  FakeGtt gtt;
  FakeAmdNavi3xCp cp{mmio, doorbells, 0x10, ArrayView<uint32_t>(gfx_words.data(), gfx_words.size()),
                     ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu, gtt.pool.all_words(), kGpuBase};
  AmdNavi3xGc gc{mmio, reg::GcHeader::Gc1100};
  CHECK(gfx.init() == ac::RingError::kNone);
  gfx.set_ready(true);
  cp.set_rptr_slot(gfx.rptr_slot());
  drivertest::DmaArena allocator(1u << 20);
  AmdNavi3xKernelRings rings(gc, allocator, time);
  KernelQueueSlot slot;
  slot.type = ac::MesQueueType::kGfx;
  CHECK(rings.add_cp_ring(gfx, slot));
  const Optional<uint32_t> index = AmdNavi3xGdKernelRing::gfx_ring(rings);
  CHECK(index.has_value());
  if (!index) return;
  AmdNavi3xGdKernelRing job_ring(rings, index.value());
  AmdNavi3xGdRingQueue queue(gtt, job_ring);
  {
    AmdNavi3xGraphicsDevice d(g_alloc, navi31(), queue);
    CHECK(d.initialize());
    g::IShaderModule* vs = shader(d, g::ShaderStage::Vertex, kVs);
    g::IShaderModule* fs = shader(d, g::ShaderStage::Fragment, kFs);
    g::IPipeline* p = vs && fs ? d.create_graphics_pipeline(pipeline_desc(vs, fs)) : nullptr;
    g::ImageDesc id;
    id.extent = {32, 32};
    id.usage = g::kImageColorAttachment;
    g::IImage* target = d.create_image(id);
    g::IBuffer* vb = d.create_buffer(96, g::kBufferVertex);
    CHECK(p != nullptr && target != nullptr && vb != nullptr);
    g::ICommandBuffer* c = d.create_command_buffer();
    c->begin();
    g::RenderPassBegin pass;
    pass.color = target;
    c->begin_render_pass(pass);
    c->bind_pipeline(p);
    c->bind_vertex_buffer(vb);
    c->draw(3, 0);
    c->end_render_pass();
    const uint32_t ibs = cp.ibs, fences = cp.fences;
    CHECK(d.submit(c));
    if (d.failure() != GdFailure::None) printf("failure %s line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
    // The kernel job ran the device's IB: the CP followed it, the job fence and the device's end-of-pass counter were written.
    CHECK(cp.ibs == ibs + 1 && cp.fences >= fences + 2 && cp.bad == 0);
    CHECK(gtt.pool.word(d.scratch_address() + kGdBorderTableBytes) == 1);
    CHECK(rings.fences(index.value())->last_signalled() >= 1);
    // The engine stops: the job times out and the submit fails.
    cp.stalled = true;
    CHECK(!d.submit(c) && d.failure() == GdFailure::JobFailed && queue.last_run() == RingSubmitStatus::kTimeout);
    cp.stalled = false;
  }
  queue.release_all();
  CHECK(gtt.live.empty() && gtt.bad_releases == 0);
}

}  // namespace

int main() {
  test_initialize();
  test_resources();
  test_pipelines();
  test_submit();
  test_submit_failures();
  test_unit_compiler_abi();
  test_ring_queue();
  test_kernel_ring();
  if (g_failed == 0) printf("AmdNavi3xGraphicsDeviceTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
