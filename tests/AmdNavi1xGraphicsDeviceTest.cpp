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

// The Navi 1x 3D device (AmdNavi1xGraphicsDevice) over a fake queue: host memory at made-up GPU addresses, and a PM4 reader that keeps
// every register the IB writes and a snapshot of them at each draw. Checks the resources (pitches, alignment, the CPU pixel paths with
// their red/blue order), the shaders (GFX10 code in 256-byte aligned memory), the pipelines' registers (11.1 - 11.3, 11.14), the IB of
// a pass with its clear and draws (CB_COLOR0, the user SGPRs pointing at the constants and the descriptor table, the V#, T# and S# in
// the table, the draw packets), present(), and each refusal: images, shaders and pipelines the device does not offer, bad passes and
// draws, a texture unit left empty, running out of memory and a job that fails. Then AmdNavi1xGdRingQueue on the fake CP: GTT blocks,
// an IB run through the graphics ring and its fence, a dead engine that times out, and the refusals.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <memory>
#include <vector>
#include "FakeAmdNavi1xCp.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xWords.hpp"

using namespace hardware::amd_navi1x;
namespace g = graphics;
namespace ac = hardware::amd_core;
using navi1xtest::FakeAmdNavi1xCp;
using navi1xtest::FakeAmdNavi1xDevice;

namespace {

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  uint64_t live = 0;
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    ++live;
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override {
    if (!p) return;
    --live;
    free(p);
  }
};
TestAllocator g_alloc;

uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }

constexpr uint64_t kGpuBase = 0x0000008000000000ull;
constexpr uint64_t kPoolBytes = 32ull << 20;
constexpr uint8_t kSetShReg = 0x76, kSetContextReg = 0x69, kSetUconfigReg = 0x79, kSetUconfigRegIndex = 0x7A;
constexpr uint8_t kDrawIndexAuto = 0x2D, kDrawIndex2 = 0x27, kNumInstances = 0x2F, kAcquireMem = 0x58, kReleaseMem = 0x49, kEventWrite = 0x46;
constexpr uint32_t kZpassDone = 21;

struct Draw {
  uint8_t opcode = 0;
  uint32_t count = 0;
  uint32_t max_indices = 0;
  uint64_t address = 0;
  std::map<uint32_t, uint32_t> regs;
};

// --- the fake queue ---------------------------------------------------------------------------------------------------------------------

class FakeQueue final : public IAmdNavi1xGdQueue {
 public:
  FakeQueue() : pool_(kPoolBytes + 65536) {
    const uintptr_t raw = reinterpret_cast<uintptr_t>(pool_.data());
    base_ = pool_.data() + ((65536 - (raw & 65535)) & 65535);
  }
  bool allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) override {
    ++allocations;
    if (fail_allocations_after == 0) return false;
    if (fail_allocations_after > 0) --fail_allocations_after;
    const uint64_t at = (used_ + alignment - 1) & ~(alignment - 1);
    if (at + bytes > kPoolBytes) return false;
    used_ = at + bytes;
    for (uint64_t i = 0; i < bytes; ++i) base_[at + i] = 0;
    out->cpu = ByteView(base_ + at, bytes);
    out->gpu = kGpuBase + at;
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
    regs.clear();
    draws.clear();
    opcodes.clear();
    parse_ok = true;
    const uint32_t* w = words(address, dwords);
    if (w == nullptr) {
      parse_ok = false;
      return false;
    }
    ib.assign(w, w + dwords);
    uint32_t i = 0;
    while (i < dwords) {
      const uint32_t h = w[i];
      if (h >> 30 != 3) {
        parse_ok = false;
        break;
      }
      const uint8_t op = (h >> 8) & 0xFF;
      const uint32_t n = ((h >> 16) & 0x3FFF) + 1;   // payload words
      if (i + 1 + n > dwords) {
        parse_ok = false;
        break;
      }
      const uint32_t* p = w + i + 1;
      opcodes.push_back(op);
      if (op == kSetShReg || op == kSetContextReg || op == kSetUconfigReg) {
        const uint32_t base = op == kSetShReg ? 0xB000 : op == kSetContextReg ? 0x28000 : 0x30000;
        for (uint32_t k = 1; k < n; ++k) regs[base + 4 * (p[0] + k - 1)] = p[k];
      } else if (op == kSetUconfigRegIndex) {
        regs[0x30000 + 4 * (p[0] & 0xFFFF)] = p[1];
      } else if (op == kDrawIndexAuto) {
        draws.push_back(Draw{op, p[0], 0, 0, regs});
        count_samples(p[0]);
      } else if (op == kDrawIndex2) {
        draws.push_back(Draw{op, p[3], p[0], uint64_t{p[1]} | uint64_t{p[2]} << 32, regs});
        count_samples(p[3]);
      } else if (op == kEventWrite && n >= 3 && (p[0] & 0x3F) == kZpassDone) {
        // ZPASS_DONE (11.13): every enabled backend writes its running count with bit 63 at its 16-byte pair.
        ++zpass_events;
        const uint64_t address = uint64_t{p[1]} | uint64_t{p[2]} << 32;
        for (uint32_t rb = 0; zpass_writes && rb < 32; ++rb) {
          if (((rb_mask >> rb) & 1) == 0) continue;
          uint8_t* at = cpu(address + 16ull * rb);
          const uint64_t value = rb_count[rb] | 1ull << 63;
          if (at != nullptr) memcpy(at, &value, 8);
        }
      }
      i += 1 + n;
    }
    return !fail_run;
  }

  // The occlusion counters of the model: while DB_COUNT_CONTROL.ZPASS_ENABLE is set, a draw of n vertices adds n x (rb + 1) to backend
  // rb's count (so a query's sum over 16 backends is 136 per vertex).
  void count_samples(uint32_t vertices) {
    const auto it = regs.find(st::kDbCountControl);
    if (it == regs.end() || st::kDbCountControl_ZpassEnable.take(it->second) == 0) return;
    for (uint32_t rb = 0; rb < 32; ++rb) rb_count[rb] += ((rb_mask >> rb) & 1) != 0 ? uint64_t{vertices} * (rb + 1) : 0;
  }

  uint8_t* cpu(uint64_t gpu) {
    if (gpu < kGpuBase || gpu >= kGpuBase + kPoolBytes) return nullptr;
    return base_ + (gpu - kGpuBase);
  }
  const uint32_t* words(uint64_t gpu, uint64_t count) {
    if ((gpu & 3) != 0 || gpu < kGpuBase || gpu + 4 * count > kGpuBase + kPoolBytes) return nullptr;
    return reinterpret_cast<const uint32_t*>(cpu(gpu));
  }
  uint32_t word(uint64_t gpu) {
    const uint32_t* w = words(gpu, 1);
    return w != nullptr ? *w : 0xDEADBEEFu;
  }

  std::map<uint64_t, uint64_t> live;
  std::map<uint32_t, uint32_t> regs;
  std::vector<Draw> draws;
  std::vector<uint8_t> opcodes;
  std::vector<uint32_t> ib;
  int64_t fail_allocations_after = -1;
  uint32_t rb_mask = 0xFFFF;
  uint64_t rb_count[32] = {};
  bool zpass_writes = true;
  uint32_t zpass_events = 0;
  bool fail_run = false;
  bool parse_ok = true;
  uint32_t runs = 0, allocations = 0, bad_releases = 0;

 private:
  std::vector<uint8_t> pool_;
  uint8_t* base_ = nullptr;
  uint64_t used_ = 0;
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

GdChip navi10() {
  GdChip chip;
  chip.info = &chip_info(Chip::kNavi10);
  chip.config.active_rbs = 16;
  chip.config.rb_bitmap = 0xFFFF;
  for (uint32_t se = 0; se < 2; ++se)
    for (uint32_t sa = 0; sa < 2; ++sa) chip.config.cu_bitmap[se][sa] = 0x3FF;   // 10 CUs an array
  chip.config.active_cus = 40;
  chip.me_feature_version = 30;
  return chip;
}

constexpr const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\n"
    "  0: MOV OUT[0], IN[0]\n  1: MUL OUT[1], IN[1], CONST[0]\n  2: END\n";
constexpr const char* kFs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";
constexpr const char* kMrtFs =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\n  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[0]\n  2: END\n";
constexpr const char* kFlatFs = "FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";
constexpr const char* kTexFs =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
    "  0: TEX OUT[0], IN[0], SAMP[0], 2D\n  1: END\n";

g::IShaderModule* shader(AmdNavi1xGraphicsDevice& d, g::ShaderStage stage, const char* text) {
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

uint32_t reg(ArrayView<const RegisterValue> list, uint32_t offset, bool* found = nullptr) {
  for (const RegisterValue& v : list) {
    if (v.offset == offset) {
      if (found) *found = true;
      return v.value;
    }
  }
  if (found) *found = false;
  return 0xDEADBEEFu;
}

bool has(const std::map<uint32_t, uint32_t>& regs, uint32_t offset, uint32_t value) {
  const auto it = regs.find(offset);
  return it != regs.end() && it->second == value;
}

uint64_t user_address(const std::map<uint32_t, uint32_t>& regs, uint32_t user0, uint32_t index) {
  const auto lo = regs.find(user0 + 4 * index), hi = regs.find(user0 + 4 * (index + 1));
  if (lo == regs.end() || hi == regs.end()) return 0;
  return uint64_t{lo->second} | uint64_t{hi->second} << 32;
}

// --- tests ---------------------------------------------------------------------------------------------------------------------------

void test_initialize() {
  FakeQueue q;
  {
    // No table entry, no render backends: refused, nothing kept.
    GdChip none;
    AmdNavi1xGraphicsDevice d(g_alloc, none, q);
    CHECK(!d.initialize() && !d.ready());
    GdChip no_rbs = navi10();
    no_rbs.config.active_rbs = 0;
    AmdNavi1xGraphicsDevice d2(g_alloc, no_rbs, q);
    CHECK(!d2.initialize());
    CHECK(d.create_buffer(64, g::kBufferVertex) == nullptr && d.create_command_buffer() == nullptr);
  }
  CHECK(q.live.empty());
  {
    // Out of memory at every step of initialize: refused, and what it took is given back.
    for (int64_t n = 0; n < 3; ++n) {   // the scratch block and the two clear shaders
      FakeQueue fq;
      fq.fail_allocations_after = n;
      AmdNavi1xGraphicsDevice d(g_alloc, navi10(), fq);
      CHECK(!d.initialize());
      CHECK(fq.live.empty());
    }
  }
  AmdNavi1xGraphicsDevice d(g_alloc, navi10(), q);
  CHECK(d.initialize() && d.ready());
  CHECK(d.initialize());   // twice is fine
  const g::DeviceInfo info = d.info();
  CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu);
  CHECK((info.features & g::kFeatureBlendState) && (info.features & g::kFeatureLines) && (info.features & g::kFeatureAddressModes));
  CHECK((info.features & g::kFeatureInstancing) == 0 && (info.features & g::kFeatureMultisample) == 0);
  CHECK(info.max_push_constant_bytes == kGdPushConstantBytes && info.limits.color_targets == 8 && info.limits.texture_units == 16);
  CHECK((info.features & g::kFeatureMultipleTargets) && (info.features & g::kFeatureIndependentBlend));
  CHECK(info.blend_constant && d.buffers_in_place() && d.max_image_dimension() == 16384);
  CHECK(info.limits.stencil && info.limits.depth_bias && (info.features2 & g::kFeature2RasterizerState) != 0);
  CHECK(d.scratch_address() != 0 && d.scratch_address() % 256 == 0);
}

