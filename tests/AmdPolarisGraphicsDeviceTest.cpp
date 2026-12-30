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

// The GFX8 3D device (AmdPolarisGraphicsDevice) over a fake queue: host memory at made-up GPU addresses, and a PM4 reader that records
// every register write and draw of the IB it is given and carries out the CP DMA fills (so that a clear can be read back). Checks the
// resources, the pipelines' registers, the IB of passes, clears, draws and textures (the descriptor table the user SGPRs point at),
// the arena growth, and each refusal.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>
#include <list>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisTables.hpp"

using namespace hardware::amd_polaris;
namespace g = graphics;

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

uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

struct Draw {
  uint32_t op = 0, count = 0;
  uint64_t index_base = 0;
  std::map<uint32_t, uint32_t> regs;   // the registers when it was issued
};

// Host memory at GPU addresses from 0x40_0000_0000, each block 4 KiB aligned with a free page after it.
struct FakeQueue final : IAmdPolarisGdQueue {
  struct Block {
    uint64_t gpu;
    std::vector<uint8_t> bytes;
  };
  std::list<Block> blocks;
  std::list<Block> released;   // kept so that a test reads what a submit's arena held after it was given back
  uint64_t next = 0x4000000000ull;
  bool fail_run = false;
  uint64_t fail_allocate_over = 0;   // refuse allocations larger than this (0: none)
  uint32_t runs = 0, fills = 0, copies = 0, synced_copies = 0, unknown = 0;
  std::map<uint32_t, uint32_t> regs;
  std::vector<Draw> draws;
  std::vector<uint32_t> ops;
  std::vector<uint32_t> coher;   // CP_COHER_CNTL of each ACQUIRE_MEM / SURFACE_SYNC
  std::vector<uint32_t> events;  // EVENT_TYPE of each EVENT_WRITE

  bool allocate(uint64_t bytes, GdMemory* out) override {
    if (fail_allocate_over && bytes > fail_allocate_over) return false;
    Block& b = blocks.emplace_back(Block{next, std::vector<uint8_t>(bytes, 0)});
    next += (bytes + 4095) / 4096 * 4096 + 4096;
    out->cpu = ByteView(b.bytes.data(), bytes);
    out->gpu = b.gpu;
    return true;
  }
  void release(GdMemory& memory) override {
    for (auto it = blocks.begin(); it != blocks.end(); ++it) {
      if (it->gpu == memory.gpu) {
        released.splice(released.end(), blocks, it);
        break;
      }
    }
    memory = GdMemory{};
  }
  void clean(ConstByteView) override {}
  void invalidate(ConstByteView) override {}
  uint8_t* at(uint64_t gpu, uint64_t bytes) {
    for (std::list<Block>* list : {&blocks, &released}) {
      for (Block& b : *list) {
        if (gpu >= b.gpu && gpu - b.gpu <= b.bytes.size() && bytes <= b.bytes.size() - (gpu - b.gpu)) return b.bytes.data() + (gpu - b.gpu);
      }
    }
    return nullptr;
  }
  uint32_t read32(uint64_t gpu) {
    const uint8_t* p = at(gpu, 4);
    if (!p) return 0xDEADBEEF;
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
  }
  uint32_t reg(uint32_t index) const {
    const auto it = regs.find(index);
    return it == regs.end() ? 0xDEADBEEF : it->second;
  }
  bool run(uint64_t address, uint32_t dwords) override {
    ++runs;
    regs.clear();
    draws.clear();
    ops.clear();
    coher.clear();
    events.clear();
    copies = synced_copies = 0;   // per run (fills count over the queue's life)
    if (fail_run) return false;
    const uint8_t* p = at(address, uint64_t{dwords} * 4);
    if (!p || dwords % 8 != 0 || address % 32 != 0) return false;
    std::vector<uint32_t> ib(dwords);
    memcpy(ib.data(), p, uint64_t{dwords} * 4);
    for (uint32_t i = 0; i < dwords;) {
      const uint32_t header = ib[i];
      if ((header >> 30) == 2 || header == kPm4NopPad) {   // type 2 or one-dword NOP padding
        ++i;
        continue;
      }
      if ((header >> 30) != 3) {
        ++unknown;
        return false;
      }
      const uint32_t op = header >> 8 & 0xFF, count = (header >> 16 & 0x3FFF) + 1;
      if (i + 1 + count > dwords) return false;
      const uint32_t* body = &ib[i + 1];
      ops.push_back(op);
      uint32_t base = 0;
      switch (op) {
        case pm4::kOpSetContextReg: base = 0xA000; break;
        case pm4::kOpSetShReg: base = 0x2C00; break;
        case pm4::kOpSetUconfigReg: base = 0xC000; break;
        case pm4::kOpDrawIndexAuto: draws.push_back(Draw{op, body[0], 0, regs}); break;
        case pm4::kOpDrawIndex2: draws.push_back(Draw{op, body[3], body[1] | uint64_t{body[2]} << 32, regs}); break;
        case pm4::kOpAcquireMem:
        case pm4::kOpSurfaceSync: coher.push_back(body[0]); break;
        case pm4::kOpEventWrite: events.push_back(body[0] & 0x3F); break;
        case pm4::kOpDmaData: {
          const uint32_t src_sel = body[0] >> 29 & 3, dst_sel = body[0] >> 20 & 3;
          const uint64_t dst = body[3] | uint64_t{body[4]} << 32;
          const uint32_t bytes = body[5] & 0x1FFFFF;
          uint8_t* d = at(dst, bytes);
          if (!d || dst_sel != 3) return false;
          if (src_sel == 2) {
            for (uint32_t k = 0; k < bytes; k += 4) memcpy(d + k, &body[1], 4);
            ++fills;
          } else if (src_sel == 3) {
            const uint8_t* from = at(body[1] | uint64_t{body[2]} << 32, bytes);
            if (!from) return false;
            memmove(d, from, bytes);
            ++copies;
            if (body[0] >> 31) ++synced_copies;
          } else {
            return false;
          }
          break;
        }
        default: break;
      }
      if (base) {
        const uint32_t offset = body[0] & 0xFFFF;
        for (uint32_t k = 1; k < count; ++k) regs[base + offset + k - 1] = body[k];
      }
      i += 1 + count;
    }
    return true;
  }
};

GfxConfig polaris10() {
  BiosGfxCounts bios = {4, 1, 4, 8, 9, 8};
  GfxConfig config;
  CHECK(gfx_config(chip_info(Chip::Polaris10), &bios, &config));
  return config;
}

GdChip chip_of(Chip c) {
  GdChip chip;
  chip.info = &chip_info(c);
  if (c == Chip::Polaris10) {
    chip.gfx = polaris10();
  } else {
    BiosGfxCounts bios = {4, 1, 4, 16, 6, 16};
    (void)gfx_config(chip_info(c), &bios, &chip.gfx);
  }
  chip.raster = RasterPair{0x16000012u, 0x2Au};
  return chip;
}

const char kVs[] =
    "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: MOV OUT[1], CONST[0]\n"
    "  2: END\n";
const char kFs[] =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: END\n";
const char kFsTex[] =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
    "  0: TEX OUT[0], IN[0], SAMP[0], 2D\n"
    "  1: END\n";

struct Scene {
  FakeQueue& q;
  AmdPolarisGraphicsDevice& dev;
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* fs = nullptr;
  g::IPipeline* pipeline = nullptr;
  g::IBuffer* vertices = nullptr;
};

g::GraphicsPipelineDesc pipeline_desc(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc d;
  d.vertex_shader = vs;
  d.fragment_shader = fs;
  d.vertex_stride = 16;
  d.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  d.attribute_count = 1;
  d.varying_count = 1;
  return d;
}

void test_init_and_info() {
  for (Chip c : {Chip::Topaz, Chip::Tonga, Chip::Fiji, Chip::Carrizo, Chip::Stoney, Chip::Polaris10, Chip::Polaris11, Chip::Polaris12, Chip::VegaM}) {
    FakeQueue q;
    AmdPolarisGraphicsDevice dev(g_alloc, chip_of(c), q);
    CHECK(dev.initialize());
    CHECK(dev.ready());
    // The tile index found is the chip's linear-aligned mode.
    const tables::TileTable& table = *chip_info(c).tile_table;
    CHECK(decode_tile_mode(table.tile[dev.linear_tile_index()]).array_mode == ArrayMode::LinearAligned);
    // And a 1D thin depth entry the DB can name (0 .. 7).
    CHECK(dev.depth_tile_index() < 8);
    if (dev.depth_tile_index() < 8) {
      const TileMode depth = decode_tile_mode(table.tile[dev.depth_tile_index()]);
      CHECK(depth.array_mode == ArrayMode::Tiled1dThin1 && depth.micro_tile_mode == MicroTileMode::Depth);
    }
    const g::DeviceInfo info = dev.info();
    CHECK(info.kind == g::DeviceKind::Gpu);
    CHECK(info.features == (g::kFeatureBlendState | g::kFeatureLines | g::kFeatureMultipleTargets | g::kFeatureIndependentBlend) && info.blend_constant);
    CHECK(info.limits.color_targets == g::kMaxColorTargets);
    CHECK(info.max_push_constant_bytes == kGdPushConstantBytes);
    CHECK(dev.max_image_dimension() == kGdMaxDimension);
    CHECK(dev.buffers_in_place());
  }
  // No engine counts: refused, and nothing works.
  FakeQueue q;
  GdChip chip = chip_of(Chip::Polaris10);
  chip.gfx = GfxConfig{};
  AmdPolarisGraphicsDevice dev(g_alloc, chip, q);
  CHECK(!dev.initialize());
  CHECK(dev.create_buffer(64, g::kBufferVertex) == nullptr);
  CHECK(dev.create_command_buffer() == nullptr);
  CHECK(q.blocks.empty());
}

void test_resources() {
  FakeQueue q;
  AmdPolarisGraphicsDevice dev(g_alloc, chip_of(Chip::Polaris10), q);
  CHECK(dev.initialize());
  g::IBuffer* b = dev.create_buffer(100, g::kBufferVertex | g::kBufferIndex);
  CHECK(b && b->size() == 100 && b->map().size() == 100);
  CHECK(dev.gpu_address(b) % 4096 == 0 && dev.gpu_address(b) != 0);
  CHECK(dev.create_buffer(0, g::kBufferVertex) == nullptr);
  CHECK(dev.create_buffer(64, g::kBufferStorage) == nullptr);   // compute is not offered
  g::ImageDesc desc;
  desc.extent = {100, 50};
  desc.format = g::Format::R8G8B8A8Unorm;
  desc.usage = g::kImageColorAttachment | g::kImageSampled;
  g::IImage* image = dev.create_image(desc);
  CHECK(image && dev.image_pitch(image) == 128);
  std::vector<uint32_t> pixels(100 * 50), back(100 * 50);
  for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0x80000000u | i * 2654435761u >> 8;
  CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  // In memory: R, G, B, A bytes at the 128-texel pitch.
  const uint8_t* row1 = q.at(dev.gpu_address(image) + 128 * 4, 4);
  CHECK(row1 && row1[0] == (pixels[100] >> 16 & 0xFF) && row1[2] == (pixels[100] & 0xFF) && row1[3] == pixels[100] >> 24);
  CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  CHECK(back == pixels);
  CHECK(!image->read_pixels(ArrayView<uint32_t>(back.data(), 10)));
  // Formats and kinds the device does not offer: depth with stencil, sampled depth, a colour format as a depth attachment.
  g::ImageDesc depth = desc;
  depth.format = g::Format::D32Float;
  depth.usage = g::kImageDepthAttachment;
  depth.stencil = true;
  CHECK(dev.create_image(depth) == nullptr);
  depth.stencil = false;
  depth.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(dev.create_image(depth) == nullptr);
  g::ImageDesc colour_depth = desc;
  colour_depth.usage = g::kImageDepthAttachment;
  CHECK(dev.create_image(colour_depth) == nullptr);
  g::ImageDesc mips = desc;
  mips.mip_levels = 2;
  CHECK(dev.create_image(mips) == nullptr);
  g::ImageDesc huge = desc;
  huge.extent = {kGdMaxDimension + 1, 4};
  CHECK(dev.create_image(huge) == nullptr);
  CHECK(!dev.present(image));   // no display adapter yet
  // Shaders.
  g::ShaderModuleDesc sd;
  sd.stage = g::ShaderStage::Vertex;
  sd.tgsi = kVs;
  g::IShaderModule* vs = dev.create_shader_module(sd);
  CHECK(vs != nullptr);
  sd.tgsi = "VERT\nDCL BOGUS\n";
  CHECK(dev.create_shader_module(sd) == nullptr);
  sd.stage = g::ShaderStage::Compute;
  sd.tgsi = kVs;
  CHECK(dev.create_shader_module(sd) == nullptr);
  const size_t before = q.blocks.size();
  dev.destroy_shader_module(vs);
  dev.destroy_image(image);
  dev.destroy_buffer(b);
  CHECK(q.blocks.size() == before - 3);
  dev.destroy_buffer(b);   // not one of its own any more: ignored
}