void test_images() {
  FakeQueue q;
  AmdNavi1xGraphicsDevice d(g_alloc, navi10(), q);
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
  std::vector<uint32_t> pixels(64 * 2);
  for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0x80000000u | i << 16 | 0x0300 | (0xFF - i);
  CHECK(rgba->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  const uint32_t* mem = q.words(d.gpu_address(rgba), 128);
  CHECK(mem != nullptr && mem[0] == (0x80000000u | 0x0300 | 0xFF << 16) && mem[65] == (0x80000000u | 0x0300 | (0xFF - 65) << 16 | 65));
  std::vector<uint32_t> back(64 * 2, 0);
  CHECK(rgba->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == pixels);
  // write_rect into the pitched image.
  const uint32_t rect[4] = {0xFF112233u, 0xFF445566u, 0xFF778899u, 0xFFAABBCCu};
  CHECK(bgra->write_rect(g::Rect2D{98, 28, 2, 2}, ArrayView<const uint32_t>(rect, 4), 2));
  const uint32_t* bmem = q.words(d.gpu_address(bgra), 128 * 30);
  CHECK(bmem[28 * 128 + 98] == 0xFF112233u && bmem[29 * 128 + 99] == 0xFFAABBCCu);
  // Out of bounds, a short source, a negative origin, a pitch below the width, the wrong pixel count.
  CHECK(!bgra->write_rect(g::Rect2D{99, 28, 2, 2}, ArrayView<const uint32_t>(rect, 4), 2));
  CHECK(!bgra->write_rect(g::Rect2D{0, 0, 2, 2}, ArrayView<const uint32_t>(rect, 3), 2));
  CHECK(!bgra->write_rect(g::Rect2D{-1, 0, 2, 2}, ArrayView<const uint32_t>(rect, 4), 2));
  CHECK(!bgra->write_rect(g::Rect2D{0, 0, 2, 2}, ArrayView<const uint32_t>(rect, 4), 1));
  CHECK(!bgra->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  // Depth: 64KB_Z_X blocks of 128 x 128, 64 KiB aligned, no CPU access.
  g::ImageDesc depth;
  depth.extent = {100, 30};
  depth.format = g::Format::D32Float;
  depth.usage = g::kImageDepthAttachment;
  g::IImage* z = d.create_image(depth);
  CHECK(z != nullptr && d.image_pitch(z) == 128 && d.gpu_address(z) % 65536 == 0 && q.live[d.gpu_address(z)] == 128 * 128 * 4);
  CHECK(!z->write_pixels(ArrayView<const uint32_t>(pixels.data(), 100 * 30 > pixels.size() ? pixels.size() : 3000)));
  // With a stencil plane: the depth plane, then 256 x 256 blocks of 1-byte stencil (100 x 30 is one block); a colour image with a
  // stencil plane is refused.
  depth.stencil = true;
  g::IImage* zs = d.create_image(depth);
  CHECK(zs != nullptr && d.gpu_address(zs) % 65536 == 0 && q.live[d.gpu_address(zs)] == 128 * 128 * 4 + 256 * 256);
  g::ImageDesc wide = depth;
  wide.extent = {300, 129};   // depth 384 x 256 texels, stencil 512 x 256 bytes
  g::IImage* zs2 = d.create_image(wide);
  CHECK(zs2 != nullptr && q.live[d.gpu_address(zs2)] == 384ull * 256 * 4 + 512ull * 256);
  g::ImageDesc colour_stencil = desc;
  colour_stencil.stencil = true;
  CHECK(d.create_image(colour_stencil) == nullptr);
  d.destroy_image(zs);
  d.destroy_image(zs2);
  depth.stencil = false;
  depth.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(d.create_image(depth) == nullptr);
  // What the device does not offer: other formats, samples, levels, layers, sizes.
  g::ImageDesc bad = desc;
  bad.format = g::Format::R32G32B32A32Float;
  CHECK(d.create_image(bad) == nullptr);
  bad = desc;
  bad.samples = 4;
  CHECK(d.create_image(bad) == nullptr);
  bad = desc;
  bad.mip_levels = 2;
  CHECK(d.create_image(bad) == nullptr);
  bad = desc;
  bad.layers = 2;
  CHECK(d.create_image(bad) == nullptr);
  bad = desc;
  bad.extent = {16385, 1};
  CHECK(d.create_image(bad) == nullptr);
  bad.extent = {0, 1};
  CHECK(d.create_image(bad) == nullptr);
  bad = desc;
  bad.usage = g::kImageDepthAttachment;
  CHECK(d.create_image(bad) == nullptr);
  // Buffers: in place, 256-byte aligned; unsupported usage and size 0 refused.
  g::IBuffer* b = d.create_buffer(10, g::kBufferVertex);
  CHECK(b != nullptr && b->size() == 10 && b->map().size() == 10 && d.gpu_address(b) % 256 == 0);
  CHECK(d.create_buffer(0, g::kBufferVertex) == nullptr && d.create_buffer(16, 0x80000000u) == nullptr);
  q.fail_allocations_after = 0;
  CHECK(d.create_buffer(16, g::kBufferVertex) == nullptr && d.create_image(desc) == nullptr);
  q.fail_allocations_after = -1;
  const size_t before = q.live.size();
  d.destroy_buffer(b);
  d.destroy_image(z);
  d.destroy_image(z);   // twice: ignored
  CHECK(q.live.size() == before - 2 && q.bad_releases == 0);
}

void test_shaders_and_pipelines() {
  FakeQueue q;
  AmdNavi1xGraphicsDevice d(g_alloc, navi10(), q);
  CHECK(d.initialize());
  g::IShaderModule* vs = shader(d, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(d, g::ShaderStage::Fragment, kFs);
  CHECK(vs != nullptr && fs != nullptr);
  if (!vs || !fs) {
    printf("shader: %s\n", d.last_shader_message());
    return;
  }
  CHECK(d.gpu_address(vs) % 256 == 0 && d.gpu_address(fs) % 256 == 0 && d.gpu_address(vs) != d.gpu_address(fs));
  // The code is the backend's GFX10 code: not empty, ending with s_endpgm (0xBF810000) somewhere in it.
  const uint32_t* code = q.words(d.gpu_address(fs), 64);
  bool endpgm = false;
  for (uint32_t i = 0; i < 64 && code; ++i) endpgm |= code[i] == 0xBF810000u;
  CHECK(endpgm);
  // Refusals: no text, a stage the device does not have, text that does not parse.
  g::ShaderModuleDesc none;
  none.stage = g::ShaderStage::Vertex;
  CHECK(d.create_shader_module(none) == nullptr);
  CHECK(shader(d, g::ShaderStage::Geometry, kVs) == nullptr);
  CHECK(shader(d, g::ShaderStage::Vertex, "VERT\nBOGUS\n") == nullptr && d.last_shader_message()[0] != 0);

  g::IPipeline* p = d.create_graphics_pipeline(pipeline_desc(vs, fs));
  CHECK(p != nullptr);
  if (!p) return;
  const ArrayView<const RegisterValue> r = d.pipeline_registers(p);
  bool found = false;
  CHECK(reg(r, st::kVgtShaderStagesEn, &found) == st::kVgtShaderStagesEn_MaxPrimgrpInWave.place(2) && found);   // legacy: VS only, no NGG
  CHECK(reg(r, st::kSpiShaderPgmLoVs) == static_cast<uint32_t>(d.gpu_address(vs) >> 8));
  CHECK(reg(r, st::kSpiShaderPgmLoVs + 4) == static_cast<uint32_t>(d.gpu_address(vs) >> 40));
  CHECK(reg(r, st::kSpiShaderPgmLoPs) == static_cast<uint32_t>(d.gpu_address(fs) >> 8));
  // One parameter export (GENERIC[0]): VS_EXPORT_COUNT 0, PC export on; the position as four components.
  CHECK(reg(r, st::kSpiVsOutConfig) == 0);
  CHECK(reg(r, st::kSpiShaderPosFormat) == 4);
  // PS input 0 reads parameter 0, interpolated; one interpolant; the backend's input enable and colour format.
  CHECK(reg(r, st::kSpiPsInputCntl0, &found) == 0 && found);
  CHECK(reg(r, st::kSpiPsInControl) == 1);
  CHECK(reg(r, st::kSpiPsInputEna) != 0 && reg(r, st::kSpiPsInputEna) == reg(r, st::kSpiPsInputAddr));
  CHECK(reg(r, st::kSpiShaderColFormat) != 0 && (reg(r, st::kSpiShaderColFormat) >> 4) == 0);
  CHECK(st::kDbShaderControl_ZOrder.take(reg(r, st::kDbShaderControl)) == st::en::ZOrder::kEarlyZThenLateZ);
  CHECK(st::kDbShaderControl_KillEnable.take(reg(r, st::kDbShaderControl)) == 0);
  // The late allocation of the legacy VS and GE_PC_ALLOC are there; RSRC1 and RSRC2 of both stages.
  reg(r, st::kSpiShaderLateAllocVs, &found);
  CHECK(found);
  reg(r, st::kGePcAlloc, &found);
  CHECK(found);
  reg(r, st::kSpiShaderPgmLoVs + 8, &found);   // RSRC3 is elsewhere; LO + 8 is RSRC1 of the VS
  CHECK(found);
  // Blend off by default: CB_BLEND0_CONTROL without ENABLE; the colour mask of target 0 is RGBA.
  CHECK((reg(r, st::kCbBlend0Control) >> 30 & 1) == 0);
  CHECK(reg(r, st::kCbTargetMask) == 0xF && reg(r, st::kCbShaderMask) == 0xF);

  // A flat input: FLAT_SHADE set on the input's control word.
  g::IShaderModule* flat = shader(d, g::ShaderStage::Fragment, kFlatFs);
  CHECK(flat != nullptr);
  g::IPipeline* pf = flat ? d.create_graphics_pipeline(pipeline_desc(vs, flat)) : nullptr;
  CHECK(pf != nullptr && st::kSpiPsInputCntl0_FlatShade.take(reg(d.pipeline_registers(pf), st::kSpiPsInputCntl0)) == 1);

  // Alpha blending and a custom blend with the constant colour.
  g::GraphicsPipelineDesc blended = pipeline_desc(vs, fs);
  blended.alpha_blend = true;
  g::IPipeline* pb = d.create_graphics_pipeline(blended);
  CHECK(pb != nullptr && (reg(d.pipeline_registers(pb), st::kCbBlend0Control) >> 30 & 1) == 1);
  blended.alpha_blend = false;
  blended.blend.custom = true;
  blended.blend.enable = true;
  blended.blend.src_color = g::BlendFactor::ConstantColor;
  blended.blend.constant[0] = 0.5f;
  blended.blend.write_mask = 0x3;
  g::IPipeline* pc = d.create_graphics_pipeline(blended);
  CHECK(pc != nullptr && reg(d.pipeline_registers(pc), st::kCbBlendRed) == fbits(0.5f) && reg(d.pipeline_registers(pc), st::kCbTargetMask) == 0x3);

  // A depth test.
  g::GraphicsPipelineDesc deep = pipeline_desc(vs, fs);
  deep.depth_test = true;
  deep.depth_write = true;
  deep.depth_compare = g::CompareOp::Less;
  g::IPipeline* pd = d.create_graphics_pipeline(deep);
  CHECK(pd != nullptr);
  if (pd) {
    const uint32_t dsc = reg(d.pipeline_registers(pd), st::kDbDepthControl);
    CHECK(st::kDbDepthControl_ZEnable.take(dsc) == 1 && st::kDbDepthControl_ZWriteEnable.take(dsc) == 1 && st::kDbDepthControl_Zfunc.take(dsc) == 1);
  }

  // The stencil test: one state for both faces (BACKFACE_ENABLE 0, the _BF fields repeat the front face), each interface op as its
  // 11.14 code, the reference masks with STENCILOPVAL 1.
  {
    struct OpCase {
      g::StencilOp op;
      uint32_t code;
    };
    const OpCase ops[] = {{g::StencilOp::Keep, 0}, {g::StencilOp::Zero, 1}, {g::StencilOp::Replace, 3}, {g::StencilOp::IncrementClamp, 5},
                          {g::StencilOp::DecrementClamp, 6}, {g::StencilOp::Invert, 7}, {g::StencilOp::IncrementWrap, 8},
                          {g::StencilOp::DecrementWrap, 9}};
    for (uint32_t i = 0; i < 8; ++i) {
      g::GraphicsPipelineDesc sd = pipeline_desc(vs, fs);
      sd.stencil.enable = true;
      sd.stencil.compare = static_cast<g::CompareOp>(i);
      sd.stencil.fail_op = ops[i].op;
      sd.stencil.depth_fail_op = ops[(i + 1) % 8].op;
      sd.stencil.pass_op = ops[(i + 2) % 8].op;
      sd.stencil.reference = static_cast<uint8_t>(0x10 + i);
      sd.stencil.compare_mask = 0x7F;
      sd.stencil.write_mask = 0x0F;
      g::IPipeline* ps = d.create_graphics_pipeline(sd);
      CHECK(ps != nullptr);
      if (!ps) continue;
      const ArrayView<const RegisterValue> sr = d.pipeline_registers(ps);
      const uint32_t dc = reg(sr, st::kDbDepthControl), sc = reg(sr, st::kDbStencilControl);
      CHECK(st::kDbDepthControl_StencilEnable.take(dc) == 1 && st::kDbDepthControl_BackfaceEnable.take(dc) == 0);
      CHECK(st::kDbDepthControl_Stencilfunc.take(dc) == i && st::kDbDepthControl_StencilfuncBf.take(dc) == i);
      CHECK(st::kDbDepthControl_ZEnable.take(dc) == 0);
      CHECK(st::kDbStencilControl_Stencilfail.take(sc) == ops[i].code && st::kDbStencilControl_Stencilzfail.take(sc) == ops[(i + 1) % 8].code &&
            st::kDbStencilControl_Stencilzpass.take(sc) == ops[(i + 2) % 8].code);
      CHECK(st::kDbStencilControl_StencilfailBf.take(sc) == ops[i].code && st::kDbStencilControl_StencilzpassBf.take(sc) == ops[(i + 2) % 8].code);
      const uint32_t want = (0x10 + i) | 0x7F << 8 | 0x0F << 16 | 1u << 24;
      CHECK(reg(sr, st::kDbStencilrefmask) == want && reg(sr, st::kDbStencilrefmaskBf) == want);
      d.destroy_pipeline(ps);
    }
    // Without the test: STENCIL_ENABLE 0.
    CHECK(st::kDbDepthControl_StencilEnable.take(reg(d.pipeline_registers(p), st::kDbDepthControl)) == 0);
  }

  // kFeature2RasterizerState. Separate back-face stencil: BACKFACE_ENABLE, the _BF fields from back_stencil.
  {
    g::GraphicsPipelineDesc sd = pipeline_desc(vs, fs);
    sd.stencil.enable = true;
    sd.stencil.compare = g::CompareOp::Less;
    sd.stencil.pass_op = g::StencilOp::Invert;
    sd.stencil.reference = 1;
    sd.separate_back_stencil = true;
    sd.back_stencil.compare = g::CompareOp::Greater;
    sd.back_stencil.fail_op = g::StencilOp::DecrementWrap;
    sd.back_stencil.pass_op = g::StencilOp::Zero;
    sd.back_stencil.reference = 9;
    sd.back_stencil.compare_mask = 0x3;
    sd.back_stencil.write_mask = 0xC0;
    g::IPipeline* ps = d.create_graphics_pipeline(sd);
    CHECK(ps != nullptr);
    if (ps) {
      const ArrayView<const RegisterValue> sr = d.pipeline_registers(ps);
      const uint32_t dc = reg(sr, st::kDbDepthControl), sc = reg(sr, st::kDbStencilControl);
      CHECK(st::kDbDepthControl_BackfaceEnable.take(dc) == 1 && st::kDbDepthControl_Stencilfunc.take(dc) == 1 &&
            st::kDbDepthControl_StencilfuncBf.take(dc) == 4);
      CHECK(st::kDbStencilControl_Stencilzpass.take(sc) == 7 && st::kDbStencilControl_StencilfailBf.take(sc) == 9 &&
            st::kDbStencilControl_StencilzpassBf.take(sc) == 1 && st::kDbStencilControl_StencilzfailBf.take(sc) == 0);
      CHECK(reg(sr, st::kDbStencilrefmask) == (1 | 0xFF << 8 | 0xFF << 16 | 1u << 24));
      CHECK(reg(sr, st::kDbStencilrefmaskBf) == (9 | 0x3 << 8 | 0xC0 << 16 | 1u << 24));
    }
    // Without the stencil test the back state does nothing.
    sd.stencil.enable = false;
    g::IPipeline* pn = d.create_graphics_pipeline(sd);
    CHECK(pn && st::kDbDepthControl_BackfaceEnable.take(reg(d.pipeline_registers(pn), st::kDbDepthControl)) == 0);
    // A back state with an op that does not exist.
    sd.stencil.enable = true;
    sd.back_stencil.depth_fail_op = static_cast<g::StencilOp>(9);
    CHECK(d.create_graphics_pipeline(sd) == nullptr);
  }
  // Wireframe: POLY_MODE dual with both faces as lines, KEEP_TOGETHER; solid: no polygon mode. No depth clip: ZCLIP_NEAR/FAR_DISABLE.
  {
    const uint32_t solid = reg(d.pipeline_registers(p), st::kPaSuScModeCntl);
    CHECK(st::kPaSuScModeCntl_PolyMode.take(solid) == 0 && st::kPaSuScModeCntl_PolyOffsetFrontEnable.take(solid) == 0);
    CHECK(st::kPaClClipCntl_ZclipNearDisable.take(reg(d.pipeline_registers(p), st::kPaClClipCntl)) == 0);
    reg(d.pipeline_registers(p), st::kPaSuPolyOffsetFrontScale, &found);
    CHECK(!found);   // no bias: the offset registers are not written
    g::GraphicsPipelineDesc wd = pipeline_desc(vs, fs);
    wd.fill_mode = g::FillMode::Wireframe;
    wd.depth_clip = false;
    g::IPipeline* pw = d.create_graphics_pipeline(wd);
    CHECK(pw != nullptr);
    if (pw) {
      const uint32_t su = reg(d.pipeline_registers(pw), st::kPaSuScModeCntl), cl = reg(d.pipeline_registers(pw), st::kPaClClipCntl);
      CHECK(st::kPaSuScModeCntl_PolyMode.take(su) == 1 && st::kPaSuScModeCntl_PolymodeFrontPtype.take(su) == 1 &&
            st::kPaSuScModeCntl_PolymodeBackPtype.take(su) == 1 && st::kPaSuScModeCntl_KeepTogetherEnable.take(su) == 1);
      CHECK(st::kPaClClipCntl_ZclipNearDisable.take(cl) == 1 && st::kPaClClipCntl_ZclipFarDisable.take(cl) == 1);
    }
    // The point and separate fill modes are test_raster_modes'; a fill mode that does not exist is refused.
    wd.fill_mode = static_cast<g::FillMode>(g::kFillModeCount);
    CHECK(d.create_graphics_pipeline(wd) == nullptr);
  }
  // Depth bias. Direct3D's (DepthBias): triangles of both faces, not lines or points; the float unit (DB_IS_FLOAT_FMT, -23 bits),
  // the constant as it is, the slope x 16, the clamp.
  {
    g::GraphicsPipelineDesc bd = pipeline_desc(vs, fs);
    bd.depth_bias.constant = 2.0f;
    bd.depth_bias.slope = 0.5f;
    bd.depth_bias.clamp = -0.25f;
    g::IPipeline* pb3 = d.create_graphics_pipeline(bd);
    CHECK(pb3 != nullptr);
    if (pb3) {
      const ArrayView<const RegisterValue> br = d.pipeline_registers(pb3);
      const uint32_t su = reg(br, st::kPaSuScModeCntl);
      CHECK(st::kPaSuScModeCntl_PolyOffsetFrontEnable.take(su) == 1 && st::kPaSuScModeCntl_PolyOffsetBackEnable.take(su) == 1 &&
            st::kPaSuScModeCntl_PolyOffsetParaEnable.take(su) == 0);
      CHECK(reg(br, st::kPaSuPolyOffsetFrontOffset) == fbits(2.0f) && reg(br, st::kPaSuPolyOffsetBackOffset) == fbits(2.0f));
      CHECK(reg(br, st::kPaSuPolyOffsetFrontScale) == fbits(8.0f) && reg(br, st::kPaSuPolyOffsetBackScale) == fbits(8.0f));
      CHECK(reg(br, st::kPaSuPolyOffsetClamp) == fbits(-0.25f));
      CHECK(reg(br, st::kPaSuPolyOffsetDbFmtCntl) == (0xE9u | 1u << 8));   // -23, float
    }
    // The 24-bit normalised unit: units x 2, -24 bits, not float; the 16-bit one: units x 4, -16.
    bd.depth_bias.unorm_bits = 24;
    g::IPipeline* p24 = d.create_graphics_pipeline(bd);
    CHECK(p24 && reg(d.pipeline_registers(p24), st::kPaSuPolyOffsetFrontOffset) == fbits(4.0f) &&
          reg(d.pipeline_registers(p24), st::kPaSuPolyOffsetDbFmtCntl) == 0xE8u);
    bd.depth_bias.unorm_bits = 16;
    g::IPipeline* p16 = d.create_graphics_pipeline(bd);
    CHECK(p16 && reg(d.pipeline_registers(p16), st::kPaSuPolyOffsetFrontOffset) == fbits(8.0f) &&
          reg(d.pipeline_registers(p16), st::kPaSuPolyOffsetDbFmtCntl) == 0xF0u);
    bd.depth_bias.unorm_bits = 32;   // no such format
    CHECK(d.create_graphics_pipeline(bd) == nullptr);
    bd.depth_bias.unorm_bits = 0;
    bd.depth_bias.constant = __builtin_nanf("");
    CHECK(d.create_graphics_pipeline(bd) == nullptr);
    // A bias of -0 is none.
    bd.depth_bias.constant = -0.0f;
    bd.depth_bias.slope = 0.0f;
    g::IPipeline* pz = d.create_graphics_pipeline(bd);
    CHECK(pz && st::kPaSuScModeCntl_PolyOffsetFrontEnable.take(reg(d.pipeline_registers(pz), st::kPaSuScModeCntl)) == 0);
    // glPolygonOffset's (DeviceLimits::depth_bias): the named primitives, lines and points together, no clamp.
    g::GraphicsPipelineDesc gd = pipeline_desc(vs, fs);
    gd.depth_bias_slope = 1.0f;
    gd.depth_bias_units = 3.0f;
    gd.depth_bias_modes = 1 | 2 | 4;
    g::IPipeline* pg = d.create_graphics_pipeline(gd);
    CHECK(pg != nullptr);
    if (pg) {
      const ArrayView<const RegisterValue> gr = d.pipeline_registers(pg);
      const uint32_t su = reg(gr, st::kPaSuScModeCntl);
      CHECK(st::kPaSuScModeCntl_PolyOffsetFrontEnable.take(su) == 1 && st::kPaSuScModeCntl_PolyOffsetParaEnable.take(su) == 1);
      CHECK(reg(gr, st::kPaSuPolyOffsetFrontOffset) == fbits(3.0f) && reg(gr, st::kPaSuPolyOffsetFrontScale) == fbits(16.0f) &&
            reg(gr, st::kPaSuPolyOffsetClamp) == 0);
    }
    gd.depth_bias_modes = 2 | 4;   // lines and points only
    g::IPipeline* plp = d.create_graphics_pipeline(gd);
    CHECK(plp && st::kPaSuScModeCntl_PolyOffsetFrontEnable.take(reg(d.pipeline_registers(plp), st::kPaSuScModeCntl)) == 0 &&
          st::kPaSuScModeCntl_PolyOffsetParaEnable.take(reg(d.pipeline_registers(plp), st::kPaSuScModeCntl)) == 1);
    // Lines without points: one enable for both, so the pipeline keeps a variant per topology (test_raster_modes draws them).
    gd.depth_bias_modes = 1 | 2;
    g::IPipeline* pl = d.create_graphics_pipeline(gd);
    CHECK(pl && st::kPaSuScModeCntl_PolyOffsetFrontEnable.take(reg(d.pipeline_registers(pl), st::kPaSuScModeCntl)) == 1);
    gd.depth_bias_modes = 8;
    CHECK(d.create_graphics_pipeline(gd) == nullptr);
    gd.depth_bias_modes = 1;
    gd.depth_bias.slope = 1.0f;    // both biases at once
    CHECK(d.create_graphics_pipeline(gd) == nullptr);
  }

  // What the device refuses.
  g::GraphicsPipelineDesc bad = pipeline_desc(vs, fs);
  bad.stencil.enable = true;
  bad.stencil.pass_op = static_cast<g::StencilOp>(8);   // not an op
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad.stencil.pass_op = g::StencilOp::Keep;
  bad.stencil.compare = static_cast<g::CompareOp>(8);
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = pipeline_desc(vs, fs);
  bad.multisample = true;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = pipeline_desc(vs, fs);
  bad.attribute_count = 1;   // IN[1] has no attribute
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = pipeline_desc(vs, fs);
  bad.attributes[1].format = static_cast<g::VertexFormat>(g::kVertexFormatCount);   // not a format
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = pipeline_desc(vs, fs);
  bad.attributes[1].format = g::VertexFormat::Uint16x2;
  bad.attributes[1].offset = 17;   // not a whole component
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad.attributes[1].offset = 18;
  CHECK(d.create_graphics_pipeline(bad) != nullptr);
  bad.vertex_stride = 30;          // a stride that is not a whole dword for a 32-bit attribute 0
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = pipeline_desc(vs, fs);
  bad.attributes[1].per_instance = true;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = pipeline_desc(fs, vs);   // stages swapped
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = pipeline_desc(vs, fs);
  bad.color_target_count = 9;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad.color_target_count = 0;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  bad = pipeline_desc(vs, fs);
  bad.vertex_stride = 0x4000;
  CHECK(d.create_graphics_pipeline(bad) == nullptr);
  g::IShaderModule* tex = shader(d, g::ShaderStage::Fragment, kTexFs);
  CHECK(tex != nullptr);
  bad = pipeline_desc(vs, tex);
  bad.texture_count = 0;   // the shader samples unit 0
  CHECK(tex == nullptr || d.create_graphics_pipeline(bad) == nullptr);
  bad.texture_count = 1;
  CHECK(tex == nullptr || d.create_graphics_pipeline(bad) != nullptr);
  d.destroy_pipeline(p);
  CHECK(d.pipeline_registers(p).empty());
  d.destroy_shader_module(vs);
  CHECK(d.gpu_address(vs) == 0);
}

struct Scene {
  explicit Scene(FakeQueue& queue) : q(queue), d(g_alloc, navi10(), queue) {
    ok = d.initialize();
    vs = shader(d, g::ShaderStage::Vertex, kVs);
    fs = shader(d, g::ShaderStage::Fragment, kFs);
    p = vs && fs ? d.create_graphics_pipeline(pipeline_desc(vs, fs)) : nullptr;
    g::ImageDesc desc;
    desc.extent = {64, 32};
    desc.usage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
    target = d.create_image(desc);
    vertices = d.create_buffer(32 * 6, g::kBufferVertex);
    indices = d.create_buffer(6 * 2, g::kBufferIndex);
    cmd = d.create_command_buffer();
    ok = ok && p && target && vertices && indices && cmd;
  }
  FakeQueue& q;
  AmdNavi1xGraphicsDevice d;
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* fs = nullptr;
  g::IPipeline* p = nullptr;
  g::IImage* target = nullptr;
  g::IBuffer* vertices = nullptr;
  g::IBuffer* indices = nullptr;
  g::ICommandBuffer* cmd = nullptr;
  bool ok = false;
};

void test_submit() {
  FakeQueue q;
  Scene s(q);
  CHECK(s.ok);
  if (!s.ok) return;
  AmdNavi1xGraphicsDevice& d = s.d;
  const float constants[4] = {1.0f, 0.5f, 0.25f, 1.0f};
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.clear_color = true;
  pass.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->bind_pipeline(s.p);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->push_constants(constants, sizeof(constants));
  s.cmd->draw(3, 2, 1, 0);
  s.cmd->bind_index_buffer(s.indices, g::IndexType::Uint16, 0);
  s.cmd->draw_indexed(3, 1, 1, 1, 0);
  s.cmd->end_render_pass();
  CHECK(s.cmd->end());
  CHECK(d.submit(s.cmd));
  if (d.failure() != GdFailure::None) printf("failure %s at line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
  CHECK(q.parse_ok && q.runs == 1 && d.jobs_run() == 1);
  CHECK(d.last_job().passes == 1 && d.last_job().draws == 2 && d.last_job().clears == 1 && d.last_job().ib_dwords == q.ib.size());
  CHECK(d.last_ib().size() == q.ib.size());
  // The IB starts with the 10.4 cache flush and ends with the pass's barrier (a RELEASE_MEM and its wait).
  CHECK(!q.opcodes.empty() && q.opcodes[0] == kAcquireMem);
  bool release = false;
  for (const uint8_t op : q.opcodes) release |= op == kReleaseMem;
  CHECK(release);
  // The fixed state: the legacy GE_CNTL, the AA masks, the window scissor at the target.
  CHECK(has(q.regs, st::kGeCntl, 128 | 256 << 9));
  CHECK(has(q.regs, st::kPaScAaMaskX0y0X1y0, 0xFFFFFFFFu) && has(q.regs, st::kPaScAaMaskX0y0X1y0 + 4, 0xFFFFFFFFu));
  CHECK(has(q.regs, st::kPaScWindowScissorBr, 64 | 32 << 16));
  CHECK(has(q.regs, st::kPaScCliprectRule, 0xFFFF));
  // CB_COLOR0: the image's address >> 8, 8888 UNORM with SWAP_ALT for B8G8R8A8; no depth.
  CHECK(has(q.regs, st::kCbColor0Base, static_cast<uint32_t>(d.gpu_address(s.target) >> 8)));
  const uint32_t info = q.regs[st::kCbColor0Info];
  CHECK(st::kCbColor0Info_Format.take(info) == st::en::ColorFormat::kColor8888 && st::kCbColor0Info_CompSwap.take(info) == st::en::SurfaceSwap::kSwapAlt);
  CHECK(has(q.regs, st::kDbZInfo, 0) && has(q.regs, st::kDbStencilInfo, 0));
  CHECK(has(q.regs, st::kCbColor0Info + 0x3C, 0));   // target 1 off
  // Three draws: the clear (6 vertices), the draw (3), the indexed draw (3).
  CHECK(q.draws.size() == 3);
  if (q.draws.size() != 3) return;
  const Draw& clear = q.draws[0];
  CHECK(clear.opcode == kDrawIndexAuto && clear.count == 6);
  // The clear's constants are the clear colour; its pipeline is the device's own (not the scene's VS).
  const uint64_t clear_constants = user_address(clear.regs, st::kSpiShaderUserDataPs0, 0);
  CHECK(q.word(clear_constants) == fbits(0.0f) && q.word(clear_constants + 8) == fbits(1.0f) && q.word(clear_constants + 12) == fbits(1.0f));
  CHECK(!has(clear.regs, st::kSpiShaderPgmLoVs, static_cast<uint32_t>(d.gpu_address(s.vs) >> 8)));
  const Draw& draw = q.draws[1];
  CHECK(draw.opcode == kDrawIndexAuto && draw.count == 3);
  CHECK(has(draw.regs, st::kSpiShaderPgmLoVs, static_cast<uint32_t>(d.gpu_address(s.vs) >> 8)));
  CHECK(has(draw.regs, st::kVgtPrimitiveType, st::en::VgtDiPrimType::kDiPtTrilist));
  // User SGPRs: s[0:1] the constants, s[2:3] the table; the same for VS and PS.
  const uint64_t constants_at = user_address(draw.regs, st::kSpiShaderUserDataVs0, 0);
  const uint64_t table = user_address(draw.regs, st::kSpiShaderUserDataVs0, 2);
  CHECK(constants_at != 0 && constants_at == user_address(draw.regs, st::kSpiShaderUserDataPs0, 0));
  CHECK(table != 0 && table % 256 == 0 && table == user_address(draw.regs, st::kSpiShaderUserDataPs0, 2));
  CHECK(q.word(constants_at) == fbits(1.0f) && q.word(constants_at + 4) == fbits(0.5f) && q.word(constants_at + 8) == fbits(0.25f));
  // V# 0 and 1: the vertex buffer moved to the first vertex (2 * 32 bytes), stride 32, 4 elements left, 32-bit float formats.
  const uint64_t vb = d.gpu_address(s.vertices);
  const uint32_t* v0 = q.words(table, 8);
  CHECK(v0 != nullptr);
  if (v0) {
    CHECK(v0[0] == static_cast<uint32_t>(vb + 64) && (v0[1] & 0xFFFF) == static_cast<uint32_t>((vb + 64) >> 32));
    CHECK((v0[1] >> 16 & 0x3FFF) == 32 && v0[2] == 4);
    CHECK(v0[4] == static_cast<uint32_t>(vb + 64 + 16) && v0[6] == 4);
    CHECK((v0[3] >> 12 & 0x7F) == st::en::Gfx10Format::kGfx10Format32323232Float);
  }
  // The indexed draw: DRAW_INDEX_2 at the index buffer + 1 index, 5 indices left; the vertex offset 1 moved the V#.
  const Draw& indexed = q.draws[2];
  CHECK(indexed.opcode == kDrawIndex2 && indexed.count == 3 && indexed.address == d.gpu_address(s.indices) + 2 && indexed.max_indices == 5);
  CHECK(has(indexed.regs, st::kVgtIndexType, st::en::VgtIndexTypeMode::kVgtIndex16));
  const uint64_t table2 = user_address(indexed.regs, st::kSpiShaderUserDataVs0, 2);
  CHECK(table2 != table && q.word(table2) == static_cast<uint32_t>(vb + 32) && q.word(table2 + 8) == 5);
  // The arena and the IB were given back after the run.
  const size_t live = q.live.size();
  CHECK(d.submit(s.cmd));
  CHECK(q.live.size() == live && q.runs == 2);
}

void test_textures_depth_and_present() {
  FakeQueue q;
  Scene s(q);
  CHECK(s.ok);
  if (!s.ok) return;
  AmdNavi1xGraphicsDevice& d = s.d;
  g::IShaderModule* tex = shader(d, g::ShaderStage::Fragment, kTexFs);
  CHECK(tex != nullptr);
  if (!tex) return;
  g::GraphicsPipelineDesc pd = pipeline_desc(s.vs, tex);
  pd.texture_count = 1;
  pd.depth_test = true;
  pd.depth_write = true;
  pd.depth_compare = g::CompareOp::LessEqual;
  g::IPipeline* p = d.create_graphics_pipeline(pd);
  CHECK(p != nullptr);
  g::ImageDesc td;
  td.extent = {16, 8};
  td.format = g::Format::R8G8B8A8Unorm;
  td.usage = g::kImageSampled;
  g::IImage* texture = d.create_image(td);
  g::ImageDesc zd;
  zd.extent = {64, 32};
  zd.format = g::Format::D32Float;
  zd.usage = g::kImageDepthAttachment;
  g::IImage* depth = d.create_image(zd);
  CHECK(texture && depth && p);
  if (!texture || !depth || !p) return;
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Linear;
  sampler.address_u = g::AddressMode::ClampToBorder;
  sampler.address_v = g::AddressMode::MirrorRepeat;
  sampler.border = g::BorderColor::OpaqueWhite;
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.depth = depth;
  pass.clear_color = false;
  pass.clear_depth = true;
  pass.clear_depth_value = 0.75f;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->bind_pipeline(p);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->bind_texture(0, texture, sampler);
  s.cmd->set_viewport(g::Viewport{0, 0, 32, 16, 0, 1});
  s.cmd->set_scissor(g::Rect2D{4, 4, 8, 8});
  s.cmd->set_primitive_topology(g::PrimitiveTopology::LineList);
  s.cmd->draw(2, 0, 1, 0);
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd));
  if (d.failure() != GdFailure::None) printf("failure %s at line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
  CHECK(q.draws.size() == 2);
  if (q.draws.size() != 2) return;
  // The depth-only clear: colour writes off, depth function always, its vertices at z = 0.75.
  const Draw& clear = q.draws[0];
  CHECK(clear.count == 6 && has(clear.regs, st::kCbTargetMask, 0));
  CHECK(st::kDbDepthControl_Zfunc.take(clear.regs.at(st::kDbDepthControl)) == st::en::CompareFrag::kFragAlways);
  const uint64_t clear_table = user_address(clear.regs, st::kSpiShaderUserDataVs0, 2);
  const uint64_t clear_vertices = uint64_t{q.word(clear_table)} | uint64_t{q.word(clear_table + 4) & 0xFFFF} << 32;
  CHECK(q.word(clear_vertices + 8) == fbits(0.75f) && q.word(clear_vertices + 12) == fbits(1.0f));
  // DB: the depth image in 64KB_Z_X as Z32_FLOAT.
  CHECK(has(clear.regs, st::kDbZReadBase, static_cast<uint32_t>(d.gpu_address(depth) >> 8)));
  CHECK(st::kDbZInfo_Format.take(clear.regs.at(st::kDbZInfo)) == st::en::ZFormat::kZ32Float);
  CHECK(st::kDbZInfo_SwMode.take(clear.regs.at(st::kDbZInfo)) == 24);
  // The draw: lines, the viewport and scissor of the commands, the texture's T# and S#.
  const Draw& draw = q.draws[1];
  CHECK(has(draw.regs, st::kVgtPrimitiveType, st::en::VgtDiPrimType::kDiPtLinelist));
  CHECK(has(draw.regs, st::kPaClVportXscale, fbits(16.0f)) && has(draw.regs, st::kPaClVportXoffset, fbits(16.0f)));
  CHECK(has(draw.regs, st::kPaScVportScissor0Tl, 4 | 4 << 16 | 1u << 31) && has(draw.regs, st::kPaScVportScissor0Br, 12 | 12 << 16));
  CHECK(st::kDbDepthControl_Zfunc.take(draw.regs.at(st::kDbDepthControl)) == st::en::CompareFrag::kFragLequal);
  const uint64_t table = user_address(draw.regs, st::kSpiShaderUserDataPs0, 2);
  const uint32_t* t = q.words(table + 256, 8);
  const uint32_t* smp = q.words(table + 768, 4);
  CHECK(t && smp);
  if (t && smp) {
    CHECK(t[0] == static_cast<uint32_t>(d.gpu_address(texture) >> 8));
    CHECK((t[1] >> 20 & 0x1FF) == st::en::Gfx10Format::kGfx10Format8888Unorm);
    CHECK((t[1] >> 30 | (t[2] & 0xFFF) << 2) == 15 && (t[2] >> 14 & 0x3FFF) == 7);   // width - 1, height - 1
    CHECK((smp[0] & 7) == wrap::kClampBorder && (smp[0] >> 3 & 7) == wrap::kMirror);
    CHECK((smp[3] >> 30) == 2);   // BORDER_COLOR_TYPE opaque white
  }
  // present(): without a screen refused; with one, the image's pixels in 0xAARRGGBB.
  CHECK(!d.present(s.target));
  FakeScreen screen(32, 16);
  d.set_screen(&screen);
  std::vector<uint32_t> px(64 * 32);
  for (uint32_t i = 0; i < px.size(); ++i) px[i] = 0xFF000000u | i;
  CHECK(s.target->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  CHECK(d.present(s.target) && screen.presents == 1 && screen.pixels[0] == px[0] && screen.pixels[15 * 32 + 31] == px[15 * 64 + 31]);
  // An R8G8B8A8 image: the screen still gets 0xAARRGGBB.
  g::ImageDesc rd;
  rd.extent = {4, 4};
  rd.format = g::Format::R8G8B8A8Unorm;
  rd.usage = g::kImageColorAttachment | g::kImagePresent;
  g::IImage* rgba = d.create_image(rd);
  std::vector<uint32_t> rp(16, 0xFF123456u);
  CHECK(rgba && rgba->write_pixels(ArrayView<const uint32_t>(rp.data(), rp.size())) && d.present(rgba) && screen.pixels[3 * 32 + 3] == 0xFF123456u);
  CHECK(!d.present(texture));   // not presentable
  d.set_screen(nullptr);
}

void test_stencil() {
  FakeQueue q;
  Scene s(q);
  CHECK(s.ok);
  if (!s.ok) return;
  AmdNavi1xGraphicsDevice& d = s.d;
  g::ImageDesc zd;
  zd.extent = {64, 32};
  zd.format = g::Format::D32Float;
  zd.usage = g::kImageDepthAttachment;
  g::IImage* plain = d.create_image(zd);
  zd.stencil = true;
  g::IImage* zs = d.create_image(zd);
  g::GraphicsPipelineDesc sd = pipeline_desc(s.vs, s.fs);
  sd.stencil.enable = true;
  sd.stencil.compare = g::CompareOp::Equal;
  sd.stencil.pass_op = g::StencilOp::IncrementWrap;
  sd.stencil.reference = 0x21;
  g::IPipeline* ps = d.create_graphics_pipeline(sd);
  CHECK(plain && zs && ps);
  if (!plain || !zs || !ps) return;
  const uint64_t stencil_at = d.gpu_address(zs) + 128 * 128 * 4;

  // A pass that clears only the stencil (to 0x5A), then draws with the stencil test twice.
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.depth = zs;
  pass.clear_color = false;
  pass.clear_depth = false;
  pass.clear_stencil = true;
  pass.clear_stencil_value = 0x5A;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->bind_pipeline(ps);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->draw(3, 0, 1, 0);
  s.cmd->draw(3, 3, 1, 0);
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd));
  if (d.failure() != GdFailure::None) printf("failure %s at line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
  CHECK(d.last_job().clears == 1 && q.draws.size() == 3);
  if (q.draws.size() != 3) return;
  const Draw& clear = q.draws[0];
  // DB: Z32_FLOAT and STENCIL_8, both 64KB_Z_X, the stencil plane after the depth plane.
  CHECK(st::kDbStencilInfo_Format.take(clear.regs.at(st::kDbStencilInfo)) == st::en::StencilFormat::kStencil8);
  CHECK(st::kDbStencilInfo_SwMode.take(clear.regs.at(st::kDbStencilInfo)) == 24);
  CHECK(has(clear.regs, st::kDbStencilReadBase, static_cast<uint32_t>(stencil_at >> 8)) &&
        has(clear.regs, st::kDbStencilWriteBase, static_cast<uint32_t>(stencil_at >> 8)));
  CHECK(has(clear.regs, st::kDbZReadBase, static_cast<uint32_t>(d.gpu_address(zs) >> 8)));
  // The stencil clear: no colour, no depth test, the stencil always passing and replaced by the reference 0x5A on both faces.
  const uint32_t cdc = clear.regs.at(st::kDbDepthControl), csc = clear.regs.at(st::kDbStencilControl);
  CHECK(has(clear.regs, st::kCbTargetMask, 0) && st::kDbDepthControl_ZEnable.take(cdc) == 0 && st::kDbDepthControl_ZWriteEnable.take(cdc) == 0);
  CHECK(st::kDbDepthControl_StencilEnable.take(cdc) == 1 && st::kDbDepthControl_Stencilfunc.take(cdc) == st::en::CompareFrag::kFragAlways);
  CHECK(st::kDbStencilControl_Stencilzpass.take(csc) == st::en::StencilOp::kStencilReplaceTest &&
        st::kDbStencilControl_Stencilfail.take(csc) == st::en::StencilOp::kStencilReplaceTest &&
        st::kDbStencilControl_Stencilzfail.take(csc) == st::en::StencilOp::kStencilReplaceTest);
  CHECK(has(clear.regs, st::kDbStencilrefmask, 0x5A | 0xFF << 8 | 0xFF << 16 | 1u << 24) &&
        has(clear.regs, st::kDbStencilrefmaskBf, 0x5A | 0xFF << 8 | 0xFF << 16 | 1u << 24));
  // The draws: the pipeline's state again, its reference 0x21.
  for (uint32_t i = 1; i < 3; ++i) {
    const Draw& dr = q.draws[i];
    CHECK(has(dr.regs, st::kDbStencilrefmask, 0x21 | 0xFF << 8 | 0xFF << 16 | 1u << 24));
    CHECK(st::kDbDepthControl_Stencilfunc.take(dr.regs.at(st::kDbDepthControl)) == st::en::CompareFrag::kFragEqual);
    CHECK(st::kDbStencilControl_Stencilzpass.take(dr.regs.at(st::kDbStencilControl)) == st::en::StencilOp::kStencilAddWrap);
  }
  // The barrier at the end flushes DB (the stencil plane is written through it): a RELEASE_MEM is there.
  bool release = false;
  for (const uint8_t op : q.opcodes) release |= op == kReleaseMem;
  CHECK(release);

  // Colour, depth and stencil cleared together: one rectangle, all three written.
  pass.clear_color = true;
  pass.clear_depth = true;
  pass.clear_depth_value = 0.5f;
  pass.clear_stencil_value = 3;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd) && q.draws.size() == 1);
  if (q.draws.size() == 1) {
    const Draw& all = q.draws[0];
    const uint32_t dc = all.regs.at(st::kDbDepthControl);
    CHECK(has(all.regs, st::kCbTargetMask, 0xF) && st::kDbDepthControl_ZWriteEnable.take(dc) == 1 && st::kDbDepthControl_StencilEnable.take(dc) == 1);
    CHECK(has(all.regs, st::kDbStencilrefmask, 3 | 0xFF << 8 | 0xFF << 16 | 1u << 24));
  }
  // clear_stencil off: a depth clear of a stencil image leaves the stencil alone.
  pass.clear_color = false;
  pass.clear_stencil = false;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd) && q.draws.size() == 1);
  if (q.draws.size() == 1) {
    CHECK(st::kDbDepthControl_StencilEnable.take(q.draws[0].regs.at(st::kDbDepthControl)) == 0);
    CHECK(st::kDbDepthControl_ZWriteEnable.take(q.draws[0].regs.at(st::kDbDepthControl)) == 1);
  }
  // Nothing cleared: no rectangle at all.
  pass.clear_depth = false;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd) && q.draws.empty() && d.last_job().clears == 0);
  // A depth image without a stencil plane: STENCIL_INFO INVALID, and its clear_stencil does nothing.
  pass.depth = plain;
  pass.clear_stencil = true;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd) && q.draws.empty() && has(q.regs, st::kDbStencilInfo, 0) && has(q.regs, st::kDbStencilReadBase, 0));
  // The stencil test without a plane to test: in a pass whose depth image has none, and in a pass without a depth image.
  pass.clear_color = false;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->bind_pipeline(ps);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->draw(3, 0, 1, 0);
  s.cmd->end_render_pass();
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadDraw);
  pass.depth = nullptr;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->bind_pipeline(ps);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->draw(0, 0, 1, 0);   // even an empty draw
  s.cmd->end_render_pass();
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadDraw);
  // Out of memory for the stencil image: refused, nothing kept.
  const size_t live = q.live.size();
  q.fail_allocations_after = 0;
  CHECK(d.create_image(zd) == nullptr);
  q.fail_allocations_after = -1;
  CHECK(q.live.size() == live);
}