void test_pipeline_registers() {
  FakeQueue q;
  AmdPolarisGraphicsDevice dev(g_alloc, chip_of(Chip::Polaris10), q);
  CHECK(dev.initialize());
  g::ShaderModuleDesc sd;
  sd.stage = g::ShaderStage::Vertex;
  sd.tgsi = kVs;
  g::IShaderModule* vs = dev.create_shader_module(sd);
  sd.stage = g::ShaderStage::Fragment;
  sd.tgsi = kFs;
  g::IShaderModule* fs = dev.create_shader_module(sd);
  CHECK(vs && fs);
  g::GraphicsPipelineDesc d = pipeline_desc(vs, fs);
  CHECK(dev.create_graphics_pipeline(d) != nullptr);
  g::GraphicsPipelineDesc wrong = d;
  wrong.vertex_shader = fs;
  CHECK(dev.create_graphics_pipeline(wrong) == nullptr);
  wrong = d;
  wrong.attribute_count = 0;   // the shader reads IN[0]
  CHECK(dev.create_graphics_pipeline(wrong) == nullptr);
  wrong = d;
  wrong.attributes[0].format = g::VertexFormat::Unorm8x3;   // three bytes are no single fetch
  CHECK(dev.create_graphics_pipeline(wrong) == nullptr);
  wrong = d;
  wrong.stencil.enable = true;
  CHECK(dev.create_graphics_pipeline(wrong) == nullptr);
  wrong = d;
  wrong.attributes[1] = d.attributes[0];   // the same location twice
  wrong.attribute_count = 2;
  CHECK(dev.create_graphics_pipeline(wrong) == nullptr);
}

struct Setup {
  FakeQueue q;
  AmdPolarisGraphicsDevice dev;
  g::IShaderModule *vs = nullptr, *fs = nullptr, *fs_tex = nullptr;
  g::IPipeline *pipeline = nullptr, *textured = nullptr;
  g::IBuffer *vertices = nullptr, *indices = nullptr;
  g::IImage *target = nullptr, *texture = nullptr;
  Setup() : dev(g_alloc, chip_of(Chip::Polaris10), q) {
    CHECK(dev.initialize());
    g::ShaderModuleDesc sd;
    sd.stage = g::ShaderStage::Vertex;
    sd.tgsi = kVs;
    vs = dev.create_shader_module(sd);
    sd.stage = g::ShaderStage::Fragment;
    sd.tgsi = kFs;
    fs = dev.create_shader_module(sd);
    sd.tgsi = kFsTex;
    fs_tex = dev.create_shader_module(sd);
    CHECK(vs && fs && fs_tex);
    g::GraphicsPipelineDesc d = pipeline_desc(vs, fs);
    d.alpha_blend = true;
    d.cull_mode = g::CullMode::None;
    pipeline = dev.create_graphics_pipeline(d);
    g::GraphicsPipelineDesc t = pipeline_desc(vs, fs_tex);
    t.texture_count = 1;
    t.front_face = g::FrontFace::Clockwise;
    textured = dev.create_graphics_pipeline(t);
    CHECK(pipeline && textured);
    vertices = dev.create_buffer(16 * 8, g::kBufferVertex);
    indices = dev.create_buffer(12, g::kBufferIndex);
    g::ImageDesc desc;
    desc.extent = {64, 32};
    desc.format = g::Format::B8G8R8A8Unorm;
    desc.usage = g::kImageColorAttachment | g::kImageSampled;
    target = dev.create_image(desc);
    desc.extent = {16, 16};
    desc.format = g::Format::R8G8B8A8Unorm;
    desc.usage = g::kImageSampled;
    texture = dev.create_image(desc);
    CHECK(vertices && indices && target && texture);
  }
};

g::RenderPassBegin pass_of(g::IImage* image, bool clear) {
  g::RenderPassBegin p;
  p.color = image;
  p.clear_color = clear;
  p.clear_color_value = g::Vec4{0.0f, 1.0f, 0.0f, 1.0f};
  return p;
}

void test_clear() {
  Setup s;
  g::ICommandBuffer* cb = s.dev.create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, true));
  cb->end_render_pass();
  cb->end();
  CHECK(s.dev.submit(cb));
  if (s.dev.failure() != GdFailure::None) printf("  failure %s at line %u\n", gd_failure_name(s.dev.failure()), s.dev.last_submit_failure());
  CHECK(s.dev.failure() == GdFailure::None);
  CHECK(s.q.runs == 1 && s.q.fills == 1);
  std::vector<uint32_t> back(64 * 32);
  CHECK(s.target->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  bool all = true;
  for (uint32_t v : back) all = all && v == 0xFF00FF00u;
  CHECK(all);
  // The colour target registers: base, pitch and slice in 8 x 8 tiles, the linear tile index, the BGRA swap.
  CHECK(s.q.reg(gfx3d::CB_COLOR0_BASE.kIndex) == static_cast<uint32_t>(s.dev.gpu_address(s.target) >> 8));
  CHECK(s.q.reg(gfx3d::CB_COLOR0_PITCH.kIndex) == 64 / 8 - 1);
  CHECK(s.q.reg(gfx3d::CB_COLOR0_SLICE.kIndex) == 64 * 32 / 64 - 1);
  CHECK(gfx3d::CB_COLOR0_ATTRIB.TILE_MODE_INDEX.get(s.q.reg(gfx3d::CB_COLOR0_ATTRIB.kIndex)) == s.dev.linear_tile_index());
  CHECK(s.q.reg(gfx3d::PA_SC_WINDOW_SCISSOR_BR.kIndex) == (64u | 32u << 16));
  CHECK(s.q.reg(gfx3d::CB_TARGET_MASK.kIndex) == 0xF);
  CHECK(s.dev.last_job().passes == 1 && s.dev.last_job().clears == 1 && s.dev.last_job().draws == 0);
  CHECK(s.dev.last_job().ib_dwords % 8 == 0);
  // Without a clear: no fill.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->end_render_pass();
  cb->end();
  CHECK(s.dev.submit(cb));
  CHECK(s.q.fills == 1);
  // An R8G8B8A8 target is filled in its byte order (read back as the same 0xAARRGGBB).
  g::ImageDesc desc;
  desc.extent = {8, 8};
  desc.format = g::Format::R8G8B8A8Unorm;
  desc.usage = g::kImageColorAttachment;
  g::IImage* rgba = s.dev.create_image(desc);
  g::RenderPassBegin p = pass_of(rgba, true);
  p.clear_color_value = g::Vec4{1.0f, 0.0f, 0.5f, 0.25f};
  cb->begin();
  cb->begin_render_pass(p);
  cb->end_render_pass();
  cb->end();
  CHECK(s.dev.submit(cb));
  std::vector<uint32_t> px(64);
  CHECK(rgba->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(px[0] == 0x40FF0080u && px[63] == 0x40FF0080u);
  const uint8_t* mem = s.q.at(s.dev.gpu_address(rgba), 4);
  CHECK(mem && mem[0] == 0xFF && mem[1] == 0 && mem[2] == 0x80 && mem[3] == 0x40);
}

void test_draws() {
  Setup s;
  const float constants[4] = {0.25f, 0.5f, 0.75f, 1.0f};
  g::ICommandBuffer* cb = s.dev.create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, true));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices, 16);
  cb->push_constants(constants, sizeof(constants));
  cb->draw(3, 2);
  cb->bind_index_buffer(s.indices, g::IndexType::Uint16, 2);
  cb->draw_indexed(3, 1, 1);
  cb->end_render_pass();
  cb->end();
  CHECK(s.dev.submit(cb));
  CHECK(s.q.draws.size() == 2);
  if (s.q.draws.size() == 2) {
    const Draw& a = s.q.draws[0];
    CHECK(a.op == pm4::kOpDrawIndexAuto && a.count == 3);
    // The user SGPRs of both stages: s[0:1] the constants, s[2:3] the table.
    const uint64_t constants_gpu = a.regs.at(0x2C4C) | uint64_t{a.regs.at(0x2C4D)} << 32;
    const uint64_t table = a.regs.at(0x2C4E) | uint64_t{a.regs.at(0x2C4F)} << 32;
    CHECK(a.regs.at(0x2C0C) == a.regs.at(0x2C4C) && a.regs.at(0x2C0E) == a.regs.at(0x2C4E));
    CHECK(table % 256 == 0);
    CHECK(s.q.read32(constants_gpu) == fbits(0.25f) && s.q.read32(constants_gpu + 12) == fbits(1.0f));
    // V# 0: the buffer from offset 16 plus first vertex 2 at stride 16; 16-byte stride; records left in the buffer.
    const uint64_t va = s.q.read32(table) | uint64_t{s.q.read32(table + 4) & 0xFFFF} << 32;
    CHECK(va == s.dev.gpu_address(s.vertices) + 16 + 2 * 16);
    CHECK((s.q.read32(table + 4) >> 16 & 0x3FFF) == 16);
    CHECK(s.q.read32(table + 8) == (128 - 48) / 16);
    // The programs, the viewport and the rasteriser.
    CHECK(a.regs.count(gfx3d::SPI_SHADER_PGM_LO_VS.kIndex) && a.regs.count(gfx3d::SPI_SHADER_PGM_LO_PS.kIndex));
    CHECK(a.regs.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex) == fbits(32.0f));
    CHECK(a.regs.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex + 1) == fbits(32.0f));   // XOFFSET
    CHECK(a.regs.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex + 2) == fbits(16.0f));   // YSCALE
    CHECK(a.regs.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex + 4) == fbits(1.0f));    // ZSCALE
    CHECK(a.regs.at(gfx3d::PA_SU_SC_MODE_CNTL.kIndex) == 0);   // no culling, counter-clockwise front
    CHECK(gfx3d::CB_BLEND0_CONTROL.ENABLE.get(a.regs.at(gfx3d::CB_BLEND0_CONTROL.kIndex)) == 1);
    CHECK(a.regs.at(gfx3d::SPI_SHADER_COL_FORMAT.kIndex) != 0);
    CHECK(gfx3d::SPI_PS_IN_CONTROL.NUM_INTERP.get(a.regs.at(gfx3d::SPI_PS_IN_CONTROL.kIndex)) == 1);
    const Draw& b = s.q.draws[1];
    CHECK(b.op == pm4::kOpDrawIndex2 && b.count == 3);
    CHECK(b.index_base == s.dev.gpu_address(s.indices) + 2 + 1 * 2);
    // The indexed draw's vertex offset 1 moves the V# base.
    const uint64_t table2 = b.regs.at(0x2C4E) | uint64_t{b.regs.at(0x2C4F)} << 32;
    CHECK(table2 != table);
    CHECK(s.q.read32(table2) == static_cast<uint32_t>(s.dev.gpu_address(s.vertices) + 16 + 16));
  }
  CHECK(s.dev.last_job().draws == 2);
  // Viewport and scissor commands.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->set_viewport(g::Viewport{8, 4, 16, 8, 0.25f, 0.75f});
  cb->set_scissor(g::Rect2D{-5, 2, 100, 10});
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(s.dev.submit(cb));
  if (s.q.draws.size() == 1) {
    const auto& r = s.q.draws[0].regs;
    CHECK(r.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex) == fbits(8.0f) && r.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex + 1) == fbits(16.0f));
    CHECK(r.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex + 3) == fbits(8.0f));   // YOFFSET 4 + 4
    CHECK(r.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex + 4) == fbits(0.5f) && r.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex + 5) == fbits(0.25f));
    CHECK(r.at(gfx3d::PA_SC_VPORT_SCISSOR_0_TL.kIndex) == (0u | 2u << 16 | 1u << 31));
    CHECK(r.at(gfx3d::PA_SC_VPORT_SCISSOR_0_TL.kIndex + 1) == (64u | 12u << 16));
  } else {
    CHECK(!"one draw");
  }
}

void test_textures() {
  Setup s;
  g::ICommandBuffer* cb = s.dev.create_command_buffer();
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Linear;
  sampler.address_u = g::AddressMode::ClampToEdge;
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.textured);
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_texture(0, s.texture, sampler);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(s.dev.submit(cb));
  CHECK(s.q.draws.size() == 1);
  if (s.q.draws.size() == 1) {
    const auto& r = s.q.draws[0].regs;
    const uint64_t table = r.at(0x2C4E) | uint64_t{r.at(0x2C4F)} << 32;
    CHECK(s.q.read32(table + 256) == static_cast<uint32_t>(s.dev.gpu_address(s.texture) >> 8));
    CHECK(s.q.read32(table + 768) != 0 || s.q.read32(table + 768 + 8) != 0);   // S#: clamp X / filters set
    CHECK((s.q.read32(table + 768) & 7) == 2);                               // CLAMP_X: clamp to the last texel
    CHECK(gfx3d::PA_SU_SC_MODE_CNTL.FACE.get(r.at(gfx3d::PA_SU_SC_MODE_CNTL.kIndex)) == 1);   // clockwise front
    CHECK(gfx3d::PA_SU_SC_MODE_CNTL.CULL_BACK.get(r.at(gfx3d::PA_SU_SC_MODE_CNTL.kIndex)) == 1);
  }
  // No texture bound: refused.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.textured);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::TextureRefused && s.dev.last_submit_failure() != 0);
  // Sampling the target of the pass: refused.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.textured);
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_texture(0, s.target, sampler);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadPass);
  // A custom border colour cannot be expressed.
  g::SamplerDesc custom = sampler;
  custom.custom_border = true;
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.textured);
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_texture(0, s.texture, custom);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::TextureRefused);
}