void test_vertex_formats() {
  FakeQueue q;
  Scene s(q);
  CHECK(s.ok);
  if (!s.ok) return;
  AmdNavi1xGraphicsDevice& d = s.d;
  CHECK((d.info().features & g::kFeatureVertexFormats) != 0);
  struct Expect {
    g::VertexFormat format;
    uint32_t code;
    uint32_t sel;   // DST_SEL_X | Y << 3 | Z << 6 | W << 9
  };
  constexpr uint32_t X = 4, Y = 5, Z = 6, W = 7, ONE = 1, ZERO = 0;
  constexpr auto sels = [](uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x | y << 3 | z << 6 | w << 9; };
  namespace f = st::en::Gfx10Format;
  const Expect cases[] = {
      {g::VertexFormat::Float1, f::kGfx10Format32Float, sels(X, ZERO, ZERO, ONE)},
      {g::VertexFormat::Unorm8x1, f::kGfx10Format8Unorm, sels(X, ZERO, ZERO, ONE)},
      {g::VertexFormat::Snorm8x2, f::kGfx10Format88Snorm, sels(X, Y, ZERO, ONE)},
      {g::VertexFormat::Uint8x3, f::kGfx10Format8888Uint, sels(X, Y, Z, ONE)},      // no 8_8_8: fetched as four, W 1
      {g::VertexFormat::Sint8x4, f::kGfx10Format8888Sint, sels(X, Y, Z, W)},
      {g::VertexFormat::Unorm16x3, f::kGfx10Format16161616Unorm, sels(X, Y, Z, ONE)},
      {g::VertexFormat::Snorm16x4, f::kGfx10Format16161616Snorm, sels(X, Y, Z, W)},
      {g::VertexFormat::Uint16x1, f::kGfx10Format16Uint, sels(X, ZERO, ZERO, ONE)},
      {g::VertexFormat::Sint16x2, f::kGfx10Format1616Sint, sels(X, Y, ZERO, ONE)},
      {g::VertexFormat::Half3, f::kGfx10Format16161616Float, sels(X, Y, Z, ONE)},
      {g::VertexFormat::Half2, f::kGfx10Format1616Float, sels(X, Y, ZERO, ONE)},
      {g::VertexFormat::Uint32x3, f::kGfx10Format323232Uint, sels(X, Y, Z, ONE)},
      {g::VertexFormat::Sint32x4, f::kGfx10Format32323232Sint, sels(X, Y, Z, W)},
      {g::VertexFormat::Bgra8Unorm, f::kGfx10Format8888Unorm, sels(Z, Y, X, W)},
      {g::VertexFormat::Bgrx8Unorm, f::kGfx10Format8888Unorm, sels(Z, Y, X, ONE)},
      {g::VertexFormat::Rgb10A2Unorm, f::kGfx10Format2101010Unorm, sels(X, Y, Z, W)},
      {g::VertexFormat::Rgb10A2Uint, f::kGfx10Format2101010Uint, sels(X, Y, Z, W)},
      {g::VertexFormat::Rg11B10Float, f::kGfx10Format101111Float, sels(X, Y, Z, ONE)},
  };
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.clear_color = false;
  for (const Expect& e : cases) {
    g::GraphicsPipelineDesc pd = pipeline_desc(s.vs, s.fs);
    pd.attributes[1].format = e.format;
    g::IPipeline* p = d.create_graphics_pipeline(pd);
    CHECK(p != nullptr);
    if (!p) continue;
    s.cmd->begin();
    s.cmd->begin_render_pass(pass);
    s.cmd->bind_pipeline(p);
    s.cmd->bind_vertex_buffer(s.vertices, 0);
    s.cmd->draw(3, 0, 1, 0);
    s.cmd->end_render_pass();
    CHECK(d.submit(s.cmd) && q.draws.size() == 1);
    if (q.draws.size() != 1) continue;
    const uint64_t table = user_address(q.draws[0].regs, st::kSpiShaderUserDataVs0, 2);
    const uint32_t word3 = q.word(table + 16 + 12);   // V# 1, word 3
    if ((word3 >> 12 & 0x7F) != e.code || (word3 & 0xFFF) != e.sel) printf("vertex format %u: word3 %08x\n", static_cast<unsigned>(e.format), word3);
    CHECK((word3 >> 12 & 0x7F) == e.code && (word3 & 0xFFF) == e.sel);
    // The attribute's own size decides the elements in bounds: 6 vertices of 32 bytes, the attribute at 16.
    CHECK(q.word(table + 16 + 8) == 6);
    d.destroy_pipeline(p);
  }
  // Every format of the interface makes a pipeline.
  for (uint32_t i = 0; i < g::kVertexFormatCount; ++i) {
    g::GraphicsPipelineDesc pd = pipeline_desc(s.vs, s.fs);
    pd.attributes[1].format = static_cast<g::VertexFormat>(i);
    g::IPipeline* p = d.create_graphics_pipeline(pd);
    CHECK(p != nullptr);
    d.destroy_pipeline(p);
  }
  // A three-byte attribute at the very end of a buffer: in bounds (the fetch's fourth byte is the buffer's slack).
  g::IBuffer* tight = d.create_buffer(3 * 3, g::kBufferVertex);
  g::GraphicsPipelineDesc pd = pipeline_desc(s.vs, s.fs);
  pd.vertex_stride = 3;
  pd.attribute_count = 1;
  pd.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Unorm8x3, 0};
  g::IShaderModule* one_in = shader(d, g::ShaderStage::Vertex, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n  0: MOV OUT[0], IN[0]\n  1: END\n");
  g::IShaderModule* plain_fs = shader(d, g::ShaderStage::Fragment, "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\n  0: MOV OUT[0], CONST[0]\n  1: END\n");
  pd.vertex_shader = one_in;
  pd.fragment_shader = plain_fs;
  g::IPipeline* pt = one_in && plain_fs ? d.create_graphics_pipeline(pd) : nullptr;
  if (!one_in || !plain_fs) printf("shader: %s\n", d.last_shader_message());
  CHECK(tight && pt && q.live[d.gpu_address(tight)] >= 3 * 3 + 1);
  if (tight && pt) {
    s.cmd->begin();
    s.cmd->begin_render_pass(pass);
    s.cmd->bind_pipeline(pt);
    s.cmd->bind_vertex_buffer(tight, 0);
    s.cmd->draw(3, 0, 1, 0);
    s.cmd->end_render_pass();
    CHECK(d.submit(s.cmd) && q.draws.size() == 1);
    if (q.draws.size() == 1) {
      const uint64_t table = user_address(q.draws[0].regs, st::kSpiShaderUserDataVs0, 2);
      CHECK(q.word(table + 8) == 3 && (q.word(table + 4) >> 16 & 0x3FFF) == 3);
    }
    // A bound offset that is not a whole component of a 16-bit attribute.
    pd.attributes[0].format = g::VertexFormat::Unorm16x2;
    pd.vertex_stride = 4;
    g::IPipeline* p16 = d.create_graphics_pipeline(pd);
    CHECK(p16 != nullptr);
    s.cmd->begin();
    s.cmd->begin_render_pass(pass);
    s.cmd->bind_pipeline(p16);
    s.cmd->bind_vertex_buffer(tight, 1);
    s.cmd->draw(1, 0, 1, 0);
    s.cmd->end_render_pass();
    CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadDraw);
  }
}