void test_refusals() {
  Setup s;
  g::ICommandBuffer* cb = s.dev.create_command_buffer();
  // A draw outside a pass.
  cb->begin();
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadDraw);
  // No vertex buffer.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.pipeline);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadDraw);
  // Indices outside the index buffer.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_index_buffer(s.indices, g::IndexType::Uint32);
  cb->draw_indexed(4);
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadDraw);
  // Patches and the adjacency lists need stages the device does not offer.
  for (g::PrimitiveTopology t : {g::PrimitiveTopology::PatchList, g::PrimitiveTopology::LineListAdjacency, g::PrimitiveTopology::TriangleListAdjacency}) {
    cb->begin();
    cb->begin_render_pass(pass_of(s.target, false));
    cb->bind_pipeline(s.pipeline);
    cb->bind_vertex_buffer(s.vertices);
    cb->set_primitive_topology(t);
    cb->draw(6);
    cb->end_render_pass();
    cb->end();
    CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::Unsupported);
  }
  // A pass not ended.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadPass);
  // A target that is not a colour attachment.
  cb->begin();
  cb->begin_render_pass(pass_of(s.texture, false));
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadPass);
  // Not one of its command buffers.
  CHECK(!s.dev.submit(nullptr) && s.dev.failure() == GdFailure::NotRecorded);
  // The queue fails the job.
  s.q.fail_run = true;
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, true));
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::JobFailed);
  s.q.fail_run = false;
  // No memory for the arena.
  s.q.fail_allocate_over = 4096;
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::OutOfMemory);
  s.q.fail_allocate_over = 0;
  CHECK(s.dev.submit(cb));
  // Nothing of the failed submits is left allocated: the blocks are the resources, the scratch block and nothing else.
  const size_t blocks = s.q.blocks.size();
  CHECK(!s.dev.submit(nullptr));
  CHECK(s.q.blocks.size() == blocks);
}

// copy_image (11.5): CP DMA copies between two images of one format, row by row for a region and in one run for whole rows; what was
// cleared before is copied, the caches are invalidated after; the refusals.
void test_copy() {
  Setup s;
  g::ImageDesc desc;
  desc.extent = {64, 32};
  desc.format = g::Format::B8G8R8A8Unorm;
  desc.usage = g::kImageColorAttachment | g::kImageSampled;
  g::IImage* copy = s.dev.create_image(desc);
  CHECK(copy != nullptr);
  CHECK(copy->copies_from(*s.target));
  CHECK(!copy->copies_from(*copy));
  CHECK(!copy->copies_from(*s.texture));   // another format
  std::vector<uint32_t> pattern(64 * 32);
  for (uint32_t i = 0; i < pattern.size(); ++i) pattern[i] = 0x01000000u * (i & 0x7F) + i;
  CHECK(s.target->write_pixels(ArrayView<const uint32_t>(pattern.data(), pattern.size())));
  g::ICommandBuffer* cb = s.dev.create_command_buffer();
  // A region: rows of 10 texels from (1, 1) to (4, 2).
  cb->begin();
  cb->copy_image(copy, 0, 0, 4, 2, s.target, 0, 0, g::Rect2D{1, 1, 10, 5});
  cb->end();
  const uint32_t fills_before = s.q.fills;
  const bool copied = s.dev.submit(cb);
  if (!copied) printf("  copy: %s at line %u\n", gd_failure_name(s.dev.failure()), s.dev.last_submit_failure());
  CHECK(copied);
  CHECK(s.q.copies == 5 && s.q.synced_copies == 5 && s.q.fills == fills_before);
  CHECK(s.dev.last_job().copies == 1);
  std::vector<uint32_t> back(64 * 32);
  CHECK(copy->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  bool right = true;
  for (uint32_t y = 0; y < 32; ++y) {
    for (uint32_t x = 0; x < 64; ++x) {
      const bool inside = x >= 4 && x < 14 && y >= 2 && y < 7;
      const uint32_t expected = inside ? pattern[(y - 1) * 64 + (x - 3)] : 0;
      right = right && back[y * 64 + x] == expected;
    }
  }
  CHECK(right);
  // The copy is followed by an ACQUIRE_MEM or SURFACE_SYNC (the cache actions) before the IB ends.
  bool sync_after = false;
  for (uint32_t op : s.q.ops) sync_after = sync_after || op == pm4::kOpAcquireMem || op == pm4::kOpSurfaceSync;
  CHECK(sync_after);
  // A pass that clears the source, then the whole image: one run (whole rows of the same pitch), the clear copied.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, true));
  cb->end_render_pass();
  cb->copy_image(copy, 0, 0, 0, 0, s.target, 0, 0, g::Rect2D{0, 0, 64, 32});
  cb->end();
  CHECK(s.dev.submit(cb));
  CHECK(s.q.copies == 1 && s.q.fills == 1);
  CHECK(copy->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  bool green = true;
  for (uint32_t v : back) green = green && v == 0xFF00FF00u;
  CHECK(green);
  // Refusals: another format, outside either image, a level or layer that does not exist, inside a pass, the image itself.
  struct Bad {
    g::IImage* dst;
    g::IImage* src;
    uint32_t level, layer, x, y;
    g::Rect2D region;
  };
  const Bad bad[] = {
      {copy, s.texture, 0, 0, 0, 0, {0, 0, 4, 4}},     {copy, s.target, 0, 0, 0, 0, {60, 0, 5, 1}},
      {copy, s.target, 0, 0, 60, 0, {0, 0, 5, 1}},     {copy, s.target, 0, 0, 0, 30, {0, 0, 1, 3}},
      {copy, s.target, 0, 0, 0, 0, {-1, 0, 2, 2}},     {copy, s.target, 1, 0, 0, 0, {0, 0, 1, 1}},
      {copy, s.target, 0, 1, 0, 0, {0, 0, 1, 1}},      {copy, copy, 0, 0, 8, 8, {0, 0, 1, 1}},
  };
  for (const Bad& b : bad) {
    cb->begin();
    cb->copy_image(b.dst, b.level, b.layer, b.x, b.y, b.src, 0, 0, b.region);
    cb->end();
    CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadDraw);
  }
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->copy_image(copy, 0, 0, 0, 0, s.target, 0, 0, g::Rect2D{0, 0, 1, 1});
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadPass);
  // An empty region copies nothing and succeeds.
  cb->begin();
  cb->copy_image(copy, 0, 0, 0, 0, s.target, 0, 0, g::Rect2D{0, 0, 0, 4});
  cb->end();
  CHECK(s.dev.submit(cb) && s.q.copies == 0);
  s.dev.destroy_image(copy);
}

// Depth images (11.3; SouthernSeaIslands.md 9.8, 9.9): a D32Float image 1D thin tiled with depth micro tiles, written and read by the
// CPU through the detiling; a pass with it cleared by CP DMA, its DB registers, the pipelines' DB_DEPTH_CONTROL in passes with and
// without it, the DB flush at the end of the pass, the viewport's depth range; the refusals.
void test_depth() {
  Setup s;
  g::ImageDesc desc;
  desc.extent = {100, 50};
  desc.format = g::Format::D32Float;
  desc.usage = g::kImageDepthAttachment;
  g::IImage* depth = s.dev.create_image(desc);
  CHECK(depth != nullptr);
  if (depth == nullptr) return;
  // 1D thin layout: the pitch 104 (100 to 8, a slice of 104 * 56 * 4 bytes is a multiple of 256), 56 rows.
  CHECK(s.dev.image_pitch(depth) == 104);
  std::vector<uint32_t> px(100 * 50);
  CHECK(!depth->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(!depth->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  CHECK(!depth->copies_from(*s.target) && !s.target->copies_from(*depth));
  std::vector<float> values(100 * 50), back(100 * 50);
  for (uint32_t i = 0; i < values.size(); ++i) values[i] = static_cast<float>(i) / 8192.0f;
  CHECK(depth->write_depth_subresource(0, 0, ArrayView<const float>(values.data(), values.size()), {}));
  CHECK(depth->read_depth_subresource(0, 0, ArrayView<float>(back.data(), back.size()), {}));
  CHECK(back == values);
  // (9, 17) is in micro tile 2 * 13 + 1 at element 3 (x0 y0); (0, 0) at the base; (1, 0) next to it; (0, 1) after that.
  const uint64_t base = s.dev.gpu_address(depth);
  CHECK(s.q.read32(base + 27 * 256 + 3 * 4) == fbits(values[17 * 100 + 9]));
  CHECK(s.q.read32(base) == fbits(values[0]) && s.q.read32(base + 4) == fbits(values[1]) && s.q.read32(base + 8) == fbits(values[100]));
  CHECK(s.q.read32(base + 256) == fbits(values[8]));   // the next micro tile along the row
  // The refusals of the plane accessors.
  uint8_t stencil[4];
  CHECK(!depth->read_depth_subresource(0, 0, ArrayView<float>(back.data(), back.size()), ArrayView<uint8_t>(stencil, 4)));
  CHECK(!depth->read_depth_subresource(1, 0, ArrayView<float>(back.data(), back.size()), {}));
  CHECK(!depth->read_depth_subresource(0, 1, ArrayView<float>(back.data(), back.size()), {}));
  CHECK(!depth->read_depth_subresource(0, 0, ArrayView<float>(back.data(), 10), {}));
  CHECK(!depth->write_depth_subresource(0, 0, ArrayView<const float>(values.data(), 10), {}));
  CHECK(!s.target->read_depth_subresource(0, 0, ArrayView<float>(back.data(), back.size()), {}));
  CHECK(depth->read_depth_subresource(0, 0, {}, {}));   // nothing asked: nothing read
  // A pipeline with the depth test and writes.
  g::GraphicsPipelineDesc d = pipeline_desc(s.vs, s.fs);
  d.depth_test = true;
  d.depth_write = true;
  g::IPipeline* tested = s.dev.create_graphics_pipeline(d);
  d.depth_write = false;
  g::IPipeline* read_only = s.dev.create_graphics_pipeline(d);
  CHECK(tested && read_only);
  g::ICommandBuffer* cb = s.dev.create_command_buffer();
  cb->begin();
  g::RenderPassBegin p = pass_of(s.target, false);
  p.depth = depth;
  p.clear_depth = true;
  p.clear_depth_value = 0.25f;
  cb->begin_render_pass(p);
  cb->bind_pipeline(tested);
  cb->bind_vertex_buffer(s.vertices);
  cb->set_viewport(g::Viewport{0, 0, 64, 32, 0.75f, 0.25f});
  cb->draw(3);
  cb->bind_pipeline(read_only);
  cb->draw(3);
  cb->bind_pipeline(s.pipeline);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  const bool submitted = s.dev.submit(cb);
  if (!submitted) printf("  depth pass: %s at line %u\n", gd_failure_name(s.dev.failure()), s.dev.last_submit_failure());
  CHECK(submitted);
  CHECK(s.q.fills == 1);
  CHECK(depth->read_depth_subresource(0, 0, ArrayView<float>(back.data(), back.size()), {}));
  bool cleared = true;
  for (float v : back) cleared = cleared && v == 0.25f;
  CHECK(cleared);
  CHECK(s.q.draws.size() == 3);
  if (s.q.draws.size() == 3) {
    const auto& r = s.q.draws[0].regs;
    const TileMode mode = decode_tile_mode(chip_info(Chip::Polaris10).tile_table->tile[s.dev.depth_tile_index()]);
    CHECK(gfx3d::DB_Z_INFO.FORMAT.get(r.at(gfx3d::DB_Z_INFO.kIndex)) == gfx3d::ZFormat::Z_32_FLOAT);
    CHECK(gfx3d::DB_Z_INFO.TILE_MODE_INDEX.get(r.at(gfx3d::DB_Z_INFO.kIndex)) == s.dev.depth_tile_index());
    CHECK(gfx3d::DB_Z_INFO.TILE_SURFACE_ENABLE.get(r.at(gfx3d::DB_Z_INFO.kIndex)) == 0);
    CHECK(64u << gfx3d::DB_Z_INFO.TILE_SPLIT.get(r.at(gfx3d::DB_Z_INFO.kIndex)) == mode.tile_split_bytes);
    CHECK(r.at(gfx3d::DB_STENCIL_INFO.kIndex) == 0);
    CHECK(gfx3d::DB_DEPTH_INFO.ARRAY_MODE.get(r.at(gfx3d::DB_DEPTH_INFO.kIndex)) == static_cast<uint32_t>(ArrayMode::Tiled1dThin1));
    CHECK(gfx3d::DB_DEPTH_INFO.PIPE_CONFIG.get(r.at(gfx3d::DB_DEPTH_INFO.kIndex)) == mode.pipe_config);
    CHECK(gfx3d::DB_DEPTH_INFO.ADDR5_SWIZZLE_MASK.get(r.at(gfx3d::DB_DEPTH_INFO.kIndex)) == 1);
    CHECK(r.at(gfx3d::DB_Z_READ_BASE.kIndex) == static_cast<uint32_t>(base >> 8));
    CHECK(r.at(gfx3d::DB_Z_WRITE_BASE.kIndex) == static_cast<uint32_t>(base >> 8));
    CHECK(r.at(gfx3d::DB_DEPTH_SIZE.kIndex) == (12u | 6u << 11));   // 104 / 8 - 1, 56 / 8 - 1
    CHECK(r.at(gfx3d::DB_DEPTH_SLICE.kIndex) == 104u * 56 / 64 - 1);
    CHECK(r.at(gfx3d::DB_HTILE_SURFACE.kIndex) == 0);
    CHECK(r.at(gfx3d::DB_DEPTH_CLEAR.kIndex) == fbits(0.25f));
    CHECK(gfx3d::DB_RENDER_OVERRIDE.FORCE_HIZ_ENABLE.get(r.at(gfx3d::DB_RENDER_OVERRIDE.kIndex)) == gfx3d::ForceControl::FORCE_DISABLE);
    // Test and write, LEQUAL; then test only; then neither.
    CHECK(r.at(gfx3d::DB_DEPTH_CONTROL.kIndex) == (gfx3d::DB_DEPTH_CONTROL.Z_ENABLE.put(1) | gfx3d::DB_DEPTH_CONTROL.Z_WRITE_ENABLE.put(1) |
                                                   gfx3d::DB_DEPTH_CONTROL.ZFUNC.put(gfx3d::CompareFrag::FRAG_LEQUAL)));
    CHECK(s.q.draws[1].regs.at(gfx3d::DB_DEPTH_CONTROL.kIndex) ==
          (gfx3d::DB_DEPTH_CONTROL.Z_ENABLE.put(1) | gfx3d::DB_DEPTH_CONTROL.ZFUNC.put(gfx3d::CompareFrag::FRAG_LEQUAL)));
    CHECK(s.q.draws[2].regs.at(gfx3d::DB_DEPTH_CONTROL.kIndex) == 0);
    // The viewport's depth range given backwards: scale -0.5, offset 0.75, the clamp 0.25 .. 0.75.
    CHECK(r.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex + 4) == fbits(-0.5f) && r.at(gfx3d::PA_CL_VPORT_XSCALE.kIndex + 5) == fbits(0.75f));
    CHECK(r.at(gfx3d::PA_SC_VPORT_ZMIN_0.kIndex) == fbits(0.25f) && r.at(gfx3d::PA_SC_VPORT_ZMIN_0.kIndex + 1) == fbits(0.75f));
  }
  // The end of the pass flushes the DB as well as the CB (DB_ACTION_ENA, bit 26 of CP_COHER_CNTL).
  bool db_flushed = false;
  for (uint32_t c : s.q.coher) db_flushed = db_flushed || ((c >> 26) & 1);
  CHECK(db_flushed);
  // The same pipeline in a pass without a depth image: the DB is off and the test is not enabled.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(tested);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(s.dev.submit(cb));
  if (s.q.draws.size() == 1) {
    CHECK(s.q.draws[0].regs.at(gfx3d::DB_DEPTH_CONTROL.kIndex) == 0);
    CHECK(s.q.draws[0].regs.at(gfx3d::DB_Z_INFO.kIndex) == 0);
  }
  bool db_flush_without = false;
  for (uint32_t c : s.q.coher) db_flush_without = db_flush_without || ((c >> 26) & 1);
  CHECK(!db_flush_without);
  // Without a clear the depth stays.
  CHECK(depth->write_depth_subresource(0, 0, ArrayView<const float>(values.data(), values.size()), {}));
  cb->begin();
  p.clear_depth = false;
  cb->begin_render_pass(p);
  cb->end_render_pass();
  cb->end();
  CHECK(s.dev.submit(cb));
  CHECK(depth->read_depth_subresource(0, 0, ArrayView<float>(back.data(), back.size()), {}));
  CHECK(back == values);
  // A depth image smaller than the colour target, and a colour image as the depth target: refused.
  desc.extent = {32, 32};
  g::IImage* small = s.dev.create_image(desc);
  CHECK(small != nullptr);
  for (g::IImage* wrong : {small, s.texture}) {
    cb->begin();
    p.depth = wrong;
    cb->begin_render_pass(p);
    cb->end_render_pass();
    cb->end();
    CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadPass);
  }
  // A depth image as the colour target.
  cb->begin();
  cb->begin_render_pass(pass_of(depth, true));
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadPass);
  s.dev.destroy_image(small);
  s.dev.destroy_image(depth);
}