// kFeatureSrgbFormats: sRGB images keep their bytes on the CPU paths; CB_COLORn_INFO NUMBER_SRGB, the T# 8_8_8_8_SRGB, present() as stored.
void test_srgb() {
  FakeQueue q;
  Scene s(q);
  CHECK(s.ok);
  if (!s.ok) return;
  AmdNavi1xGraphicsDevice& d = s.d;
  CHECK((d.info().features & g::kFeatureSrgbFormats) != 0);
  g::ImageDesc desc;
  desc.extent = {64, 32};
  desc.format = g::Format::R8G8B8A8Srgb;
  desc.usage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
  g::IImage* rgba = d.create_image(desc);
  desc.format = g::Format::B8G8R8A8Srgb;
  g::IImage* bgra = d.create_image(desc);
  CHECK(rgba && bgra && d.image_pitch(rgba) == 64);
  if (!rgba || !bgra) return;
  // The CPU paths: the stored (encoded) bytes, red and blue exchanged for R8G8B8A8 as for the normalised form.
  std::vector<uint32_t> px(64 * 32, 0x80102030u);
  CHECK(rgba->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())) && bgra->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  CHECK(q.word(d.gpu_address(rgba)) == 0x80302010u && q.word(d.gpu_address(bgra)) == 0x80102030u);
  std::vector<uint32_t> back(px.size(), 0);
  CHECK(rgba->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == px);
  // A pass into the sRGB targets (R8G8B8A8 first, B8G8R8A8 second), sampling the B8G8R8A8 one... from another pass: a target is not
  // a texture of its own pass.
  g::IShaderModule* mrt = shader(d, g::ShaderStage::Fragment, kMrtFs);
  g::IShaderModule* tex = shader(d, g::ShaderStage::Fragment, kTexFs);
  CHECK(mrt && tex);
  if (!mrt || !tex) return;
  g::GraphicsPipelineDesc pd = pipeline_desc(s.vs, mrt);
  pd.color_target_count = 2;
  g::IPipeline* p2 = d.create_graphics_pipeline(pd);
  g::GraphicsPipelineDesc td = pipeline_desc(s.vs, tex);
  td.texture_count = 1;
  g::IPipeline* pt = d.create_graphics_pipeline(td);
  CHECK(p2 && pt);
  if (!p2 || !pt) return;
  g::RenderPassBegin pass;
  pass.color = rgba;
  pass.extra_colors[0] = bgra;
  pass.color_target_count = 2;
  pass.clear_color = false;
  g::RenderPassBegin second;
  second.color = s.target;
  second.clear_color = false;
  g::SamplerDesc sampler;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->bind_pipeline(p2);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->draw(3, 0, 1, 0);
  s.cmd->end_render_pass();
  s.cmd->begin_render_pass(second);
  s.cmd->bind_pipeline(pt);
  s.cmd->bind_texture(0, bgra, sampler);
  s.cmd->draw(3, 0, 1, 0);
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd));
  if (d.failure() != GdFailure::None) printf("failure %s at line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
  CHECK(q.draws.size() == 2);
  if (q.draws.size() != 2) return;
  const uint32_t info0 = q.draws[0].regs[st::kCbColor0Info], info1 = q.draws[0].regs[st::kCbColor0Info + 0x3C];
  CHECK(st::kCbColor0Info_NumberType.take(info0) == st::en::SurfaceNumber::kNumberSrgb &&
        st::kCbColor0Info_CompSwap.take(info0) == st::en::SurfaceSwap::kSwapStd);
  CHECK(st::kCbColor0Info_NumberType.take(info1) == st::en::SurfaceNumber::kNumberSrgb &&
        st::kCbColor0Info_CompSwap.take(info1) == st::en::SurfaceSwap::kSwapAlt);
  // The second pass's normalised target: NUMBER_UNORM again.
  CHECK(st::kCbColor0Info_NumberType.take(q.draws[1].regs[st::kCbColor0Info]) == st::en::SurfaceNumber::kNumberUnorm);
  const uint64_t table = user_address(q.draws[1].regs, st::kSpiShaderUserDataPs0, 2);
  const uint32_t* t = q.words(table + 256, 8);
  CHECK(t != nullptr);
  if (t) {
    CHECK(t[0] == static_cast<uint32_t>(d.gpu_address(bgra) >> 8));
    CHECK((t[1] >> 20 & 0x1FF) == st::en::Gfx10Format::kGfx10Format8888Srgb);
    CHECK((t[3] & 7) == sel::kZ && (t[3] >> 6 & 7) == sel::kX);   // DST_SEL_X = Z, DST_SEL_Z = X: blue first in memory
  }
  // present(): the stored bytes as 0xAARRGGBB.
  FakeScreen screen(8, 8);
  d.set_screen(&screen);
  CHECK(d.present(rgba) && screen.pixels[0] == 0x80102030u);
  CHECK(d.present(bgra) && screen.pixels[7 * 8 + 7] == 0x80102030u);
  d.set_screen(nullptr);
}