// kFeatureBlendState: CB_BLEND0_CONTROL from the blend state (factors, combine functions, Min / Max with ONE factors), the write mask
// in CB_TARGET_MASK (again after a pass that wrote it), the constant colour, depth_compare; dual-source factors refused.
void test_blend_state() {
  Setup s;
  g::GraphicsPipelineDesc d = pipeline_desc(s.vs, s.fs);
  d.blend.custom = true;
  d.blend.enable = true;
  d.blend.src_color = g::BlendFactor::SrcColor;
  d.blend.dst_color = g::BlendFactor::InvDstAlpha;
  d.blend.color_op = g::BlendOp::ReverseSubtract;
  d.blend.src_alpha = g::BlendFactor::ConstantAlpha;
  d.blend.dst_alpha = g::BlendFactor::Zero;
  d.blend.alpha_op = g::BlendOp::Max;
  d.blend.write_mask = 0x5;
  d.blend.constant[0] = 0.5f;
  d.blend.constant[1] = 0.25f;
  d.blend.constant[2] = 1.0f;
  d.blend.constant[3] = 0.75f;
  d.depth_compare = g::CompareOp::Greater;
  g::IPipeline* custom = s.dev.create_graphics_pipeline(d);
  g::GraphicsPipelineDesc off = pipeline_desc(s.vs, s.fs);
  off.blend.custom = true;
  off.blend.enable = false;
  off.blend.write_mask = 0x8;
  off.alpha_blend = true;   // ignored: the custom state decides
  g::IPipeline* masked = s.dev.create_graphics_pipeline(off);
  g::GraphicsPipelineDesc dual = d;
  dual.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(s.dev.create_graphics_pipeline(dual) == nullptr);
  CHECK(custom && masked);
  // A depth test with depth_compare.
  g::ImageDesc dd;
  dd.extent = {64, 32};
  dd.format = g::Format::D32Float;
  dd.usage = g::kImageDepthAttachment;
  g::IImage* depth = s.dev.create_image(dd);
  CHECK(depth != nullptr);
  g::GraphicsPipelineDesc tested = d;
  tested.depth_test = true;
  g::IPipeline* greater = s.dev.create_graphics_pipeline(tested);
  CHECK(greater != nullptr);
  g::ICommandBuffer* cb = s.dev.create_command_buffer();
  cb->begin();
  for (uint32_t pass = 0; pass < 2; ++pass) {
    g::RenderPassBegin p = pass_of(s.target, false);
    p.depth = depth;
    cb->begin_render_pass(p);
    cb->bind_vertex_buffer(s.vertices);
    cb->bind_pipeline(custom);
    cb->draw(3);
    cb->bind_pipeline(masked);
    cb->draw(3);
    cb->bind_pipeline(greater);
    cb->draw(3);
    cb->end_render_pass();
  }
  cb->end();
  const bool submitted = s.dev.submit(cb);
  if (!submitted) printf("  blend: %s at line %u\n", gd_failure_name(s.dev.failure()), s.dev.last_submit_failure());
  CHECK(submitted);
  CHECK(s.q.draws.size() == 6);
  if (s.q.draws.size() == 6) {
    using namespace gfx3d;
    const uint32_t expected = CB_BLEND0_CONTROL.COLOR_SRCBLEND.put(BlendOp::BLEND_SRC_COLOR) |
                              CB_BLEND0_CONTROL.COLOR_DESTBLEND.put(BlendOp::BLEND_ONE_MINUS_DST_ALPHA) |
                              CB_BLEND0_CONTROL.COLOR_COMB_FCN.put(CombFunc::COMB_DST_MINUS_SRC) |
                              CB_BLEND0_CONTROL.ALPHA_SRCBLEND.put(BlendOp::BLEND_ONE) | CB_BLEND0_CONTROL.ALPHA_DESTBLEND.put(BlendOp::BLEND_ONE) |
                              CB_BLEND0_CONTROL.ALPHA_COMB_FCN.put(CombFunc::COMB_MAX_DST_SRC) | CB_BLEND0_CONTROL.SEPARATE_ALPHA_BLEND.put(1) |
                              CB_BLEND0_CONTROL.ENABLE.put(1);
    for (uint32_t pass = 0; pass < 2; ++pass) {
      const auto& a = s.q.draws[pass * 3].regs;
      CHECK(a.at(CB_BLEND0_CONTROL.kIndex) == expected);
      CHECK(a.at(CB_TARGET_MASK.kIndex) == 0x5);   // also in the second pass, whose begin wrote 0xF
      CHECK(a.at(CB_BLEND_RED.kIndex) == fbits(0.5f) && a.at(CB_BLEND_RED.kIndex + 1) == fbits(0.25f));
      CHECK(a.at(CB_BLEND_RED.kIndex + 2) == fbits(1.0f) && a.at(CB_BLEND_RED.kIndex + 3) == fbits(0.75f));
      CHECK(a.at(DB_DEPTH_CONTROL.kIndex) == 0);   // no depth test in this pipeline
      const auto& b = s.q.draws[pass * 3 + 1].regs;
      CHECK(b.at(CB_BLEND0_CONTROL.kIndex) == (CB_BLEND0_CONTROL.COLOR_SRCBLEND.put(BlendOp::BLEND_ONE) |
                                               CB_BLEND0_CONTROL.ALPHA_SRCBLEND.put(BlendOp::BLEND_ONE)));
      CHECK(b.at(CB_TARGET_MASK.kIndex) == 0x8);
      const auto& c = s.q.draws[pass * 3 + 2].regs;
      CHECK(c.at(DB_DEPTH_CONTROL.kIndex) == (DB_DEPTH_CONTROL.Z_ENABLE.put(1) | DB_DEPTH_CONTROL.ZFUNC.put(CompareFrag::FRAG_GREATER)));
    }
  }
  // Every blend op and factor maps: Add / Subtract and the factor table, one pipeline each.
  const g::BlendOp ops[] = {g::BlendOp::Add, g::BlendOp::Subtract, g::BlendOp::ReverseSubtract, g::BlendOp::Min, g::BlendOp::Max};
  const uint32_t combine[] = {gfx3d::CombFunc::COMB_DST_PLUS_SRC, gfx3d::CombFunc::COMB_SRC_MINUS_DST, gfx3d::CombFunc::COMB_DST_MINUS_SRC,
                              gfx3d::CombFunc::COMB_MIN_DST_SRC, gfx3d::CombFunc::COMB_MAX_DST_SRC};
  const uint32_t factors[] = {gfx3d::BlendOp::BLEND_ZERO, gfx3d::BlendOp::BLEND_ONE, gfx3d::BlendOp::BLEND_SRC_COLOR,
                              gfx3d::BlendOp::BLEND_ONE_MINUS_SRC_COLOR, gfx3d::BlendOp::BLEND_SRC_ALPHA, gfx3d::BlendOp::BLEND_ONE_MINUS_SRC_ALPHA,
                              gfx3d::BlendOp::BLEND_DST_COLOR, gfx3d::BlendOp::BLEND_ONE_MINUS_DST_COLOR, gfx3d::BlendOp::BLEND_DST_ALPHA,
                              gfx3d::BlendOp::BLEND_ONE_MINUS_DST_ALPHA, gfx3d::BlendOp::BLEND_SRC_ALPHA_SATURATE,
                              gfx3d::BlendOp::BLEND_CONSTANT_COLOR, gfx3d::BlendOp::BLEND_ONE_MINUS_CONSTANT_COLOR,
                              gfx3d::BlendOp::BLEND_CONSTANT_ALPHA, gfx3d::BlendOp::BLEND_ONE_MINUS_CONSTANT_ALPHA};
  for (uint32_t k = 0; k < 15; ++k) {
    g::GraphicsPipelineDesc e = pipeline_desc(s.vs, s.fs);
    e.blend.custom = e.blend.enable = true;
    e.blend.src_color = static_cast<g::BlendFactor>(k);
    e.blend.dst_alpha = static_cast<g::BlendFactor>(14 - k);
    e.blend.color_op = ops[k % 3];
    e.blend.alpha_op = ops[k % 3];
    g::IPipeline* pipe = s.dev.create_graphics_pipeline(e);
    CHECK(pipe != nullptr);
    cb->begin();
    cb->begin_render_pass(pass_of(s.target, false));
    cb->bind_vertex_buffer(s.vertices);
    cb->bind_pipeline(pipe);
    cb->draw(3);
    cb->end_render_pass();
    cb->end();
    CHECK(s.dev.submit(cb) && s.q.draws.size() == 1);
    if (s.q.draws.size() == 1) {
      const uint32_t v = s.q.draws[0].regs.at(gfx3d::CB_BLEND0_CONTROL.kIndex);
      CHECK(gfx3d::CB_BLEND0_CONTROL.COLOR_SRCBLEND.get(v) == factors[k]);
      CHECK(gfx3d::CB_BLEND0_CONTROL.ALPHA_DESTBLEND.get(v) == factors[14 - k]);
      CHECK(gfx3d::CB_BLEND0_CONTROL.COLOR_COMB_FCN.get(v) == combine[k % 3]);
      CHECK(gfx3d::CB_BLEND0_CONTROL.ALPHA_COMB_FCN.get(v) == combine[k % 3]);
    }
    s.dev.destroy_pipeline(pipe);
  }
  s.dev.destroy_image(depth);
}