// kFeature2LogicOps, kFeature3PolygonModes, kFeature3SeparateFillModes, kFeature3ProvokingVertexLast and glPolygonOffset by fill mode
// and topology.
void test_raster_modes() {
  FakeQueue q;
  Scene s(q);
  CHECK(s.ok);
  if (!s.ok) return;
  AmdNavi1xGraphicsDevice& d = s.d;
  const g::DeviceInfo info = d.info();
  CHECK((info.features2 & g::kFeature2LogicOps) != 0 && (info.features2 & g::kFeature2DualSourceBlend) != 0);
  CHECK((info.features3 & g::kFeature3PolygonModes) != 0 && (info.features3 & g::kFeature3SeparateFillModes) != 0 &&
        (info.features3 & g::kFeature3ProvokingVertexLast) != 0 && (info.features3 & g::kFeature3PointSize) == 0);

  // Every logic operation as ROP3 (the operation in both nibbles; 0xCC copy), in the interface's (D3D11_LOGIC_OP) order. Blending is
  // off on every target whatever the blend state says; the write masks stay.
  static constexpr uint32_t kRop3[g::kLogicOpCount] = {0x00, 0xFF, 0xCC, 0x33, 0xAA, 0x55, 0x88, 0x77,
                                                       0xEE, 0x11, 0x66, 0x99, 0x44, 0x22, 0xDD, 0xBB};
  for (uint32_t op = 0; op < g::kLogicOpCount; ++op) {
    g::GraphicsPipelineDesc ld = pipeline_desc(s.vs, s.fs);
    ld.alpha_blend = true;
    ld.blend.custom = true;
    ld.blend.enable = true;
    ld.blend.src_color = g::BlendFactor::SrcAlpha;
    ld.blend.write_mask = 0x7;
    ld.logic_op_enable = true;
    ld.logic_op = static_cast<g::LogicOp>(op);
    g::IPipeline* pl = d.create_graphics_pipeline(ld);
    CHECK(pl != nullptr);
    if (!pl) continue;
    const ArrayView<const RegisterValue> r = d.pipeline_registers(pl);
    const uint32_t cc = reg(r, st::kCbColorControl);
    CHECK(st::kCbColorControl_Rop3.take(cc) == kRop3[op] && st::kCbColorControl_Mode.take(cc) == st::en::CBMode::kCbNormal);
    CHECK(reg(r, st::kCbBlend0Control) == 0 && reg(r, st::kCbTargetMask) == 0x7);
    d.destroy_pipeline(pl);
  }
  {
    g::GraphicsPipelineDesc ld = pipeline_desc(s.vs, s.fs);
    CHECK(st::kCbColorControl_Rop3.take(reg(d.pipeline_registers(s.p), st::kCbColorControl)) == 0xCC);   // no operation: copy
    ld.logic_op = static_cast<g::LogicOp>(g::kLogicOpCount);   // not an operation, but not enabled: ignored
    CHECK(d.create_graphics_pipeline(ld) != nullptr);
    ld.logic_op_enable = true;
    CHECK(d.create_graphics_pipeline(ld) == nullptr);
  }

  // Fill modes: POLY_MODE dual when a face that is drawn is not filled, POLYMODE_FRONT/BACK_PTYPE 0 points, 1 lines, 2 triangles.
  struct FillCase {
    g::FillMode front;
    bool separate;
    g::FillMode back;
    g::CullMode cull;
    uint32_t poly, front_ptype, back_ptype;
  };
  const FillCase fills[] = {
      {g::FillMode::Point, false, g::FillMode::Solid, g::CullMode::None, 1, 0, 0},       // both faces as points
      {g::FillMode::Solid, true, g::FillMode::Point, g::CullMode::None, 1, 2, 0},        // back faces as points
      {g::FillMode::Wireframe, true, g::FillMode::Solid, g::CullMode::None, 1, 1, 2},    // front faces as lines
      {g::FillMode::Point, true, g::FillMode::Wireframe, g::CullMode::None, 1, 0, 1},
      {g::FillMode::Solid, true, g::FillMode::Point, g::CullMode::Back, 0, 0, 0},        // the unfilled face is culled
      {g::FillMode::Wireframe, true, g::FillMode::Solid, g::CullMode::Front, 0, 0, 0},
      {g::FillMode::Solid, false, g::FillMode::Point, g::CullMode::None, 0, 0, 0},       // back_fill_mode without separate_back_fill
  };
  for (const FillCase& f : fills) {
    g::GraphicsPipelineDesc fd = pipeline_desc(s.vs, s.fs);
    fd.fill_mode = f.front;
    fd.separate_back_fill = f.separate;
    fd.back_fill_mode = f.back;
    fd.cull_mode = f.cull;
    g::IPipeline* pf = d.create_graphics_pipeline(fd);
    CHECK(pf != nullptr);
    if (!pf) continue;
    const uint32_t su = reg(d.pipeline_registers(pf), st::kPaSuScModeCntl);
    CHECK(st::kPaSuScModeCntl_PolyMode.take(su) == f.poly && st::kPaSuScModeCntl_KeepTogetherEnable.take(su) == f.poly);
    if (f.poly != 0) {
      CHECK(st::kPaSuScModeCntl_PolymodeFrontPtype.take(su) == f.front_ptype && st::kPaSuScModeCntl_PolymodeBackPtype.take(su) == f.back_ptype);
    }
    d.destroy_pipeline(pf);
  }
  {
    g::GraphicsPipelineDesc fd = pipeline_desc(s.vs, s.fs);
    fd.back_fill_mode = static_cast<g::FillMode>(g::kFillModeCount);
    CHECK(d.create_graphics_pipeline(fd) != nullptr);   // not used without separate_back_fill
    fd.separate_back_fill = true;
    CHECK(d.create_graphics_pipeline(fd) == nullptr);
  }

  // The provoking vertex: PROVOKING_VTX_LAST 0 for the first (the default), 1 for the last.
  {
    CHECK(st::kPaSuScModeCntl_ProvokingVtxLast.take(reg(d.pipeline_registers(s.p), st::kPaSuScModeCntl)) == 0);
    g::GraphicsPipelineDesc pd = pipeline_desc(s.vs, s.fs);
    pd.provoking_last = true;
    g::IPipeline* pp = d.create_graphics_pipeline(pd);
    CHECK(pp && st::kPaSuScModeCntl_ProvokingVtxLast.take(reg(d.pipeline_registers(pp), st::kPaSuScModeCntl)) == 1);
  }

  // glPolygonOffset by the mode each face is drawn in: GL_POLYGON_OFFSET_FILL does not move wireframe faces, _LINE does.
  struct OffsetCase {
    g::FillMode front, back;
    uint8_t modes;
    uint32_t front_enable, back_enable;
  };
  const OffsetCase offsets[] = {
      {g::FillMode::Wireframe, g::FillMode::Wireframe, 1, 0, 0}, {g::FillMode::Wireframe, g::FillMode::Wireframe, 2, 1, 1},
      {g::FillMode::Solid, g::FillMode::Point, 1, 1, 0},         {g::FillMode::Solid, g::FillMode::Point, 4, 0, 1},
      {g::FillMode::Solid, g::FillMode::Point, 1 | 4, 1, 1},     {g::FillMode::Point, g::FillMode::Wireframe, 2, 0, 1},
  };
  for (const OffsetCase& o : offsets) {
    g::GraphicsPipelineDesc od = pipeline_desc(s.vs, s.fs);
    od.fill_mode = o.front;
    od.separate_back_fill = true;
    od.back_fill_mode = o.back;
    od.depth_bias_units = 1.0f;
    od.depth_bias_modes = o.modes;
    g::IPipeline* po = d.create_graphics_pipeline(od);
    CHECK(po != nullptr);
    if (!po) continue;
    const uint32_t su = reg(d.pipeline_registers(po), st::kPaSuScModeCntl);
    CHECK(st::kPaSuScModeCntl_PolyOffsetFrontEnable.take(su) == o.front_enable && st::kPaSuScModeCntl_PolyOffsetBackEnable.take(su) == o.back_enable);
    d.destroy_pipeline(po);
  }

  // Draws: the offset of lines alone (modes 2) moves line draws and not point draws (POLY_OFFSET_PARA_ENABLE by topology); a logic
  // operation into an sRGB target is written as a copy, and a pass mixing sRGB and normalised targets under one cannot be drawn.
  g::GraphicsPipelineDesc lines_only = pipeline_desc(s.vs, s.fs);
  lines_only.depth_bias_units = 2.0f;
  lines_only.depth_bias_modes = 2;
  g::IPipeline* pl = d.create_graphics_pipeline(lines_only);
  g::GraphicsPipelineDesc xd = pipeline_desc(s.vs, s.fs);
  xd.logic_op_enable = true;
  xd.logic_op = g::LogicOp::Xor;
  g::IPipeline* px = d.create_graphics_pipeline(xd);
  g::ImageDesc sd;
  sd.extent = {64, 32};
  sd.format = g::Format::B8G8R8A8Srgb;
  sd.usage = g::kImageColorAttachment;
  g::IImage* srgb = d.create_image(sd);
  CHECK(pl && px && srgb);
  if (!pl || !px || !srgb) return;
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.clear_color = false;
  g::RenderPassBegin srgb_pass = pass;
  srgb_pass.color = srgb;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->bind_pipeline(pl);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->draw(3, 0, 1, 0);                                   // triangles
  s.cmd->set_primitive_topology(g::PrimitiveTopology::LineList);
  s.cmd->draw(2, 0, 1, 0);                                   // lines
  s.cmd->set_primitive_topology(g::PrimitiveTopology::PointList);
  s.cmd->draw(1, 0, 1, 0);                                   // points
  s.cmd->set_primitive_topology(g::PrimitiveTopology::TriangleList);
  s.cmd->bind_pipeline(px);
  s.cmd->draw(3, 0, 1, 0);                                   // XOR into the normalised target
  s.cmd->end_render_pass();
  s.cmd->begin_render_pass(srgb_pass);
  s.cmd->bind_pipeline(px);
  s.cmd->draw(3, 0, 1, 0);                                   // XOR into the sRGB target: a copy
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd));
  if (d.failure() != GdFailure::None) printf("failure %s at line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
  CHECK(q.draws.size() == 5);
  if (q.draws.size() == 5) {
    const auto para = [&](uint32_t i) { return st::kPaSuScModeCntl_PolyOffsetParaEnable.take(q.draws[i].regs.at(st::kPaSuScModeCntl)); };
    CHECK(para(0) == 1 && para(1) == 1 && para(2) == 0);
    CHECK(st::kPaSuScModeCntl_PolyOffsetFrontEnable.take(q.draws[1].regs.at(st::kPaSuScModeCntl)) == 0);
    CHECK(has(q.draws[1].regs, st::kPaSuPolyOffsetFrontOffset, fbits(2.0f)));
    CHECK(st::kCbColorControl_Rop3.take(q.draws[3].regs.at(st::kCbColorControl)) == 0x66);
    CHECK(st::kCbColorControl_Rop3.take(q.draws[4].regs.at(st::kCbColorControl)) == 0xCC);
    CHECK(para(3) == 0 && para(4) == 0);   // the next pipeline's own value
  }
  // One XOR pipeline over a normalised and an sRGB target: refused at the draw.
  g::IShaderModule* mrt = shader(d, g::ShaderStage::Fragment, kMrtFs);
  CHECK(mrt != nullptr);
  if (!mrt) return;
  g::GraphicsPipelineDesc xm = pipeline_desc(s.vs, mrt);
  xm.color_target_count = 2;
  xm.logic_op_enable = true;
  xm.logic_op = g::LogicOp::And;
  g::IPipeline* pxm = d.create_graphics_pipeline(xm);
  CHECK(pxm != nullptr);
  if (!pxm) return;
  g::RenderPassBegin mixed = pass;
  mixed.extra_colors[0] = srgb;
  mixed.color_target_count = 2;
  s.cmd->begin();
  s.cmd->begin_render_pass(mixed);
  s.cmd->bind_pipeline(pxm);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->draw(3, 0, 1, 0);
  s.cmd->end_render_pass();
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::Unsupported);
  // Without the operation the same pass draws.
  xm.logic_op_enable = false;
  g::IPipeline* pm = d.create_graphics_pipeline(xm);
  s.cmd->begin();
  s.cmd->begin_render_pass(mixed);
  s.cmd->bind_pipeline(pm);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->draw(3, 0, 1, 0);
  s.cmd->end_render_pass();
  CHECK(pm && d.submit(s.cmd));
}