// kFeatureLines: LineList and PointList draw as DI_PT_LINELIST / DI_PT_POINTLIST, triangles again after; the line width and point
// size of one pixel (half sizes of 8 in 12.4 fixed point) and the diamond-exit line rule in the job's state; the pipeline states of
// the line, fill and point features the device does not offer are refused.
void test_lines_points() {
  Setup s;
  g::ICommandBuffer* cb = s.dev.create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->set_primitive_topology(g::PrimitiveTopology::LineList);
  cb->draw(4);
  cb->set_primitive_topology(g::PrimitiveTopology::PointList);
  cb->draw(5);
  cb->bind_index_buffer(s.indices, g::IndexType::Uint16);
  cb->draw_indexed(6);
  cb->set_primitive_topology(g::PrimitiveTopology::TriangleList);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  const bool submitted = s.dev.submit(cb);
  if (!submitted) printf("  lines: %s at line %u\n", gd_failure_name(s.dev.failure()), s.dev.last_submit_failure());
  CHECK(submitted);
  constexpr uint32_t kPrimType = 0x30908 / 4;   // VGT_PRIMITIVE_TYPE (user config)
  CHECK(s.q.draws.size() == 4);
  if (s.q.draws.size() == 4) {
    using namespace gfx3d;
    CHECK(s.q.draws[0].regs.at(kPrimType) == VGT_DI_PRIM_TYPE::DI_PT_LINELIST && s.q.draws[0].count == 4);
    CHECK(s.q.draws[1].regs.at(kPrimType) == VGT_DI_PRIM_TYPE::DI_PT_POINTLIST && s.q.draws[1].count == 5);
    CHECK(s.q.draws[2].op == pm4::kOpDrawIndex2 && s.q.draws[2].regs.at(kPrimType) == VGT_DI_PRIM_TYPE::DI_PT_POINTLIST);
    CHECK(s.q.draws[3].regs.at(kPrimType) == VGT_DI_PRIM_TYPE::DI_PT_TRILIST);
    const auto& r = s.q.draws[0].regs;
    CHECK(r.at(PA_SU_POINT_SIZE.kIndex) == (8u | 8u << 16));
    CHECK(r.at(PA_SU_POINT_MINMAX.kIndex) == (8u | 8u << 16));
    CHECK(r.at(PA_SU_LINE_CNTL.kIndex) == 8u);
    CHECK(r.at(PA_SC_LINE_CNTL.kIndex) == PA_SC_LINE_CNTL.DX10_DIAMOND_TEST_ENA.put(1));
    CHECK(r.at(PA_SC_LINE_CNTL.kIndex) == 0x1000u);   // the golden value (GoldenRegisters, PA_SC_LINE_CNTL)
    CHECK(PA_CL_VS_OUT_CNTL.USE_VTX_POINT_SIZE.get(r.at(PA_CL_VS_OUT_CNTL.kIndex)) == 0);
  }
  // A new command buffer starts with triangles.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(s.dev.submit(cb) && s.q.draws.size() == 1);
  if (s.q.draws.size() == 1) CHECK(s.q.draws[0].regs.at(kPrimType) == gfx3d::VGT_DI_PRIM_TYPE::DI_PT_TRILIST);
  // Line modes, fill modes, sized points and logic operations are features the device does not offer.
  g::GraphicsPipelineDesc d = pipeline_desc(s.vs, s.fs);
  g::GraphicsPipelineDesc wrong = d;
  wrong.line_mode = g::LineMode::AlphaAntialiased;
  CHECK(s.dev.create_graphics_pipeline(wrong) == nullptr);
  wrong = d;
  wrong.fill_mode = g::FillMode::Wireframe;
  CHECK(s.dev.create_graphics_pipeline(wrong) == nullptr);
  wrong = d;
  wrong.points.enable = true;
  CHECK(s.dev.create_graphics_pipeline(wrong) == nullptr);
  wrong = d;
  wrong.logic_op_enable = true;
  CHECK(s.dev.create_graphics_pipeline(wrong) == nullptr);
}

const char kFsMrt3[] =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: MOV OUT[1], IN[0].yzwx\n"
    "  2: MOV OUT[2], IN[0].zwxy\n"
    "  3: END\n";
const char kFsBroadcast[] =
    "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: END\n";

// kFeatureMultipleTargets and kFeatureIndependentBlend: a pass of three targets of both formats, each cleared in its byte order and bound
// as CB_COLORn (n * 15 dwords on), the unused CB_COLORn_INFO off and turned off again by a later pass of one target; the pipeline's three
// colour exports (SPI_SHADER_COL_FORMAT, CB_SHADER_MASK), CB_BLENDn_CONTROL per target and the write masks in CB_TARGET_MASK; a pipeline of
// fewer targets than its pass; every refusal.
void test_multiple_targets() {
  using namespace gfx3d;
  Setup s;
  g::ShaderModuleDesc sd;
  sd.stage = g::ShaderStage::Fragment;
  sd.tgsi = kFsMrt3;
  g::IShaderModule* fs3 = s.dev.create_shader_module(sd);
  sd.tgsi = kFsBroadcast;
  g::IShaderModule* broadcast = s.dev.create_shader_module(sd);
  CHECK(fs3 && broadcast);
  g::ImageDesc desc;
  desc.extent = {64, 32};
  desc.usage = g::kImageColorAttachment | g::kImageSampled;
  desc.format = g::Format::R8G8B8A8Unorm;
  g::IImage* t1 = s.dev.create_image(desc);
  desc.format = g::Format::B8G8R8A8Unorm;
  g::IImage* t2 = s.dev.create_image(desc);
  desc.extent = {32, 32};
  g::IImage* small = s.dev.create_image(desc);
  CHECK(t1 && t2 && small);
  g::GraphicsPipelineDesc d = pipeline_desc(s.vs, fs3);
  d.color_target_count = 3;
  d.alpha_blend = true;
  d.independent_blend = true;
  d.target_blend[0].custom = true;   // target 1: additive, red and alpha only
  d.target_blend[0].enable = true;
  d.target_blend[0].src_color = g::BlendFactor::One;
  d.target_blend[0].dst_color = g::BlendFactor::One;
  d.target_blend[0].write_mask = 0x9;
  // target 2: not custom: no blending, every channel
  g::IPipeline* three = s.dev.create_graphics_pipeline(d);
  CHECK(three != nullptr);
  g::GraphicsPipelineDesc same = pipeline_desc(s.vs, fs3);   // without independent_blend: every target takes target 0's state
  same.color_target_count = 3;
  same.blend.custom = same.blend.enable = true;
  same.blend.src_color = g::BlendFactor::DstColor;
  same.blend.write_mask = 0x7;
  g::IPipeline* shared = s.dev.create_graphics_pipeline(same);
  CHECK(shared != nullptr);
  g::RenderPassBegin p = pass_of(s.target, true);
  p.clear_color_value = g::Vec4{1.0f, 0.0f, 0.5f, 0.25f};
  p.extra_colors[0] = t1;
  p.extra_colors[1] = t2;
  p.color_target_count = 3;
  g::ICommandBuffer* cb = s.dev.create_command_buffer();
  cb->begin();
  cb->begin_render_pass(p);
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_pipeline(three);
  cb->draw(3);
  cb->bind_pipeline(shared);
  cb->draw(3);
  cb->bind_pipeline(s.pipeline);   // one target of the three
  cb->draw(3);
  cb->end_render_pass();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.pipeline);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  const uint32_t fills = s.q.fills;
  const bool submitted = s.dev.submit(cb);
  if (!submitted) printf("  targets: %s at line %u\n", gd_failure_name(s.dev.failure()), s.dev.last_submit_failure());
  CHECK(submitted);
  CHECK(s.q.fills == fills + 3 && s.dev.last_job().clears == 3 && s.dev.last_job().passes == 2);
  // Every target holds the clear colour (read back as 0xAARRGGBB), each in its own byte order in memory.
  for (g::IImage* image : {s.target, t1, t2}) {
    std::vector<uint32_t> px(64 * 32);
    CHECK(image->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
    CHECK(px[0] == 0x40FF0080u && px[64 * 32 - 1] == 0x40FF0080u);
  }
  const uint8_t* m1 = s.q.at(s.dev.gpu_address(t1), 4);
  const uint8_t* m2 = s.q.at(s.dev.gpu_address(t2), 4);
  CHECK(m1 && m1[0] == 0xFF && m1[2] == 0x80);   // R G B A
  CHECK(m2 && m2[0] == 0x80 && m2[2] == 0xFF);   // B G R A
  CHECK(s.q.draws.size() == 4);
  if (s.q.draws.size() == 4) {
    const auto& a = s.q.draws[0].regs;
    for (uint32_t n = 0; n < 3; ++n) {
      g::IImage* image = n == 0 ? s.target : n == 1 ? t1 : t2;
      const uint32_t base = CB_COLOR0_BASE.kIndex + 15 * n;
      CHECK(a.at(base) == static_cast<uint32_t>(s.dev.gpu_address(image) >> 8));
      CHECK(a.at(base + 1) == 64 / 8 - 1);                                  // PITCH
      const uint32_t info = a.at(CB_COLOR0_INFO.kIndex + 15 * n);
      CHECK(CB_COLOR0_INFO.FORMAT.get(info) != 0);
      CHECK(CB_COLOR0_ATTRIB.TILE_MODE_INDEX.get(a.at(CB_COLOR0_ATTRIB.kIndex + 15 * n)) == s.dev.linear_tile_index());
    }
    // The two formats differ only in the swap.
    CHECK(CB_COLOR0_INFO.COMP_SWAP.get(a.at(CB_COLOR0_INFO.kIndex)) != CB_COLOR0_INFO.COMP_SWAP.get(a.at(CB_COLOR0_INFO.kIndex + 15)));
    CHECK(CB_COLOR1_BASE.kIndex == CB_COLOR0_BASE.kIndex + 15 && CB_COLOR7_INFO.kIndex == CB_COLOR0_INFO.kIndex + 105);
    for (uint32_t n = 3; n < 8; ++n) CHECK(a.at(CB_COLOR0_INFO.kIndex + 15 * n) == 0);   // turned off by the first pass
    // Three exports of 32_ABGR, all their channels.
    CHECK(a.at(SPI_SHADER_COL_FORMAT.kIndex) == (9u | 9u << 4 | 9u << 8));
    CHECK(a.at(CB_SHADER_MASK.kIndex) == 0xFFFu);
    CHECK(a.at(CB_TARGET_MASK.kIndex) == (0xFu | 0x9u << 4 | 0xFu << 8));
    CHECK(CB_BLEND0_CONTROL.ENABLE.get(a.at(CB_BLEND0_CONTROL.kIndex)) == 1 &&
          CB_BLEND0_CONTROL.COLOR_SRCBLEND.get(a.at(CB_BLEND0_CONTROL.kIndex)) == BlendOp::BLEND_SRC_ALPHA);   // alpha_blend on target 0
    CHECK(a.at(CB_BLEND0_CONTROL.kIndex + 1) == (CB_BLEND0_CONTROL.COLOR_SRCBLEND.put(BlendOp::BLEND_ONE) | CB_BLEND0_CONTROL.COLOR_DESTBLEND.put(BlendOp::BLEND_ONE) |
                                                 CB_BLEND0_CONTROL.COLOR_COMB_FCN.put(CombFunc::COMB_DST_PLUS_SRC) |
                                                 CB_BLEND0_CONTROL.ALPHA_SRCBLEND.put(BlendOp::BLEND_ONE) |
                                                 CB_BLEND0_CONTROL.ALPHA_DESTBLEND.put(BlendOp::BLEND_ZERO) |
                                                 CB_BLEND0_CONTROL.ALPHA_COMB_FCN.put(CombFunc::COMB_DST_PLUS_SRC) |
                                                 CB_BLEND0_CONTROL.SEPARATE_ALPHA_BLEND.put(1) | CB_BLEND0_CONTROL.ENABLE.put(1)));
    CHECK(a.at(CB_BLEND0_CONTROL.kIndex + 2) == (CB_BLEND0_CONTROL.COLOR_SRCBLEND.put(BlendOp::BLEND_ONE) | CB_BLEND0_CONTROL.ALPHA_SRCBLEND.put(BlendOp::BLEND_ONE)));
    // Without independent_blend: target 0's state on every target.
    const auto& b = s.q.draws[1].regs;
    CHECK(b.at(CB_BLEND0_CONTROL.kIndex) == b.at(CB_BLEND0_CONTROL.kIndex + 1) && b.at(CB_BLEND0_CONTROL.kIndex) == b.at(CB_BLEND0_CONTROL.kIndex + 2));
    CHECK(CB_BLEND0_CONTROL.COLOR_SRCBLEND.get(b.at(CB_BLEND0_CONTROL.kIndex + 2)) == BlendOp::BLEND_DST_COLOR);
    CHECK(b.at(CB_TARGET_MASK.kIndex) == 0x777u);
    // A pipeline of one target in the pass of three writes target 0 only.
    const auto& c = s.q.draws[2].regs;
    CHECK(c.at(CB_TARGET_MASK.kIndex) == 0xFu && c.at(CB_SHADER_MASK.kIndex) == 0xFu && c.at(SPI_SHADER_COL_FORMAT.kIndex) == 9u);
    // The pass of one target turns targets 1 and 2 off.
    const auto& e = s.q.draws[3].regs;
    CHECK(e.at(CB_COLOR0_INFO.kIndex + 15) == 0 && e.at(CB_COLOR0_INFO.kIndex + 30) == 0);
    CHECK(e.at(CB_COLOR0_BASE.kIndex) == static_cast<uint32_t>(s.dev.gpu_address(s.target) >> 8));
  }
  // The pipeline's targets must be in the pass.
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_pipeline(three);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadDraw);
  // Passes the device refuses: a gap, one image twice, a target of another size, a sampled-only image, more than eight targets.
  auto refused = [&](const g::RenderPassBegin& pass) {
    cb->begin();
    cb->begin_render_pass(pass);
    cb->end_render_pass();
    cb->end();
    return !s.dev.submit(cb) && s.dev.failure() == GdFailure::BadPass;
  };
  g::RenderPassBegin gap = pass_of(s.target, false);
  gap.extra_colors[1] = t1;
  CHECK(refused(gap));
  g::RenderPassBegin twice = pass_of(s.target, false);
  twice.extra_colors[0] = t1;
  twice.extra_colors[1] = t1;
  CHECK(refused(twice));
  twice.extra_colors[1] = s.target;
  CHECK(refused(twice));
  g::RenderPassBegin sized = pass_of(s.target, false);
  sized.extra_colors[0] = small;
  CHECK(refused(sized));
  g::RenderPassBegin sampled = pass_of(s.target, false);
  sampled.extra_colors[0] = s.texture;
  CHECK(refused(sampled));
  g::RenderPassBegin many = pass_of(s.target, false);
  many.color_target_count = 9;
  CHECK(refused(many));
  // Sampling any target of the pass.
  g::SamplerDesc sampler;
  cb->begin();
  g::RenderPassBegin two = pass_of(s.target, false);
  two.extra_colors[0] = t1;
  cb->begin_render_pass(two);
  cb->bind_vertex_buffer(s.vertices);
  cb->bind_pipeline(s.textured);
  cb->bind_texture(0, t1, sampler);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(!s.dev.submit(cb) && s.dev.failure() == GdFailure::BadPass);
  // Pipelines refused: no target or more than eight, more colours than targets, two different constant colours, a dual-source factor in
  // a target's own state.
  g::GraphicsPipelineDesc wrong = d;
  wrong.color_target_count = 0;
  CHECK(s.dev.create_graphics_pipeline(wrong) == nullptr);
  wrong.color_target_count = 9;
  CHECK(s.dev.create_graphics_pipeline(wrong) == nullptr);
  wrong.color_target_count = 2;   // the shader writes three
  CHECK(s.dev.create_graphics_pipeline(wrong) == nullptr);
  wrong = d;
  wrong.blend.custom = wrong.blend.enable = true;
  wrong.blend.src_color = g::BlendFactor::ConstantColor;
  wrong.blend.constant[0] = 1.0f;
  wrong.target_blend[0].src_color = g::BlendFactor::ConstantAlpha;
  wrong.target_blend[0].constant[0] = 0.5f;
  CHECK(s.dev.create_graphics_pipeline(wrong) == nullptr);
  wrong.target_blend[0].constant[0] = 1.0f;   // the same colour: one constant
  g::IPipeline* constant = s.dev.create_graphics_pipeline(wrong);
  CHECK(constant != nullptr);
  wrong = d;
  wrong.target_blend[1].custom = wrong.target_blend[1].enable = true;
  wrong.target_blend[1].dst_alpha = g::BlendFactor::InvSrc1Alpha;
  CHECK(s.dev.create_graphics_pipeline(wrong) == nullptr);
  wrong.independent_blend = false;   // target_blend is not used: accepted
  g::IPipeline* unused = s.dev.create_graphics_pipeline(wrong);
  CHECK(unused != nullptr);
  // COLOR[0] to every target: one target works; more need a compiler that exports it per target, which the GFX8 compiler of the x86-64
  // kernel is not (status file, R10), so the pipeline is refused there rather than leaving targets unwritten.
  g::GraphicsPipelineDesc all = pipeline_desc(s.vs, broadcast);
  g::IPipeline* one = s.dev.create_graphics_pipeline(all);
  CHECK(one != nullptr);
  all.color_target_count = 3;
  g::IPipeline* every = s.dev.create_graphics_pipeline(all);
#if defined(__x86_64__)
  CHECK(every == nullptr);
#else
  CHECK(every != nullptr);
#endif
  if (every) s.dev.destroy_pipeline(every);
  // Destroying the pipelines and modules gives every block back.
  const size_t before = s.q.blocks.size();
  for (g::IPipeline* pipe : {three, shared, constant, unused, one}) s.dev.destroy_pipeline(pipe);
  s.dev.destroy_shader_module(fs3);
  s.dev.destroy_shader_module(broadcast);
  s.dev.destroy_image(t1);
  s.dev.destroy_image(t2);
  s.dev.destroy_image(small);
  CHECK(s.q.blocks.size() == before - 5);
}

// kFeature2DepthCopies: copy_subresource of one depth image into another of its extent as a job of its own (the CP DMA copy, then the
// cache invalidation and L2 write-back), the depth read back through the detiling; every refusal and a failed job.
void test_depth_copy() {
  Setup s;
  CHECK((s.dev.info().features2 & g::kFeature2DepthCopies) != 0);
  g::ImageDesc dd;
  dd.extent = {40, 24};   // not a multiple of the 8 x 8 micro tile: padded rows and columns
  dd.format = g::Format::D32Float;
  dd.usage = g::kImageDepthAttachment;
  g::IImage* a = s.dev.create_image(dd);
  g::IImage* b = s.dev.create_image(dd);
  dd.extent = {40, 16};
  g::IImage* other = s.dev.create_image(dd);
  CHECK(a && b && other);
  std::vector<float> depth(40 * 24), back(40 * 24, -1.0f);
  for (uint32_t i = 0; i < depth.size(); ++i) depth[i] = static_cast<float>(i) / 1024.0f;
  CHECK(a->write_depth_subresource(0, 0, ArrayView<const float>(depth.data(), depth.size()), ArrayView<const uint8_t>()));
  const uint64_t jobs = s.dev.jobs_run();
  const uint32_t runs = s.q.runs;
  CHECK(b->copy_subresource(*a, 0, 0, 0, 0, 1));
  CHECK(s.dev.jobs_run() == jobs + 1 && s.q.runs == runs + 1);
  CHECK(s.dev.last_job().copies == 1 && s.dev.last_job().ib_dwords % 8 == 0 && s.q.copies >= 1);
  CHECK(!s.q.coher.empty());   // the barrier after the copy
  CHECK(b->read_depth_subresource(0, 0, ArrayView<float>(back.data(), back.size()), ArrayView<uint8_t>()));
  CHECK(back == depth);
  // Refused: another extent, itself, a colour image either way, the stencil plane, no plane, a level or layer the images do not have.
  CHECK(!other->copy_subresource(*a, 0, 0, 0, 0, 1));
  CHECK(!a->copy_subresource(*a, 0, 0, 0, 0, 1));
  CHECK(!b->copy_subresource(*s.target, 0, 0, 0, 0, 1));
  CHECK(!s.target->copy_subresource(*a, 0, 0, 0, 0, 1));
  CHECK(!b->copy_subresource(*a, 0, 0, 0, 0, 3));
  CHECK(!b->copy_subresource(*a, 0, 0, 0, 0, 2));
  CHECK(!b->copy_subresource(*a, 0, 0, 0, 0, 0));
  CHECK(!b->copy_subresource(*a, 1, 0, 0, 0, 1));
  CHECK(!b->copy_subresource(*a, 0, 1, 0, 0, 1));
  CHECK(!b->copy_subresource(*a, 0, 0, 1, 0, 1));
  CHECK(!b->copy_subresource(*a, 0, 0, 0, 1, 1));
  CHECK(s.q.runs == runs + 1);   // none of those ran a job
  // The job fails, or there is no memory for it: false, nothing left allocated.
  const size_t blocks = s.q.blocks.size();
  s.q.fail_run = true;
  CHECK(!b->copy_subresource(*a, 0, 0, 0, 0, 1));
  s.q.fail_run = false;
  s.q.fail_allocate_over = 1;
  CHECK(!b->copy_subresource(*a, 0, 0, 0, 0, 1));
  s.q.fail_allocate_over = 0;
  CHECK(s.q.blocks.size() == blocks);
  // A large surface goes out in several packets of at most kDmaMaxBytes.
  dd.extent = {2048, 1024};   // 8 MiB
  g::IImage* big_a = s.dev.create_image(dd);
  g::IImage* big_b = s.dev.create_image(dd);
  CHECK(big_a && big_b);
  if (big_a && big_b) {
    uint8_t* src = s.q.at(s.dev.gpu_address(big_a), 8ull << 20);
    if (src) {
      for (uint64_t i = 0; i < (8ull << 20); i += 4096) src[i] = static_cast<uint8_t>(i >> 12 | 1);
    }
    CHECK(big_b->copy_subresource(*big_a, 0, 0, 0, 0, 1));
    CHECK(s.q.copies >= 4);
    const uint8_t* dst = s.q.at(s.dev.gpu_address(big_b), 8ull << 20);
    CHECK(src && dst && memcmp(src, dst, 8ull << 20) == 0);
  }
  for (g::IImage* image : {a, b, other, big_a, big_b}) s.dev.destroy_image(image);
}

void test_arena_growth() {
  Setup s;
  g::ICommandBuffer* cb = s.dev.create_command_buffer();
  const float constants[4] = {1, 2, 3, 4};
  cb->begin();
  cb->begin_render_pass(pass_of(s.target, false));
  cb->bind_pipeline(s.pipeline);
  cb->bind_vertex_buffer(s.vertices);
  cb->push_constants(constants, sizeof(constants));
  const uint32_t kDraws = 600;   // 600 tables of 1 KiB and constants: more than the first arena's data half
  for (uint32_t i = 0; i < kDraws; ++i) cb->draw(3, i % 4);
  cb->end_render_pass();
  cb->end();
  CHECK(s.dev.submit(cb));
  CHECK(s.dev.last_job().draws == kDraws);
  CHECK(s.dev.last_job().arena_bytes > kGdArenaStartBytes);
  CHECK(s.q.draws.size() == kDraws);
  // The tables are distinct and the V# of the last draw reads from its first vertex.
  if (s.q.draws.size() == kDraws) {
    const auto& r = s.q.draws[kDraws - 1].regs;
    const uint64_t table = r.at(0x2C4E) | uint64_t{r.at(0x2C4F)} << 32;
    CHECK(s.q.read32(table) == static_cast<uint32_t>(s.dev.gpu_address(s.vertices) + ((kDraws - 1) % 4) * 16));
  }
}

}  // namespace


// Multisampling (kFeatureMultisample): offered with the memory row known; 2D colour images with FMASK, CMASK and a resolve surface, 2D
// depth images; the registers of a multisampled pass and its draws; clears of the metadata; the CB_RESOLVE draw and the copy after it;
// sample copies; the refusals.
uint32_t log2_of(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }

void test_multisample() {
  // Without the memory row: no multisampling.
  {
    FakeQueue q;
    AmdPolarisGraphicsDevice dev(g_alloc, chip_of(Chip::Polaris10), q);
    CHECK(dev.initialize());
    CHECK(dev.sample_counts() == 0 && (dev.info().features & g::kFeatureMultisample) == 0 && dev.msaa_tile_index() == kGdNoTileIndex);
    g::ImageDesc desc;
    desc.extent = {16, 16};
    desc.usage = g::kImageColorAttachment;
    desc.samples = 4;
    CHECK(dev.create_image(desc) == nullptr);
  }
  // Every chip lays out 2, 4 and 8 samples with 2 and 4 KiB rows. With 1 KiB rows the dGPU tables (whose entry 14 macro tiles do not fit
  // a 1 KiB row without the adjustments of 9.8, which the hardware would not make: it reads GB_MACROTILE_MODE as programmed) offer none;
  // the APU tables and Polaris11 / 12 all three.
  for (Chip c : {Chip::Topaz, Chip::Tonga, Chip::Fiji, Chip::Carrizo, Chip::Stoney, Chip::Polaris10, Chip::Polaris11, Chip::Polaris12, Chip::VegaM}) {
    for (uint32_t row : {1u, 2u, 4u}) {
      FakeQueue q;
      GdChip chip = chip_of(c);
      chip.row_size_kib = row;
      AmdPolarisGraphicsDevice dev(g_alloc, chip, q);
      CHECK(dev.initialize());
      const g::DeviceInfo info = dev.info();
      const bool none = row == 1 && (c == Chip::Topaz || c == Chip::Tonga || c == Chip::Fiji || c == Chip::Polaris10 || c == Chip::VegaM);
      if (none) {
        CHECK(info.sample_counts == 0 && (info.features & g::kFeatureMultisample) == 0 && dev.msaa_tile_index() == kGdNoTileIndex);
        continue;
      }
      if (info.sample_counts != (1u << 2 | 1u << 4 | 1u << 8)) printf("  chip %u row %u: sample counts 0x%x\n", static_cast<uint32_t>(c), row, info.sample_counts);
      CHECK(info.sample_counts == (1u << 2 | 1u << 4 | 1u << 8));
      CHECK((info.features & g::kFeatureMultisample) != 0 && dev.msaa_tile_index() == kGdMsaaTileIndex);
      for (uint32_t samples : {2u, 4u, 8u}) {
        const uint32_t index = dev.msaa_depth_tile_index(samples);
        CHECK(index < 8);
        if (index < 8) {
          const TileMode mode = decode_tile_mode(chip_info(c).tile_table->tile[index]);
          CHECK(mode.array_mode == ArrayMode::Tiled2dThin1 && mode.micro_tile_mode == MicroTileMode::Depth);
        }
      }
    }
  }
  Setup s;   // (single-sample images and shaders; its device has no multisampling)
  FakeQueue q;
  GdChip chip = chip_of(Chip::Polaris10);
  chip.row_size_kib = 2;
  AmdPolarisGraphicsDevice dev(g_alloc, chip, q);
  CHECK(dev.initialize());
  g::ShaderModuleDesc sd;
  sd.stage = g::ShaderStage::Vertex;
  sd.tgsi = kVs;
  g::IShaderModule* vs = dev.create_shader_module(sd);
  sd.stage = g::ShaderStage::Fragment;
  sd.tgsi = kFs;
  g::IShaderModule* fs = dev.create_shader_module(sd);
  g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
  pd.cull_mode = g::CullMode::None;
  pd.multisample = true;
  pd.alpha_to_coverage = true;
  g::IPipeline* msaa_pipeline = dev.create_graphics_pipeline(pd);
  pd.multisample = false;
  pd.alpha_to_coverage = false;
  g::IPipeline* plain_pipeline = dev.create_graphics_pipeline(pd);
  g::IBuffer* vertices = dev.create_buffer(16 * 8, g::kBufferVertex);
  CHECK(vs && fs && msaa_pipeline && plain_pipeline && vertices);

  // A 4x colour image: 2D with tile index 14 (the surface test's Polaris10 case: pitch 256, 128 rows, 256 KiB alignment), its FMASK, its
  // CMASK in the compressed state, its resolve surface.
  g::ImageDesc desc;
  desc.extent = {100, 50};
  desc.format = g::Format::B8G8R8A8Unorm;
  desc.usage = g::kImageColorAttachment;
  desc.samples = 4;
  g::IImage* colour = dev.create_image(desc);
  g::IImage* colour2 = dev.create_image(desc);
  CHECK(colour != nullptr && colour2 != nullptr);
  if (colour == nullptr || colour2 == nullptr) return;
  const tables::TileTable& table = *chip_info(Chip::Polaris10).tile_table;
  const TileMode mode14 = decode_tile_mode(table.tile[kGdMsaaTileIndex]);
  Tiled2dInput in;
  in.width = 100;
  in.height = 50;
  in.bits_per_element = 32;
  in.samples = 4;
  in.row_size_bytes = 2048;
  const Optional<Tiled2dLayout> want = tiled_2d_thin_layout(mode14, table.macro, table.macro_written, in);
  const Optional<FmaskLayout> want_fmask = fmask_layout(mode14, table.macro, table.macro_written, 100, 50, 4, 4, 2048);
  CHECK(want.has_value() && want_fmask.has_value());
  if (!want.has_value() || !want_fmask.has_value()) return;
  const Optional<CmaskLayout> want_cmask = cmask_layout(want->pitch, want->height, chip.gfx.tile_pipes);
  CHECK(want_cmask.has_value());
  if (!want_cmask.has_value()) return;
  const uint64_t base = dev.gpu_address(colour), fmask = dev.gpu_address_fmask(colour), cmask = dev.gpu_address_cmask(colour);
  const uint64_t resolve = dev.gpu_address_resolve(colour);
  CHECK(dev.image_pitch(colour) == want->pitch && want->pitch == 256);
  CHECK(base % want->base_alignment == 0 && fmask % want_fmask->surface.base_alignment == 0 && cmask % want_cmask->base_alignment == 0);
  CHECK(fmask >= base + want->bytes && cmask >= fmask + want_fmask->surface.bytes && resolve >= cmask + want_cmask->slice_bytes);
  CHECK(q.read32(cmask) == 0xCCCCCCCCu && q.read32(cmask + want_cmask->slice_bytes - 4) == 0xCCCCCCCCu);
  CHECK(dev.gpu_address_fmask(s.target) == 0 && dev.gpu_address_resolve(s.target) == 0);
  // What a multisampled image does not do.
  std::vector<uint32_t> px(100 * 50);
  CHECK(!colour->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  CHECK(!colour->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  CHECK(!colour->copies_from(*colour2) && !colour2->copies_from(*colour));
  // The refusals of create_image.
  for (uint32_t samples : {3u, 16u, 32u}) {
    g::ImageDesc bad = desc;
    bad.samples = samples;
    CHECK(dev.create_image(bad) == nullptr);
  }
  {
    g::ImageDesc bad = desc;
    bad.usage = g::kImageColorAttachment | g::kImageSampled;
    CHECK(dev.create_image(bad) == nullptr);
    bad.usage = g::kImageColorAttachment | g::kImagePresent;
    CHECK(dev.create_image(bad) == nullptr);
    bad = desc;
    bad.mip_levels = 2;
    CHECK(dev.create_image(bad) == nullptr);
    bad = desc;
    bad.centre_samples = true;
    CHECK(dev.create_image(bad) == nullptr);
    bad = desc;
    bad.format = g::Format::D32Float;
    bad.usage = g::kImageDepthAttachment | g::kImageSampled;
    CHECK(dev.create_image(bad) == nullptr);
  }
  // A 4x depth image: 2D with the depth entry of 4 samples.
  g::ImageDesc ddesc = desc;
  ddesc.format = g::Format::D32Float;
  ddesc.usage = g::kImageDepthAttachment;
  g::IImage* depth = dev.create_image(ddesc);
  ddesc.samples = 2;
  g::IImage* depth2 = dev.create_image(ddesc);
  desc.samples = 1;
  g::IImage* single = dev.create_image(desc);   // the resolve's destination
  desc.extent = {64, 50};
  g::IImage* narrow = dev.create_image(desc);
  CHECK(depth && depth2 && single && narrow);
  if (!depth || !depth2 || !single || !narrow) return;
  std::vector<float> zs(100 * 50);
  CHECK(!depth->read_depth_subresource(0, 0, ArrayView<float>(zs.data(), zs.size()), {}));
  CHECK(!depth->write_depth_subresource(0, 0, ArrayView<const float>(zs.data(), zs.size()), {}));
  const uint32_t depth_index = dev.msaa_depth_tile_index(4);
  CHECK(depth_index < 8);
  if (depth_index >= 8) return;
  const TileMode depth_mode = decode_tile_mode(table.tile[depth_index]);
  in.depth = true;
  const Optional<Tiled2dLayout> want_depth = tiled_2d_thin_layout(depth_mode, table.macro, table.macro_written, in);
  CHECK(want_depth.has_value() && dev.gpu_address(depth) % want_depth->base_alignment == 0);
  if (!want_depth.has_value()) return;

  // A pass of the 4x colour and depth images, both cleared, drawn with a multisample pipeline (alpha to coverage) and a plain one. The
  // metadata is dirtied first so that the clear's fills show.
  memset(q.at(fmask, 4), 0x55, 4);
  memset(q.at(cmask, 4), 0x00, 4);
  g::ICommandBuffer* cb = dev.create_command_buffer();
  g::RenderPassBegin p = pass_of(colour, true);
  p.depth = depth;
  p.clear_depth = true;
  p.clear_depth_value = 1.0f;
  cb->begin();
  cb->begin_render_pass(p);
  cb->bind_vertex_buffer(vertices);
  cb->bind_pipeline(msaa_pipeline);
  cb->draw(3);
  cb->bind_pipeline(plain_pipeline);
  cb->draw(3);
  cb->set_primitive_topology(g::PrimitiveTopology::LineList);
  cb->bind_pipeline(msaa_pipeline);
  cb->draw(2);
  cb->end_render_pass();
  cb->end();
  const uint32_t fills_before = q.fills;
  const bool submitted = dev.submit(cb);
  if (!submitted) printf("  msaa pass: %s at line %u\n", gd_failure_name(dev.failure()), dev.last_submit_failure());
  CHECK(submitted);
  CHECK(q.fills - fills_before == 4);   // the colour, its FMASK, its CMASK, the depth
  CHECK(q.read32(fmask) == 0 && q.read32(cmask) == 0xCCCCCCCCu && q.read32(base) == 0xFF00FF00u && q.read32(base + want->bytes - 4) == 0xFF00FF00u);
  CHECK(q.draws.size() == 3);
  if (q.draws.size() == 3) {
    const auto& r = q.draws[0].regs;
    const uint32_t attrib = r.at(gfx3d::CB_COLOR0_ATTRIB.kIndex);
    CHECK(gfx3d::CB_COLOR0_ATTRIB.TILE_MODE_INDEX.get(attrib) == kGdMsaaTileIndex);
    CHECK(gfx3d::CB_COLOR0_ATTRIB.FMASK_TILE_MODE_INDEX.get(attrib) == kGdMsaaTileIndex);
    CHECK(gfx3d::CB_COLOR0_ATTRIB.NUM_SAMPLES.get(attrib) == 2 && gfx3d::CB_COLOR0_ATTRIB.NUM_FRAGMENTS.get(attrib) == 2);
    CHECK(gfx3d::CB_COLOR0_INFO.COMPRESSION.get(r.at(gfx3d::CB_COLOR0_INFO.kIndex)) == 1);
    CHECK(r.at(gfx3d::CB_COLOR0_BASE.kIndex) == static_cast<uint32_t>(base >> 8));
    CHECK(gfx3d::CB_COLOR0_PITCH.TILE_MAX.get(r.at(gfx3d::CB_COLOR0_PITCH.kIndex)) == 256 / 8 - 1);
    CHECK(gfx3d::CB_COLOR0_PITCH.FMASK_TILE_MAX.get(r.at(gfx3d::CB_COLOR0_PITCH.kIndex)) == want_fmask->pitch_tile_max);
    CHECK(gfx3d::CB_COLOR0_SLICE.TILE_MAX.get(r.at(gfx3d::CB_COLOR0_SLICE.kIndex)) == 256 * want->height / 64 - 1);
    CHECK(r.at(gfx3d::CB_COLOR0_FMASK.kIndex) == static_cast<uint32_t>(fmask >> 8));
    CHECK(gfx3d::CB_COLOR0_FMASK_SLICE.TILE_MAX.get(r.at(gfx3d::CB_COLOR0_FMASK_SLICE.kIndex)) == want_fmask->slice_tile_max);
    CHECK(r.at(gfx3d::CB_COLOR0_CMASK.kIndex) == static_cast<uint32_t>(cmask >> 8));
    CHECK(gfx3d::CB_COLOR0_CMASK_SLICE.TILE_MAX.get(r.at(gfx3d::CB_COLOR0_CMASK_SLICE.kIndex)) == want_cmask->slice_tile_max);
    // The rasteriser: 4 samples, MAX_SAMPLE_DIST 6 (the standard 4x pattern reaches 6 sixteenths), MSAA on, alpha to coverage.
    const uint32_t aa = r.at(gfx3d::PA_SC_AA_CONFIG.kIndex);
    CHECK(gfx3d::PA_SC_AA_CONFIG.MSAA_NUM_SAMPLES.get(aa) == 2 && gfx3d::PA_SC_AA_CONFIG.MAX_SAMPLE_DIST.get(aa) == 6);
    CHECK(gfx3d::PA_SC_AA_CONFIG.MSAA_EXPOSED_SAMPLES.get(aa) == 2);
    CHECK(r.at(gfx3d::PA_SC_AA_MASK_X0Y0_X1Y0.kIndex) == 0xFFFFFFFFu && r.at(gfx3d::PA_SC_AA_MASK_X0Y1_X1Y1.kIndex) == 0xFFFFFFFFu);
    CHECK(gfx3d::PA_SC_MODE_CNTL_0.MSAA_ENABLE.get(r.at(gfx3d::PA_SC_MODE_CNTL_0.kIndex)) == 1);
    CHECK(gfx3d::DB_EQAA.MAX_ANCHOR_SAMPLES.get(r.at(gfx3d::DB_EQAA.kIndex)) == 2);
    CHECK(gfx3d::DB_EQAA.MASK_EXPORT_NUM_SAMPLES.get(r.at(gfx3d::DB_EQAA.kIndex)) == 2);
    CHECK(gfx3d::DB_ALPHA_TO_MASK.ALPHA_TO_MASK_ENABLE.get(r.at(gfx3d::DB_ALPHA_TO_MASK.kIndex)) == 1);
    // The sample locations: the standard 4x pattern, (-2, -6) (6, -2) (-6, 2) (2, 6), in every pixel of the quad.
    const g::SamplePosition* pos = g::standard_sample_positions(4);
    uint32_t locs = 0;
    for (uint32_t i = 0; i < 4; ++i) locs |= (static_cast<uint32_t>(pos[i].x) & 0xF) << (8 * i) | (static_cast<uint32_t>(pos[i].y) & 0xF) << (8 * i + 4);
    CHECK(r.at(gfx3d::PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0.kIndex) == locs);
    CHECK(r.at(gfx3d::PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y1_0.kIndex) == locs);
    // The centroid priority: all four samples are as far from the centre, so in their order, repeated.
    CHECK(r.at(gfx3d::PA_SC_CENTROID_PRIORITY_0.kIndex) == 0x32103210u && r.at(gfx3d::PA_SC_CENTROID_PRIORITY_1.kIndex) == 0x32103210u);
    // The depth target: 2D, its bank fields, 4 samples, the entry.
    const uint32_t z = r.at(gfx3d::DB_Z_INFO.kIndex), di = r.at(gfx3d::DB_DEPTH_INFO.kIndex);
    CHECK(gfx3d::DB_Z_INFO.NUM_SAMPLES.get(z) == 2 && gfx3d::DB_Z_INFO.TILE_MODE_INDEX.get(z) == depth_index);
    CHECK(64u << gfx3d::DB_Z_INFO.TILE_SPLIT.get(z) == depth_mode.tile_split_bytes);
    CHECK(gfx3d::DB_DEPTH_INFO.ARRAY_MODE.get(di) == static_cast<uint32_t>(ArrayMode::Tiled2dThin1));
    CHECK(gfx3d::DB_DEPTH_INFO.NUM_BANKS.get(di) == bank_count_code(want_depth->macro.banks));
    CHECK(gfx3d::DB_DEPTH_INFO.BANK_WIDTH.get(di) == macro_field_code(want_depth->macro.bank_width));
    CHECK(gfx3d::DB_DEPTH_INFO.BANK_HEIGHT.get(di) == macro_field_code(want_depth->macro.bank_height));
    CHECK(gfx3d::DB_DEPTH_INFO.MACRO_TILE_ASPECT.get(di) == macro_field_code(want_depth->macro.macro_aspect));
    CHECK(r.at(gfx3d::DB_Z_READ_BASE.kIndex) == static_cast<uint32_t>(dev.gpu_address(depth) >> 8));
    // A pipeline without multisample: one sample at the centre; lines too.
    for (uint32_t k : {1u, 2u}) {
      const auto& r2 = q.draws[k].regs;
      CHECK(r2.at(gfx3d::PA_SC_AA_CONFIG.kIndex) == 0 && gfx3d::PA_SC_MODE_CNTL_0.MSAA_ENABLE.get(r2.at(gfx3d::PA_SC_MODE_CNTL_0.kIndex)) == 0);
      CHECK(r2.at(gfx3d::DB_ALPHA_TO_MASK.kIndex) == 0 && r2.at(gfx3d::DB_EQAA.kIndex) == 0);
      CHECK(gfx3d::PA_SC_MODE_CNTL_0.VPORT_SCISSOR_ENABLE.get(r2.at(gfx3d::PA_SC_MODE_CNTL_0.kIndex)) == 1);
    }
  }
  // The end of the pass flushes the CB metadata.
  bool meta = false;
  for (uint32_t e : q.events) meta = meta || e == kEventFlushAndInvCbMeta;
  CHECK(meta);
  // Attachments of different sample counts in one pass: refused.
  p.depth = depth2;
  cb->begin();
  cb->begin_render_pass(p);
  cb->end_render_pass();
  cb->end();
  CHECK(!dev.submit(cb) && dev.failure() == GdFailure::BadPass);
  {
    g::RenderPassBegin two = pass_of(colour, false);
    two.extra_colors[0] = single;
    cb->begin();
    cb->begin_render_pass(two);
    cb->end_render_pass();
    cb->end();
    CHECK(!dev.submit(cb) && dev.failure() == GdFailure::BadPass);
  }
  // A single-sample pass names the colour surface as its FMASK and CMASK, with no samples.
  cb->begin();
  cb->begin_render_pass(pass_of(single, false));
  cb->bind_vertex_buffer(vertices);
  cb->bind_pipeline(msaa_pipeline);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  CHECK(dev.submit(cb));
  if (q.draws.size() == 1) {
    const auto& r = q.draws[0].regs;
    const uint32_t base1 = static_cast<uint32_t>(dev.gpu_address(single) >> 8);
    CHECK(r.at(gfx3d::CB_COLOR0_FMASK.kIndex) == base1 && r.at(gfx3d::CB_COLOR0_CMASK.kIndex) == base1);
    CHECK(gfx3d::CB_COLOR0_ATTRIB.FMASK_TILE_MODE_INDEX.get(r.at(gfx3d::CB_COLOR0_ATTRIB.kIndex)) == dev.linear_tile_index());
    CHECK(gfx3d::CB_COLOR0_ATTRIB.NUM_SAMPLES.get(r.at(gfx3d::CB_COLOR0_ATTRIB.kIndex)) == 0);
    CHECK(r.at(gfx3d::PA_SC_AA_CONFIG.kIndex) == 0);   // a multisample pipeline in a single-sample pass
  }

  // The resolve: a CB_RESOLVE draw from the 4x image into its resolve surface, then a draw sampling that surface into the destination.
  cb->begin();
  cb->resolve_image(single, colour);
  cb->begin_render_pass(pass_of(single, false));
  cb->bind_vertex_buffer(vertices);
  cb->bind_pipeline(plain_pipeline);
  cb->draw(3);
  cb->end_render_pass();
  cb->end();
  const bool resolved = dev.submit(cb);
  if (!resolved) printf("  resolve: %s at line %u\n", gd_failure_name(dev.failure()), dev.last_submit_failure());
  CHECK(resolved && dev.last_job().resolves == 1);
  CHECK(q.draws.size() == 3);
  if (q.draws.size() == 3) {
    const auto& r = q.draws[0].regs;
    CHECK(gfx3d::CB_COLOR_CONTROL.MODE.get(r.at(gfx3d::CB_COLOR_CONTROL.kIndex)) == gfx3d::CBMode::CB_RESOLVE);
    CHECK(r.at(gfx3d::CB_COLOR0_BASE.kIndex) == static_cast<uint32_t>(base >> 8));
    CHECK(gfx3d::CB_COLOR0_ATTRIB.NUM_SAMPLES.get(r.at(gfx3d::CB_COLOR0_ATTRIB.kIndex)) == 2);
    CHECK(r.at(gfx3d::CB_COLOR1_BASE.kIndex) == static_cast<uint32_t>(resolve >> 8));
    const uint32_t attrib1 = r.at(gfx3d::CB_COLOR1_ATTRIB.kIndex);
    CHECK(gfx3d::CB_COLOR1_ATTRIB.TILE_MODE_INDEX.get(attrib1) == kGdMsaaTileIndex && gfx3d::CB_COLOR1_ATTRIB.NUM_SAMPLES.get(attrib1) == 0);
    CHECK(gfx3d::CB_COLOR1_INFO.FORMAT.get(r.at(gfx3d::CB_COLOR1_INFO.kIndex)) != 0);
    CHECK(r.at(gfx3d::PA_SC_AA_CONFIG.kIndex) == 0);   // (the CB resolves every sample of each pixel the triangle covers)
    CHECK(r.at(gfx3d::PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0.kIndex) != 0);
    CHECK(r.at(gfx3d::PA_SC_WINDOW_SCISSOR_BR.kIndex) == (100u | 50u << 16));
    CHECK(q.draws[0].count == 3);
    CHECK(r.at(gfx3d::CB_TARGET_MASK.kIndex) == 0xF);   // target 0 exported; the CB writes target 1 itself
    const auto& r2 = q.draws[1].regs;
    CHECK(gfx3d::CB_COLOR_CONTROL.MODE.get(r2.at(gfx3d::CB_COLOR_CONTROL.kIndex)) == gfx3d::CBMode::CB_NORMAL);
    CHECK(r2.at(gfx3d::CB_COLOR0_BASE.kIndex) == static_cast<uint32_t>(dev.gpu_address(single) >> 8));
    CHECK(r2.at(gfx3d::CB_COLOR1_INFO.kIndex) == 0 && r2.at(gfx3d::PA_SC_AA_CONFIG.kIndex) == 0);
    const uint64_t table_address = r2.at(0x2C4E) | uint64_t{r2.at(0x2C4F)} << 32;
    CHECK(q.read32(table_address + 256) == static_cast<uint32_t>(resolve >> 8));
    // The user's draw after it: its own pipeline registers again, CB_NORMAL.
    const auto& r3 = q.draws[2].regs;
    CHECK(gfx3d::CB_COLOR_CONTROL.MODE.get(r3.at(gfx3d::CB_COLOR_CONTROL.kIndex)) == gfx3d::CBMode::CB_NORMAL);
    CHECK(r3.at(gfx3d::CB_COLOR0_BASE.kIndex) == static_cast<uint32_t>(dev.gpu_address(single) >> 8));
  }
  // The refusals of resolve_image.
  auto resolve_fails = [&](g::IImage* dst, g::IImage* src, g::ResolveMode m, bool in_pass, GdFailure why) {
    cb->begin();
    if (in_pass) cb->begin_render_pass(pass_of(single, false));
    cb->resolve_image(dst, src, m);
    if (in_pass) cb->end_render_pass();
    cb->end();
    const bool ok = dev.submit(cb);
    if (ok || dev.failure() != why) printf("  resolve refusal: %s\n", gd_failure_name(dev.failure()));
    CHECK(!ok && dev.failure() == why);
  };
  resolve_fails(single, colour, g::ResolveMode::Average, true, GdFailure::BadPass);
  resolve_fails(single, colour, g::ResolveMode::Sample0, false, GdFailure::Unsupported);
  resolve_fails(single, colour, g::ResolveMode::Max, false, GdFailure::Unsupported);
  resolve_fails(narrow, colour, g::ResolveMode::Average, false, GdFailure::BadDraw);
  resolve_fails(single, single, g::ResolveMode::Average, false, GdFailure::BadDraw);
  resolve_fails(colour2, colour, g::ResolveMode::Average, false, GdFailure::BadDraw);
  resolve_fails(single, depth, g::ResolveMode::Average, false, GdFailure::Unsupported);
  resolve_fails(s.target, colour, g::ResolveMode::Average, false, GdFailure::BadDraw);   // another device's image
  // Sample copies of the same layout (kFeature2DepthCopies): the colour with its FMASK and CMASK, the depth.
  memset(q.at(base, 16), 0x5A, 16);
  memset(q.at(fmask, 4), 0x21, 4);
  CHECK(colour2->copy_subresource(*colour, 0, 0, 0, 0, 1));
  const uint64_t base2 = dev.gpu_address(colour2);
  CHECK(q.read32(base2) == 0x5A5A5A5Au && q.read32(dev.gpu_address_fmask(colour2)) == 0x21212121u);
  CHECK(q.read32(dev.gpu_address_cmask(colour2)) == 0xCCCCCCCCu);
  CHECK(!single->copy_subresource(*colour, 0, 0, 0, 0, 1) && !colour->copy_subresource(*single, 0, 0, 0, 0, 1));
  CHECK(!colour2->copy_subresource(*colour, 0, 0, 0, 0, 2) && !colour2->copy_subresource(*colour2, 0, 0, 0, 0, 1));
  ddesc.samples = 4;
  g::IImage* depth4 = dev.create_image(ddesc);
  CHECK(depth4 && depth4->copy_subresource(*depth, 0, 0, 0, 0, 1) && !depth4->copy_subresource(*depth2, 0, 0, 0, 0, 1));
  CHECK(!depth4->copy_subresource(*colour, 0, 0, 0, 0, 1));
}

int main() {
  test_init_and_info();
  test_resources();
  test_pipeline_registers();
  test_clear();
  test_draws();
  test_textures();
  test_refusals();
  test_copy();
  test_depth();
  test_blend_state();
  test_lines_points();
  test_multiple_targets();
  test_depth_copy();
  test_arena_growth();
  test_multisample();
  if (g_failed) {
    printf("AmdPolarisGraphicsDeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("AmdPolarisGraphicsDeviceTest: all passed\n");
  return 0;
}