// kFeatureOcclusionQueries (11.13): DB_COUNT_CONTROL while a query is open and around the clears, ZPASS_DONE at both ends, the sums
// over the backends from the model's counters, nested and overlapping queries, harvested backends, the kinds ignored and the refusals.
void test_occlusion_queries() {
  FakeQueue q;
  Scene s(q);
  CHECK(s.ok);
  if (!s.ok) return;
  AmdNavi1xGraphicsDevice& d = s.d;
  CHECK((d.info().features & g::kFeatureOcclusionQueries) != 0 && (d.info().features & g::kFeatureStatisticsQueries) == 0);
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.clear_color = true;
  g::ICommandBuffer* c = s.cmd;
  c->begin();
  c->begin_occlusion_query(0);   // outside the pass, across its clear
  c->begin_render_pass(pass);
  c->bind_pipeline(s.p);
  c->bind_vertex_buffer(s.vertices, 0);
  c->draw(3, 0, 1, 0);
  c->begin_occlusion_query(1);   // nested
  c->draw(6, 0, 1, 0);
  c->end_query(1);
  c->begin_occlusion_query(2);   // overlapping: 2 ends before 3
  c->draw(3, 0, 1, 0);
  c->begin_occlusion_query(3);
  c->draw(3, 0, 1, 0);
  c->end_query(2);
  c->draw(3, 0, 1, 0);
  c->end_query(3);
  c->end_render_pass();
  c->begin_query(5, g::QueryKind::IaVertices);   // not offered: ignored
  c->end_query(5);
  c->end_occlusion_query();      // the last one still open: 0
  CHECK(c->end());
  CHECK(d.submit(c));
  if (d.failure() != GdFailure::None) printf("failure %s at line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
  uint64_t samples = 0;
  CHECK(c->occlusion_result(0, &samples) && samples == (3 + 6 + 3 + 3 + 3) * 136ull);   // the clear's six vertices not counted
  CHECK(c->occlusion_result(1, &samples) && samples == 6 * 136ull);
  CHECK(c->occlusion_result(2, &samples) && samples == 6 * 136ull);
  CHECK(c->occlusion_result(3, &samples) && samples == 6 * 136ull);
  CHECK(!c->occlusion_result(5, &samples) && !c->occlusion_result(4, &samples) && !c->query_value(5, 0, &samples));
  CHECK(q.zpass_events == 8);
  CHECK(q.draws.size() == 6);
  if (q.draws.size() == 6) {
    const auto zpass = [&](uint32_t i) { return st::kDbCountControl_ZpassEnable.take(q.draws[i].regs.at(st::kDbCountControl)); };
    CHECK(zpass(0) == 0 && zpass(1) != 0 && zpass(5) != 0);   // the clear, then the draws
    const uint32_t control = q.draws[1].regs.at(st::kDbCountControl);
    CHECK(st::kDbCountControl_PerfectZpassCounts.take(control) == 1 && st::kDbCountControl_SampleRate.take(control) == 0);
  }
  CHECK(has(q.regs, st::kDbCountControl, 0));   // off again after the last query
  // The counts reach memory after the last query: the IB ends with a barrier (RELEASE_MEM).
  CHECK(!q.opcodes.empty() && (q.opcodes.back() == kReleaseMem || q.opcodes[q.opcodes.size() - 2] == kReleaseMem ||
                               q.opcodes[q.opcodes.size() - 3] == kReleaseMem));

  // A backend that did not write: the job did not run as built.
  q.zpass_writes = false;
  CHECK(!d.submit(c) && d.failure() == GdFailure::JobFailed);
  q.zpass_writes = true;
  // Refusals: a slot begun twice, an end with nothing open, a query left open.
  c->begin();
  c->begin_occlusion_query(7);
  c->end_query(7);
  c->begin_occlusion_query(7);
  c->end_query(7);
  CHECK(c->end() && !d.submit(c) && d.failure() == GdFailure::NotRecorded);
  c->begin();
  c->end_occlusion_query();
  CHECK(c->end() && !d.submit(c) && d.failure() == GdFailure::NotRecorded);
  c->begin();
  c->begin_occlusion_query(8);
  c->begin_occlusion_query(9);
  c->end_query(10);   // not open
  c->end_query(9);
  c->end_query(8);
  CHECK(c->end() && !d.submit(c) && d.failure() == GdFailure::NotRecorded);
  c->begin();
  c->begin_occlusion_query(8);
  CHECK(!d.submit(c) && d.failure() == GdFailure::NotRecorded);
  // A chip with a harvested backend: its pair is pre-set as written, so the result is the other backends' sum.
  FakeQueue hq;
  GdChip harvested = navi10();
  harvested.config.rb_bitmap = 0x7FFF;
  harvested.config.active_rbs = 15;
  hq.rb_mask = 0x7FFF;
  AmdNavi1xGraphicsDevice hd(g_alloc, harvested, hq);
  CHECK(hd.initialize());
  g::IShaderModule* vs = shader(hd, g::ShaderStage::Vertex, kVs);
  g::IShaderModule* fs = shader(hd, g::ShaderStage::Fragment, kFs);
  g::IPipeline* hp = vs && fs ? hd.create_graphics_pipeline(pipeline_desc(vs, fs)) : nullptr;
  g::ImageDesc desc;
  desc.extent = {16, 16};
  desc.usage = g::kImageColorAttachment;
  g::IImage* target = hd.create_image(desc);
  g::IBuffer* vertices = hd.create_buffer(32 * 3, g::kBufferVertex);
  g::ICommandBuffer* hc = hd.create_command_buffer();
  CHECK(hp && target && vertices && hc);
  if (!hp || !target || !vertices || !hc) return;
  g::RenderPassBegin hpass;
  hpass.color = target;
  hpass.clear_color = false;
  hc->begin();
  hc->begin_render_pass(hpass);
  hc->bind_pipeline(hp);
  hc->bind_vertex_buffer(vertices, 0);
  hc->begin_occlusion_query(0);
  hc->draw(3, 0, 1, 0);
  hc->end_occlusion_query();
  hc->end_render_pass();
  CHECK(hc->end() && hd.submit(hc));
  CHECK(hc->occlusion_result(0, &samples) && samples == 3 * 120ull);   // backends 0-14: 1 + ... + 15
}

void test_multiple_targets() {
  FakeQueue q;
  Scene s(q);
  CHECK(s.ok);
  if (!s.ok) return;
  AmdNavi1xGraphicsDevice& d = s.d;
  g::IShaderModule* mrt = shader(d, g::ShaderStage::Fragment, kMrtFs);
  CHECK(mrt != nullptr);
  if (!mrt) {
    printf("shader: %s\n", d.last_shader_message());
    return;
  }
  // Two outputs: the shader mask covers targets 0 and 1.
  g::GraphicsPipelineDesc pd = pipeline_desc(s.vs, mrt);
  pd.color_target_count = 2;
  pd.alpha_blend = true;
  g::IPipeline* shared = d.create_graphics_pipeline(pd);
  CHECK(shared != nullptr);
  if (shared) {
    const ArrayView<const RegisterValue> r = d.pipeline_registers(shared);
    CHECK(reg(r, st::kCbShaderMask) == 0xFF && reg(r, st::kCbTargetMask) == 0xFF);
    // Without independent_blend every target takes `blend` (here alpha_blend): both enabled, the same word.
    CHECK((reg(r, st::kCbBlend0Control) >> 30 & 1) == 1 && reg(r, st::kCbBlend0Control + 4) == reg(r, st::kCbBlend0Control));
    CHECK((reg(r, st::kCbBlend0Control + 8) >> 30 & 1) == 0);
    CHECK((reg(r, st::kSpiShaderColFormat) & 0xF) != 0 && (reg(r, st::kSpiShaderColFormat) >> 4 & 0xF) != 0);
  }
  // Independent blend: target 1 takes target_blend[0] as it is, its own write mask; target 0 keeps alpha_blend.
  pd.independent_blend = true;
  pd.target_blend[0].custom = true;
  pd.target_blend[0].enable = true;
  pd.target_blend[0].src_color = g::BlendFactor::One;
  pd.target_blend[0].dst_color = g::BlendFactor::One;
  pd.target_blend[0].color_op = g::BlendOp::Max;
  pd.target_blend[0].write_mask = 0x5;
  g::IPipeline* own = d.create_graphics_pipeline(pd);
  CHECK(own != nullptr);
  if (own) {
    const ArrayView<const RegisterValue> r = d.pipeline_registers(own);
    const uint32_t b1 = reg(r, st::kCbBlend0Control + 4);
    CHECK(reg(r, st::kCbTargetMask) == (0xF | 0x5 << 4) && (reg(r, st::kCbBlend0Control) >> 30 & 1) == 1);
    CHECK((b1 >> 30 & 1) == 1 && (b1 & 0x1F) == st::en::BlendOp::kBlendOne && (b1 >> 8 & 0x1F) == st::en::BlendOp::kBlendOne &&
          (b1 >> 5 & 7) == st::en::CombFunc::kCombMaxDstSrc);
  }
  // A target state that is not custom: no blending, every channel.
  pd.target_blend[0] = g::BlendState{};
  g::IPipeline* plain = d.create_graphics_pipeline(pd);
  CHECK(plain && (reg(d.pipeline_registers(plain), st::kCbBlend0Control + 4) >> 30 & 1) == 0 &&
        reg(d.pipeline_registers(plain), st::kCbTargetMask) == 0xFF);
  // Dual-source factors in another target's state are refused (kFeature2DualSourceBlend is target 0's `blend` alone).
  pd.target_blend[0].custom = true;
  pd.target_blend[0].enable = true;
  pd.target_blend[0].src_color = g::BlendFactor::Src1Color;
  CHECK(d.create_graphics_pipeline(pd) == nullptr);
  // kFeature2DualSourceBlend on target 0: the Src1 codes 15-18, CB_BLEND1_CONTROL ENABLE alone, target 1 exported (CB_SHADER_MASK)
  // but not written (CB_TARGET_MASK), MRT1 in MRT0's export format.
  {
    g::GraphicsPipelineDesc dd = pipeline_desc(s.vs, mrt);
    dd.blend.custom = true;
    dd.blend.enable = true;
    dd.blend.src_color = g::BlendFactor::Src1Color;
    dd.blend.dst_color = g::BlendFactor::InvSrc1Color;
    dd.blend.src_alpha = g::BlendFactor::Src1Alpha;
    dd.blend.dst_alpha = g::BlendFactor::InvSrc1Alpha;
    dd.blend.color_op = g::BlendOp::Subtract;
    g::IPipeline* pdual = d.create_graphics_pipeline(dd);
    CHECK(pdual != nullptr);
    if (pdual) {
      const ArrayView<const RegisterValue> r = d.pipeline_registers(pdual);
      const uint32_t b0 = reg(r, st::kCbBlend0Control);
      CHECK((b0 >> 30 & 1) == 1 && (b0 & 0x1F) == 15 && (b0 >> 8 & 0x1F) == 16 && (b0 >> 5 & 7) == st::en::CombFunc::kCombSrcMinusDst);
      CHECK((b0 >> 29 & 1) == 1 && (b0 >> 16 & 0x1F) == 17 && (b0 >> 24 & 0x1F) == 18);   // separate alpha: Src1Alpha, InvSrc1Alpha
      CHECK(reg(r, st::kCbBlend0Control + 4) == 1u << 30);
      CHECK(reg(r, st::kCbTargetMask) == 0xF && reg(r, st::kCbShaderMask) == 0xFF);
      const uint32_t col = reg(r, st::kSpiShaderColFormat);
      CHECK((col & 0xF) != 0 && (col >> 4 & 0xF) == (col & 0xF));
    }
    // The interface's and the CB's rules: one target, both outputs written, no Min/Max.
    g::GraphicsPipelineDesc two = dd;
    two.color_target_count = 2;
    CHECK(d.create_graphics_pipeline(two) == nullptr);
    g::GraphicsPipelineDesc one_output = dd;
    one_output.fragment_shader = s.fs;
    CHECK(d.create_graphics_pipeline(one_output) == nullptr);
    g::GraphicsPipelineDesc minimum = dd;
    minimum.blend.alpha_op = g::BlendOp::Min;
    CHECK(d.create_graphics_pipeline(minimum) == nullptr);
    // Not enabled: the factors are not read and the pipeline is an ordinary one.
    g::GraphicsPipelineDesc off = dd;
    off.blend.enable = false;
    g::IPipeline* poff = d.create_graphics_pipeline(off);
    CHECK(poff && reg(d.pipeline_registers(poff), st::kCbBlend0Control + 4) == 0);
  }
  // A pipeline of three targets whose shader exports two: target 2 is not written.
  g::GraphicsPipelineDesc three = pipeline_desc(s.vs, mrt);
  three.color_target_count = 3;
  g::IPipeline* p3 = d.create_graphics_pipeline(three);
  CHECK(p3 && reg(d.pipeline_registers(p3), st::kCbTargetMask) == 0xFF);

  // A pass of three targets: two B8G8R8A8 and one R8G8B8A8, each CB_COLORn; target 3 off.
  g::ImageDesc cd;
  cd.extent = {64, 32};
  cd.usage = g::kImageColorAttachment | g::kImageSampled;
  g::IImage* t1 = d.create_image(cd);
  cd.format = g::Format::R8G8B8A8Unorm;
  g::IImage* t2 = d.create_image(cd);
  cd.extent = {32, 32};
  g::IImage* small = d.create_image(cd);
  CHECK(t1 && t2 && small && shared);
  if (!t1 || !t2 || !small || !shared) return;
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.extra_colors[0] = t1;
  pass.extra_colors[1] = t2;
  pass.clear_color = true;
  pass.clear_color_value = {0.25f, 0.5f, 0.75f, 1.0f};
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->bind_pipeline(shared);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->draw(3, 0, 1, 0);
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd));
  if (d.failure() != GdFailure::None) printf("failure %s at line %u\n", gd_failure_name(d.failure()), d.last_submit_failure());
  CHECK(q.draws.size() == 2);
  if (q.draws.size() != 2) return;
  const Optional<uint32_t> base1 = color_register(st::kCbColor0Base, 1), base2 = color_register(st::kCbColor0Base, 2);
  const Optional<uint32_t> info2 = color_register(st::kCbColor0Info, 2), info3 = color_register(st::kCbColor0Info, 3);
  CHECK(base1 && base2 && info2 && info3);
  if (base1 && base2 && info2 && info3) {
    CHECK(has(q.regs, st::kCbColor0Base, static_cast<uint32_t>(d.gpu_address(s.target) >> 8)));
    CHECK(has(q.regs, *base1, static_cast<uint32_t>(d.gpu_address(t1) >> 8)) && has(q.regs, *base2, static_cast<uint32_t>(d.gpu_address(t2) >> 8)));
    CHECK(st::kCbColor0Info_CompSwap.take(q.regs[*info2]) == st::en::SurfaceSwap::kSwapStd &&
          st::kCbColor0Info_Format.take(q.regs[*info2]) == st::en::ColorFormat::kColor8888);
    CHECK(has(q.regs, *info3, 0));
  }
  // The clear writes the three targets (CB_TARGET_MASK 0xFFF), its constants the clear colour; the draw its pipeline's mask.
  const Draw& clear = q.draws[0];
  CHECK(has(clear.regs, st::kCbTargetMask, 0xFFF) && has(clear.regs, st::kCbShaderMask, 0xFFFFFFFFu));
  const uint64_t clear_constants = user_address(clear.regs, st::kSpiShaderUserDataPs0, 0);
  CHECK(q.word(clear_constants) == fbits(0.25f) && q.word(clear_constants + 8) == fbits(0.75f));
  CHECK(has(q.draws[1].regs, st::kCbTargetMask, 0xFF) && has(q.draws[1].regs, st::kCbShaderMask, 0xFF));
  // color_target_count 3 is taken too; 2 is not (neither 1 nor the number of images).
  pass.color_target_count = 3;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd));
  pass.color_target_count = 2;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->end_render_pass();
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadPass);
  pass.color_target_count = 1;
  // A gap (no kFeature4ColorTargetGaps), another extent, a depth image as a colour target.
  const auto refused = [&](g::RenderPassBegin bad_pass) {
    s.cmd->begin();
    s.cmd->begin_render_pass(bad_pass);
    s.cmd->end_render_pass();
    return !d.submit(s.cmd) && d.failure() == GdFailure::BadPass;
  };
  g::RenderPassBegin gap = pass;
  gap.extra_colors[0] = nullptr;
  CHECK(refused(gap));
  g::RenderPassBegin sized = pass;
  sized.extra_colors[1] = small;
  CHECK(refused(sized));
  g::ImageDesc zd;
  zd.extent = {64, 32};
  zd.format = g::Format::D32Float;
  zd.usage = g::kImageDepthAttachment;
  g::IImage* z = d.create_image(zd);
  g::RenderPassBegin depth_as_colour = pass;
  depth_as_colour.extra_colors[1] = z;
  CHECK(z && refused(depth_as_colour));
  // A two-target pipeline in a one-target pass.
  g::RenderPassBegin one;
  one.color = s.target;
  s.cmd->begin();
  s.cmd->begin_render_pass(one);
  s.cmd->bind_pipeline(shared);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->draw(3, 0, 1, 0);
  s.cmd->end_render_pass();
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadDraw);
  // A texture that is one of the pass's targets (target 1).
  g::IShaderModule* tex = shader(d, g::ShaderStage::Fragment, kTexFs);
  g::GraphicsPipelineDesc td = pipeline_desc(s.vs, tex);
  td.texture_count = 1;
  g::IPipeline* pt = tex ? d.create_graphics_pipeline(td) : nullptr;
  CHECK(pt != nullptr);
  pass.clear_color = false;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->bind_pipeline(pt);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  s.cmd->bind_texture(0, t1, g::SamplerDesc{});
  s.cmd->draw(3, 0, 1, 0);
  s.cmd->end_render_pass();
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::TextureRefused);
  // Eight targets: the IB bound holds them, every CB_COLORn written, the clear's mask all ones.
  std::vector<g::IImage*> eight;
  cd.extent = {64, 32};
  for (uint32_t i = 0; i < 7; ++i) eight.push_back(d.create_image(cd));
  g::RenderPassBegin full;
  full.color = s.target;
  for (uint32_t i = 0; i < 7; ++i) full.extra_colors[i] = eight[i];
  s.cmd->begin();
  s.cmd->begin_render_pass(full);
  s.cmd->end_render_pass();
  CHECK(d.submit(s.cmd) && q.draws.size() == 1 && has(q.draws[0].regs, st::kCbTargetMask, 0xFFFFFFFFu));
  const Optional<uint32_t> base7 = color_register(st::kCbColor0Base, 7);
  CHECK(base7 && has(q.regs, *base7, static_cast<uint32_t>(d.gpu_address(eight[6]) >> 8)));
}

void test_submit_failures() {
  FakeQueue q;
  Scene s(q);
  CHECK(s.ok);
  if (!s.ok) return;
  AmdNavi1xGraphicsDevice& d = s.d;
  g::RenderPassBegin pass;
  pass.color = s.target;
  const auto record = [&](auto&& body) {
    s.cmd->begin();
    body();
  };
  const uint32_t runs = q.runs;
  // Not this device's command buffer; a null one.
  CHECK(!d.submit(nullptr) && d.failure() == GdFailure::NotRecorded);
  // A draw outside a pass.
  record([&] {
    s.cmd->bind_pipeline(s.p);
    s.cmd->draw(3, 0, 1, 0);
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadDraw && d.last_submit_failure() != 0);
  // A pass that is not ended; nested passes; a pass without a colour image; a depth image of another size.
  record([&] { s.cmd->begin_render_pass(pass); });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadPass);
  record([&] {
    s.cmd->begin_render_pass(pass);
    s.cmd->begin_render_pass(pass);
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadPass);
  g::RenderPassBegin empty;
  record([&] {
    s.cmd->begin_render_pass(empty);
    s.cmd->end_render_pass();
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadPass);
  g::ImageDesc zd;
  zd.extent = {8, 8};
  zd.format = g::Format::D32Float;
  zd.usage = g::kImageDepthAttachment;
  g::IImage* small_depth = d.create_image(zd);
  g::RenderPassBegin mismatched = pass;
  mismatched.depth = small_depth;
  record([&] {
    s.cmd->begin_render_pass(mismatched);
    s.cmd->end_render_pass();
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadPass);
  // A draw without a pipeline; without a vertex buffer; reading past the vertex buffer; past the index buffer.
  record([&] {
    s.cmd->begin_render_pass(pass);
    s.cmd->draw(3, 0, 1, 0);
    s.cmd->end_render_pass();
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadDraw);
  record([&] {
    s.cmd->begin_render_pass(pass);
    s.cmd->bind_pipeline(s.p);
    s.cmd->draw(3, 0, 1, 0);
    s.cmd->end_render_pass();
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadDraw);
  record([&] {
    s.cmd->begin_render_pass(pass);
    s.cmd->bind_pipeline(s.p);
    s.cmd->bind_vertex_buffer(s.vertices, 0);
    s.cmd->draw(3, 6, 1, 0);   // the first vertex is past the buffer's six
    s.cmd->end_render_pass();
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadDraw);
  record([&] {
    s.cmd->begin_render_pass(pass);
    s.cmd->bind_pipeline(s.p);
    s.cmd->bind_vertex_buffer(s.vertices, 0);
    s.cmd->bind_index_buffer(s.indices, g::IndexType::Uint16, 0);
    s.cmd->draw_indexed(6, 1, 0, 1, 0);   // 7 indices of 6
    s.cmd->end_render_pass();
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadDraw);
  record([&] {
    s.cmd->begin_render_pass(pass);
    s.cmd->bind_pipeline(s.p);
    s.cmd->bind_vertex_buffer(s.vertices, 0);
    s.cmd->draw_indexed(3, 0, 0, 1, 0);   // no index buffer
    s.cmd->end_render_pass();
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::BadDraw);
  // A topology the device does not draw.
  record([&] {
    s.cmd->begin_render_pass(pass);
    s.cmd->bind_pipeline(s.p);
    s.cmd->bind_vertex_buffer(s.vertices, 0);
    s.cmd->set_primitive_topology(g::PrimitiveTopology::PatchList);
    s.cmd->draw(3, 0, 1, 0);
    s.cmd->end_render_pass();
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::Unsupported);
  // A pipeline that samples unit 0 with nothing bound there; the pass's own colour image bound as the texture.
  g::IShaderModule* tex = shader(d, g::ShaderStage::Fragment, kTexFs);
  g::GraphicsPipelineDesc pd = pipeline_desc(s.vs, tex);
  pd.texture_count = 1;
  g::IPipeline* tp = tex ? d.create_graphics_pipeline(pd) : nullptr;
  CHECK(tp != nullptr);
  record([&] {
    s.cmd->begin_render_pass(pass);
    s.cmd->bind_pipeline(tp);
    s.cmd->bind_vertex_buffer(s.vertices, 0);
    s.cmd->draw(3, 0, 1, 0);
    s.cmd->end_render_pass();
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::TextureRefused);
  record([&] {
    s.cmd->begin_render_pass(pass);
    s.cmd->bind_pipeline(tp);
    s.cmd->bind_vertex_buffer(s.vertices, 0);
    s.cmd->bind_texture(0, s.target, g::SamplerDesc());
    s.cmd->draw(3, 0, 1, 0);
    s.cmd->end_render_pass();
  });
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::TextureRefused);
  CHECK(q.runs == runs);   // none of these reached the queue
  // Out of memory for the IB and for the data block; a job the queue does not run.
  record([&] {
    s.cmd->begin_render_pass(pass);
    s.cmd->end_render_pass();
  });
  const size_t live = q.live.size();
  q.fail_allocations_after = 0;
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::OutOfMemory);
  q.fail_allocations_after = 1;
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::OutOfMemory);
  q.fail_allocations_after = -1;
  CHECK(q.live.size() == live);
  q.fail_run = true;
  CHECK(!d.submit(s.cmd) && d.failure() == GdFailure::JobFailed && q.runs == runs + 1);
  q.fail_run = false;
  CHECK(q.live.size() == live);
  CHECK(d.submit(s.cmd) && d.failure() == GdFailure::None);
}

void test_large_pushes() {
  // A pipeline that reads one row, given the largest push before each of several draws: every push is copied whole into the block.
  FakeQueue q;
  Scene s(q);
  CHECK(s.ok);
  if (!s.ok) return;
  std::vector<uint32_t> big(kGdPushConstantBytes / 4);
  for (uint32_t i = 0; i < big.size(); ++i) big[i] = 0x1000 + i;
  g::RenderPassBegin pass;
  pass.color = s.target;
  pass.clear_color = false;
  s.cmd->begin();
  s.cmd->begin_render_pass(pass);
  s.cmd->bind_pipeline(s.p);
  s.cmd->bind_vertex_buffer(s.vertices, 0);
  for (uint32_t n = 0; n < 4; ++n) {
    big[0] = n;
    s.cmd->push_constants(big.data(), kGdPushConstantBytes);
    s.cmd->draw(3, 0, 1, 0);
  }
  s.cmd->end_render_pass();
  CHECK(s.d.submit(s.cmd));
  CHECK(q.draws.size() == 4);
  for (uint32_t n = 0; n < q.draws.size(); ++n) {
    const uint64_t at = user_address(q.draws[n].regs, st::kSpiShaderUserDataVs0, 0);
    CHECK(q.word(at) == n && q.word(at + kGdPushConstantBytes - 4) == 0x1000 + kGdPushConstantBytes / 4 - 1);
  }
  // A push larger than the device takes is refused by the recording.
  std::vector<uint32_t> huge(kGdPushConstantBytes / 4 + 4, 0);
  s.cmd->begin();
  s.cmd->push_constants(huge.data(), static_cast<uint32_t>(huge.size() * 4));
  CHECK(!s.cmd->end() && !s.d.submit(s.cmd) && s.d.failure() == GdFailure::NotRecorded);
}

void test_teardown() {
  FakeQueue q;
  {
    Scene s(q);
    CHECK(s.ok);
    // Everything left alive is given back by the destructor.
  }
  CHECK(q.live.empty() && q.bad_releases == 0);
}

// --- AmdNavi1xGdRingQueue on the fake CP ----------------------------------------------------------------------------------------------

constexpr uint64_t kWbGpu = 0x0000004000000000ull;
constexpr uint64_t kRingGpu = 0x0000004100000000ull;
constexpr uint64_t kGttGpu = 0x0000004600000000ull;
constexpr uint32_t kRingWords = 4096;
constexpr uint32_t kGttWords = 1u << 18;

class FakeGtt final : public IAmdNavi1xGpuMemory {
 public:
  explicit FakeGtt(std::vector<uint32_t>& memory) : memory_(memory) {}
  bool allocate(uint64_t bytes, uint64_t alignment, hardware::amd_fw::Placement placement, hardware::amd_fw::GpuBuffer* out) override {
    ++allocations;
    if (fail || placement != hardware::amd_fw::Placement::Gtt) return false;
    const uint64_t at = (used_ + alignment - 1) & ~(alignment - 1);
    if (at + bytes > 4ull * memory_.size()) return false;
    used_ = at + bytes;
    out->cpu = ByteView(reinterpret_cast<uint8_t*>(memory_.data()) + at, bytes);
    out->gpu_address = kGttGpu + at;
    out->cookie = at;
    ++live;
    return true;
  }
  void release(hardware::amd_fw::GpuBuffer& buffer) override {
    if (buffer.valid()) --live;
    buffer = hardware::amd_fw::GpuBuffer();
  }
  int live = 0, allocations = 0;
  bool fail = false;

 private:
  std::vector<uint32_t>& memory_;
  uint64_t used_ = 0;
};

struct RingRig {
  RingRig()
      : wb_memory(ac::AmdCoreWriteback::kWords, 0),
        gtt(kGttWords, 0),
        wb(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu),
        doorbells("doorbells", 0x1000),
        ring_memory(kRingWords, 0),
        ring(config(), ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), kRingGpu, wb, d.mmio, &doorbells),
        cp(ring_memory.data(), kRingWords, d.bar, [this](uint64_t address) -> uint32_t* { return memory(address); }),
        memory_layer(gtt) {
    ok = ring.init() == ac::RingError::kNone;
    cp.set_read_pointer_slot(&wb_memory[ring.rptr_slot()]);
    cp.run_ibs = true;
    cp.memory_waits = true;
    doorbells.define(0).on_write([this](uint64_t value) { cp.doorbell(value); });
    d.bar.define(hardware::amd_navi1x::reg::nbio::kBifBxPfGpuHdpFlushReq).on_write([this](uint64_t value) {
      d.bar.poke(hardware::amd_navi1x::reg::nbio::kBifBxPfGpuHdpFlushDone, value);
    });
  }
  static ac::RingConfig config() {
    ac::RingConfig c;
    c.type = ac::RingType::kGfx;
    c.use_doorbell = true;
    c.doorbell_slot = 0;
    return c;
  }
  uint32_t* memory(uint64_t address) {
    if ((address & 3) != 0) return nullptr;
    if (address >= kWbGpu && address < kWbGpu + 4ull * wb_memory.size()) return &wb_memory[(address - kWbGpu) / 4];
    if (address >= kGttGpu && address < kGttGpu + 4ull * gtt.size()) return &gtt[(address - kGttGpu) / 4];
    return nullptr;
  }

  FakeAmdNavi1xDevice d;
  std::vector<uint32_t> wb_memory;
  std::vector<uint32_t> gtt;
  ac::AmdCoreWriteback wb;
  drivertest::RegisterModel doorbells;
  std::vector<uint32_t> ring_memory;
  ac::AmdCoreRing ring;
  FakeAmdNavi1xCp cp;
  FakeGtt memory_layer;
  bool ok = false;
};

// WRITE_DATA of one dword to `address` (memory, confirmed), as a test IB.
void write_data(ArrayView<uint32_t> ib, uint64_t address, uint32_t value) {
  ib[0] = 3u << 30 | 3u << 16 | 0x37u << 8;
  ib[1] = 5u << 8 | 1u << 20;   // DST_SEL memory, WR_CONFIRM
  ib[2] = static_cast<uint32_t>(address);
  ib[3] = static_cast<uint32_t>(address >> 32);
  ib[4] = value;
}

void test_ring_queue() {
  RingRig r;
  CHECK(r.ok);
  AmdNavi1xGdRingQueue queue(g_alloc, r.memory_layer, r.ring, r.wb, r.d.time, 2000);
  GdMemory ib, target;
  // Before init: memory works, runs are refused.
  CHECK(queue.allocate(64, 256, &ib) && ib.gpu % 256 == 0 && ib.cpu.size() == 64);
  CHECK(!queue.run(ib.gpu, 5) && queue.last_status() == GdQueueStatus::kBadRequest);
  CHECK(queue.init() && queue.init());
  CHECK(queue.allocate(16, 65536, &target) && target.gpu % 65536 == 0);
  // Bad allocations: zero bytes, a non-power-of-two or too large alignment, no output.
  GdMemory bad;
  CHECK(!queue.allocate(0, 256, &bad) && !queue.allocate(16, 48, &bad) && !queue.allocate(16, 1u << 17, &bad) && !queue.allocate(16, 256, nullptr));
  CHECK(queue.blocks() == 2);
  // An IB that writes one dword: it runs on the ring and its fence arrives.
  write_data(words_of(ib.cpu), target.gpu, 0x600DF00Du);
  CHECK(queue.run(ib.gpu, 5));
  CHECK(queue.last_status() == GdQueueStatus::kOk && queue.runs() == 1 && words_of(target.cpu)[0] == 0x600DF00Du);
  // The job was CONTEXT_CONTROL then the IB (the fake CP saw an INDIRECT_BUFFER at the IB's address).
  bool saw_ib = false;
  for (const auto& p : r.cp.packets) saw_ib |= p.opcode == 0x3F && p.words.size() > 2 && (uint64_t{p.words[1]} | uint64_t{p.words[2]} << 32) == ib.gpu;
  CHECK(saw_ib);
  write_data(words_of(ib.cpu), target.gpu, 0x2u);
  CHECK(queue.run(ib.gpu, 5) && words_of(target.cpu)[0] == 2u && queue.runs() == 2);
  // Refused requests: zero words, too many, a misaligned address.
  CHECK(!queue.run(ib.gpu, 0) && queue.last_status() == GdQueueStatus::kBadRequest);
  CHECK(!queue.run(ib.gpu, 1u << 20) && !queue.run(ib.gpu + 2, 5));
  // The ring is not ready: the submitter refuses (nothing was submitted, the queue stays usable).
  r.ring.set_ready(false);
  CHECK(!queue.run(ib.gpu, 5) && queue.last_status() == GdQueueStatus::kSubmit && queue.submit_status() == SubmitStatus::kNotReady);
  CHECK(!queue.lost());
  r.ring.set_ready(true);
  CHECK(gd_queue_status_name(GdQueueStatus::kTimedOut)[0] != '?' && gd_queue_status_name(GdQueueStatus::kLost)[0] != '?');
  // Out of GTT memory; release gives the block back.
  r.memory_layer.fail = true;
  CHECK(!queue.allocate(16, 256, &bad));
  r.memory_layer.fail = false;
  queue.release(target);
  CHECK(!target.valid() && queue.blocks() == 1 && r.memory_layer.live == 1);
  queue.release(target);   // empty: nothing
  CHECK(r.memory_layer.live == 1);
  CHECK(queue.allocate(16, 256, &target) && queue.blocks() == 2 && r.memory_layer.live == 2);
  // A dead engine: the job is submitted, its fence times out. The CP may still read the IB or write a block, so the queue is lost:
  // it refuses work and keeps every block allocated until its destructor.
  r.cp.hang = true;
  CHECK(!queue.run(ib.gpu, 5) && queue.last_status() == GdQueueStatus::kTimedOut && queue.lost());
  r.cp.hang = false;
  CHECK(!queue.run(ib.gpu, 5) && queue.last_status() == GdQueueStatus::kLost);
  CHECK(!queue.allocate(16, 256, &bad) && queue.last_status() == GdQueueStatus::kLost);
  queue.release(target);
  queue.release(ib);
  CHECK(!target.valid() && !ib.valid() && queue.blocks() == 2 && r.memory_layer.live == 2);
}

void test_ring_queue_lost_teardown() {
  RingRig r;
  CHECK(r.ok);
  {
    AmdNavi1xGdRingQueue queue(g_alloc, r.memory_layer, r.ring, r.wb, r.d.time, 2000);
    GdMemory ib;
    CHECK(queue.init() && queue.allocate(64, 256, &ib));
    write_data(words_of(ib.cpu), ib.gpu + 32, 1);
    r.cp.hang = true;
    CHECK(!queue.run(ib.gpu, 5) && queue.lost());
    queue.release(ib);
    CHECK(r.memory_layer.live == 1);
  }
  // The destructor gives back what a lost queue kept.
  CHECK(r.memory_layer.live == 0);
}

void test_ring_queue_teardown() {
  RingRig r;
  {
    AmdNavi1xGdRingQueue queue(g_alloc, r.memory_layer, r.ring, r.wb, r.d.time);
    GdMemory a, b;
    CHECK(queue.allocate(32, 256, &a) && queue.allocate(32, 256, &b));
    CHECK(r.memory_layer.live == 2);
  }
  CHECK(r.memory_layer.live == 0);
  // A compute ring is not the graphics ring: init refuses.
  RingRig c;
  ac::RingConfig config = RingRig::config();
  config.type = ac::RingType::kCompute;
  std::vector<uint32_t> ring_memory(kRingWords, 0);
  ac::AmdCoreRing compute(config, ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), kRingGpu, c.wb, c.d.mmio, &c.doorbells);
  AmdNavi1xGdRingQueue queue(g_alloc, c.memory_layer, compute, c.wb, c.d.time);
  CHECK(!queue.init() && queue.last_status() == GdQueueStatus::kNoFences);
}

}  // namespace

int main() {
  test_initialize();
  test_images();
  test_shaders_and_pipelines();
  test_submit();
  test_textures_depth_and_present();
  test_stencil();
  test_multiple_targets();
  test_srgb();
  test_raster_modes();
  test_occlusion_queries();
  test_vertex_formats();
  test_submit_failures();
  test_large_pushes();
  test_teardown();
  test_ring_queue();
  test_ring_queue_teardown();
  test_ring_queue_lost_teardown();
  if (g_failed != 0) {
    printf("AmdNavi1xGraphicsDeviceTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xGraphicsDeviceTest: all checks passed\n");
  return 0;
}
