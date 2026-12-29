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

// The A8xx stream start and GMEM render pass (AdrenoA8xxPass; docs/Hardware/Qualcomm/AdrenoA8xx.md sections 10 and 11 over AdrenoA6xx.md
// 11.5, 11.7, 11.8): the exact stream start (thread selection, the preamble table in order, SP_MODE_CNTL), the cache placement for every
// device in both modes (the clean-then-invalidate order before RB_CCU_CACHE_CNTL, the VPC and PC buffers), the bin size in every unit and its
// refusals, whole passes carried out by the GMEM model of FakeAdrenoA8xxGmem.hpp (clears, loads, draws and stores over several bins on the
// A810 and the 2-slice A840, edge bins, attachments not stored, the image in memory checked pixel by pixel), the model catching a broken
// stream (an A7xx-form marker, a unit with another bin size, a placement on a dirty CCU, stores left in the blit cache), every refusal of the
// pass, and the writer's out-of-memory path.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA8xxGmem.hpp"
#include "FakeAdrenoA8xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using namespace hardware::adreno_a8xx::reg::gpu;
using drivertest::DmaArena;
using drivertest::FakeA8xxGmemModel;
using drivertest::FakeA8xxStreamModel;
namespace fmt = hardware::adreno_a8xx::hw::a6xx_format;
namespace op = hardware::adreno_cs::op;
namespace ev = hardware::adreno_cs::event;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA810 = 0x44010000, kA830 = 0x44050001, kA840Two = 0x44050a21;

// One packet or register write of a stream, in order.
struct Item {
  bool reg = false;
  uint32_t what = 0;   // register or opcode
  uint32_t value = 0;  // the register value or the first payload dword
};
std::vector<Item> items(const List<uint32_t>& s) {
  std::vector<Item> out;
  uint64_t i = 0;
  while (i < s.count()) {
    const adreno_cs::PacketHeader h = adreno_cs::decode_header(adreno_cs::Generation::A8xx, s[i]);
    if (!h.ok() || h.total_dwords() > s.count() - i) {
      out.push_back(Item{false, 0xffffffffu, 0});
      return out;
    }
    if (h.is_register_write()) {
      for (uint32_t k = 0; k < h.count; ++k) out.push_back(Item{true, h.reg + k, s[i + 1 + k]});
    } else {
      out.push_back(Item{false, h.opcode, h.count ? s[i + 1] : 0u});
    }
    i += h.total_dwords();
  }
  return out;
}
int64_t find_reg(const std::vector<Item>& v, uint32_t reg, size_t from = 0) {
  for (size_t i = from; i < v.size(); ++i)
    if (v[i].reg && v[i].what == reg) return static_cast<int64_t>(i);
  return -1;
}

uint32_t gmem_of(const UserDevice& d) { return d.gmem_bytes; }

void test_stream_start() {
  DmaArena arena;
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  emit_stream_start(w);
  CHECK(w.ok());
  const std::vector<Item> v = items(s);
  const ArrayView<const RegisterValue> pre = stream_preamble();
  CHECK_EQ(v.size(), pre.size() + 2);
  if (v.size() != pre.size() + 2) return;
  CHECK(!v[0].reg && v[0].what == op::kCpThreadControl);
  CHECK_EQ(v[0].value, 0x08000001u);   // BR, bit 27 concurrent binning disabled
  for (uint64_t i = 0; i < pre.size(); ++i) {
    CHECK(v[1 + i].reg);
    CHECK_EQ(v[1 + i].what, pre[i].reg);
    CHECK_EQ(v[1 + i].value, pre[i].value);
  }
  CHECK_EQ(v.back().what, kSpModeCntl);
  CHECK_EQ(v.back().value, start_sp_mode_cntl());
  // Spot values of the section 11 table.
  FakeA8xxStreamModel m;
  CHECK(m.run(s));
  CHECK_EQ(m.reg(kRbResolveCntl5), 1);
  CHECK_EQ(m.reg(kTpl1PsRotationCntl), 4);
  CHECK_EQ(m.reg(kPcUnknown980b), 0x00800280u);
  CHECK_EQ(m.reg(kPcModeCntl), 0x3f00u);
  CHECK(m.has(kRbUnknown881e) && m.has(kGrasBinFoveatXyFdmOffset.at(5)));
}

void test_cache_placement() {
  for (const UserDevice& d : user_devices()) {
    for (bool gmem : {true, false}) {
      GmemCacheLayout c;
      CHECK(gmem_cache_layout(d, gmem_of(d), gmem, &c) == LayoutStatus::Ok);
      uint32_t expected = 0;
      CHECK(rb_ccu_cache_cntl(c, &expected));
      DmaArena arena;
      List<uint32_t> s(arena);
      adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
      CHECK(emit_cache_placement(c, w) == StateStatus::Ok);
      const std::vector<Item> v = items(s);
      // Clean colour, clean depth, invalidate colour, invalidate depth, then the placement.
      const uint8_t order[4] = {ev::kCcuCleanColor, ev::kCcuCleanDepth, ev::kCcuInvalidateColor, ev::kCcuInvalidateDepth};
      CHECK(v.size() >= 5);
      if (v.size() < 5) continue;
      for (uint32_t i = 0; i < 4; ++i) {
        CHECK(!v[i].reg && v[i].what == op::kCpEventWrite7);
        CHECK_EQ(v[i].value & 0xff, order[i]);
      }
      CHECK(v[4].reg && v[4].what == kRbCcuCacheCntl);
      CHECK_EQ(v[4].value, expected);
      FakeA8xxStreamModel m;
      CHECK(m.run(s));
      CHECK_EQ(m.reg(kVpcAttrBufGmemBase), c.attr_offset);
      CHECK_EQ(m.reg(kVpcAttrBufGmemSize), c.attr_size);
      CHECK_EQ(m.reg(kVpcPosBufGmemBase), c.pos_offset);
      CHECK_EQ(m.reg(kVpcPosBufGmemSize), c.pos_size);
      CHECK_EQ(m.reg(kVpcBvPosBufGmemBase), c.bv_pos_offset);
      CHECK_EQ(m.reg(kVpcBvPosBufGmemSize), c.bv_pos_size);
      CHECK_EQ(m.reg(kPcAttrBufGmemSize), c.attr_size);
      CHECK_EQ(m.reg(kPcPosBufGmemSize), c.pos_size);
      CHECK_EQ(m.reg(kPcBvPosBufGmemSize), c.bv_pos_size);
      // RB_CCU_CACHE_CNTL takes the full offsets (section 11).
      CHECK_EQ(kRbCcuCacheCntl_ColorOffset.take(expected) << 12, c.color_offset);
      CHECK_EQ(kRbCcuCacheCntl_DepthOffset.take(expected) << 12, c.depth_offset);
    }
  }
  // A placement RB_CCU_CACHE_CNTL cannot hold is refused before anything is written.
  GmemCacheLayout bad;
  bad.color_offset = 0x1800;
  DmaArena arena;
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  CHECK(emit_cache_placement(bad, w) == StateStatus::BadArgument);
  bad.color_offset = 0x4000000;   // 14 bits of 4 KiB pages hold 64 MiB - 4 KiB
  CHECK(emit_cache_placement(bad, w) == StateStatus::BadArgument);
  CHECK_EQ(s.count(), 0);
}

void test_bin_size() {
  DmaArena arena;
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  CHECK(emit_bin_size(96, 32, hw::a6xx_render_mode::kRenderingPass, true, w) == StateStatus::Ok);
  FakeA8xxStreamModel m;
  CHECK(m.run(s));
  const uint32_t cntl = 3u | (2u << 16) | (1u << 31);
  CHECK_EQ(m.reg(kGrasScBinCntl), cntl);
  CHECK_EQ(m.reg(kRbCntl), cntl);
  for (uint32_t r : {kTpl1BinSize, kTpl1A2dBinSize, kSpBinSize, kRbResolveCntl3}) CHECK_EQ(m.reg(r), 3u | (2u << 16));
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(m.reg(kRbMrtGmemDimension.at(i)), 96u | (32u << 16));
  CHECK_EQ(m.reg(kRbDepthGmemDimension), 96u | (32u << 16));
  CHECK_EQ(m.reg(kRbStencilGmemDimension), 96u | (32u << 16));
  CHECK_EQ(m.reg(kVfdRenderMode), hw::a6xx_render_mode::kRenderingPass);
  // The binning mode without the LRZ bit; the largest bins the fields take.
  List<uint32_t> s2(arena);
  adreno_cs::StreamWriter w2(adreno_cs::Generation::A8xx, s2);
  CHECK(emit_bin_size(16416, 16384, hw::a6xx_render_mode::kBinningPass, false, w2) == StateStatus::Ok);
  FakeA8xxStreamModel m2;
  CHECK(m2.run(s2));
  CHECK_EQ(m2.reg(kGrasScBinCntl), (16416u >> 5) | (1u << 11) | ((16384u >> 4) << 16));
  CHECK_EQ(m2.reg(kRbMrtGmemDimension.at(7)), 16416u | (16384u << 16));
  CHECK_EQ(m2.reg(kVfdRenderMode), 1);
  // Refusals.
  List<uint32_t> s3(arena);
  adreno_cs::StreamWriter w3(adreno_cs::Generation::A8xx, s3);
  CHECK(emit_bin_size(0, 16, 0, true, w3) == StateStatus::BadArgument);
  CHECK(emit_bin_size(32, 0, 0, true, w3) == StateStatus::BadArgument);
  CHECK(emit_bin_size(48, 16, 0, true, w3) == StateStatus::BadArgument);
  CHECK(emit_bin_size(32, 24, 0, true, w3) == StateStatus::BadArgument);
  CHECK(emit_bin_size(0x8000, 16, 0, true, w3) == StateStatus::BadArgument);   // over the GMEM_DIMENSION width
  CHECK(emit_bin_size(32, 0x8000, 0, true, w3) == StateStatus::BadArgument);
  CHECK(emit_bin_size(32, 16, 2, true, w3) == StateStatus::BadArgument);
  CHECK_EQ(s3.count(), 0);
}

// --- Whole passes on the GMEM model ---

constexpr uint64_t kMemBase = 0x100000000ull;
constexpr uint64_t kDraws = 0x2000000;

uint32_t pattern(uint32_t x, uint32_t y) { return 0x80000000u | (x << 14) | y; }

struct Pass {
  const UserDevice* device = nullptr;
  uint32_t gmem_bytes = 0;
  GmemCacheLayout caches;
  GmemLayout gmem;
  PassInput in;
  uint64_t color_address = 0, depth_address = 0, mem_bytes = 0;
  uint32_t color_pitch = 0, depth_pitch = 0;
};

bool make_pass(uint32_t chip, uint32_t gmem_bytes, uint32_t width, uint32_t height, bool depth, Pass* p) {
  p->device = user_device(chip);
  if (!p->device) return false;
  p->gmem_bytes = gmem_bytes;
  if (gmem_cache_layout(*p->device, gmem_bytes, true, &p->caches) != LayoutStatus::Ok) return false;
  GmemInput gi;
  gi.width = width;
  gi.height = height;
  gi.buffer_cpp[0] = 4;
  gi.buffers = 1;
  if (depth) gi.buffer_cpp[gi.buffers++] = 4;
  gi.usable_bytes = p->caches.free_bytes;
  if (gmem_layout(*p->device, gi, &p->gmem) != LayoutStatus::Ok) return false;
  // Surfaces padded to the blit scissor's alignment (16 x 4).
  const uint32_t aw = (width + 15) & ~15u, ah = (height + 3) & ~3u;
  p->color_pitch = p->depth_pitch = aw * 4;
  p->color_address = kMemBase;
  p->depth_address = kMemBase + ((uint64_t{p->color_pitch} * ah + 4095) & ~uint64_t{4095});
  p->mem_bytes = (p->depth_address - kMemBase) + uint64_t{p->depth_pitch} * ah;
  PassInput& in = p->in;
  in.device = p->device;
  in.gmem_bytes = gmem_bytes;
  in.width = width;
  in.height = height;
  in.colors = 1;
  in.color[0].present = true;
  in.color[0].format = fmt::kFmt6_8_8_8_8Unorm;
  in.color[0].address = p->color_address;
  in.color[0].pitch = p->color_pitch;
  in.color[0].array_pitch = p->color_pitch * ah;
  in.color[0].clear = true;
  in.color[0].clear_value[0] = 0x11223344;
  if (depth) {
    in.depth.present = true;
    in.depth.format = fmt::kFmt6_32Float;
    in.depth.tile_mode = hw::a6xx_tile_mode::kTile6_3;
    in.depth.address = p->depth_address;
    in.depth.pitch = p->depth_pitch;
    in.depth.array_pitch = p->depth_pitch * ah;
    in.depth.clear = true;
    in.depth.clear_value[0] = 0x3f800000;
  }
  in.gmem = &p->gmem;
  in.draws = kDraws;
  in.draw_dwords = 64;
  return true;
}

bool run_pass(const Pass& p, FakeA8xxGmemModel& model) {
  DmaArena arena;
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  emit_stream_start(w);
  const StateStatus st = emit_render_pass(p.in, w);
  if (st != StateStatus::Ok) {
    printf("pass: %s\n", state_status_name(st));
    return false;
  }
  if (!model.run(s) || !model.finish()) {
    printf("model: %s\n", model.error ? model.error : "?");
    return false;
  }
  return true;
}

void check_image(FakeA8xxGmemModel& model, const Pass& p, const FakeA8xxGmemModel::Rect& r, bool depth) {
  uint32_t wrong = 0;
  for (uint32_t y = 0; y < p.in.height; ++y) {
    for (uint32_t x = 0; x < p.in.width; ++x) {
      const bool in_rect = x >= r.x0 && x <= r.x1 && y >= r.y0 && y <= r.y1;
      const uint32_t c = model.read32(p.color_address + uint64_t{y} * p.color_pitch + x * 4u);
      wrong += c != (in_rect ? pattern(x, y) : 0x11223344u);
      if (depth) {
        const uint32_t z = model.read32(p.depth_address + uint64_t{y} * p.depth_pitch + x * 4u);
        wrong += z != (in_rect ? 0x3e800000u : 0x3f800000u);
      }
    }
  }
  CHECK_EQ(wrong, 0);
}

void test_pass_a810() {
  // The A810: 576 KiB of GMEM, one CCU; colour and depth of 300 x 200 do not fit one bin.
  Pass p;
  CHECK(make_pass(kA810, 576 * 1024, 300, 200, true, &p));
  CHECK(p.gmem.bins() > 1);
  FakeA8xxGmemModel model(p.gmem_bytes, kMemBase, p.mem_bytes);
  model.draw_address = kDraws;
  model.draw_rect = {10, 7, 250, 190};
  model.draw_color = pattern;
  model.draw_depth = 0x3e800000;
  CHECK(run_pass(p, model));
  CHECK_EQ(model.draws_run, p.gmem.bins());
  CHECK_EQ(model.clears, 2 * p.gmem.bins());
  CHECK_EQ(model.stores, 2 * p.gmem.bins());
  CHECK_EQ(model.loads, 0);
  check_image(model, p, model.draw_rect, true);
  // Every bin's markers in the A8xx form: RENDER_START | USES_GMEM (bit 7), RESOLVE | USES_GMEM, RENDER_END.
  CHECK_EQ(model.markers.size(), 3 * p.gmem.bins());
  if (model.markers.size() >= 3) {
    CHECK_EQ(model.markers[0], 4u | 0x80u);
    CHECK_EQ(model.markers[1], 6u | 0x80u);
    CHECK_EQ(model.markers[2], 7u);
  }
}

void test_pass_a840_edges() {
  // The 2-slice A840 (12 MiB, four CCUs, 64 x 32 tiles) with a framebuffer that is not a multiple of the bin size, several bins.
  Pass p;
  CHECK(make_pass(kA840Two, 12 * 1024 * 1024, 1990, 1100, true, &p));
  CHECK(p.gmem.bins() > 1);
  CHECK(uint64_t{p.gmem.bin_w} * p.gmem.nbins_x != 1990 || uint64_t{p.gmem.bin_h} * p.gmem.nbins_y != 1100);
  FakeA8xxGmemModel model(p.gmem_bytes, kMemBase, p.mem_bytes);
  model.draw_address = kDraws;
  model.draw_rect = {0, 500, 1989, 1099};
  model.draw_color = pattern;
  model.draw_depth = 0x3e800000;
  CHECK(run_pass(p, model));
  check_image(model, p, model.draw_rect, true);
}

void test_pass_load_and_no_store() {
  // Colour loaded from memory, no draws, stored back: the image is unchanged. A depth attachment that is neither loaded nor stored leaves
  // its memory untouched.
  Pass p;
  CHECK(make_pass(kA810, 576 * 1024, 200, 150, true, &p));
  p.in.color[0].clear = false;
  p.in.color[0].load = true;
  p.in.depth.clear = false;
  p.in.depth.store = false;
  p.in.draws = 0;
  p.in.draw_dwords = 0;
  FakeA8xxGmemModel model(p.gmem_bytes, kMemBase, p.mem_bytes);
  for (uint32_t y = 0; y < 152; ++y)
    for (uint32_t x = 0; x < 208; ++x) {
      const uint32_t v = pattern(x, y) ^ 0x5a5a;
      memcpy(model.at(p.color_address + uint64_t{y} * p.color_pitch + x * 4u), &v, 4);
      const uint32_t z = 0xdeadbeef;
      memcpy(model.at(p.depth_address + uint64_t{y} * p.depth_pitch + x * 4u), &z, 4);
    }
  CHECK(run_pass(p, model));
  CHECK_EQ(model.draws_run, 0);
  CHECK_EQ(model.loads, p.gmem.bins());
  CHECK_EQ(model.stores, p.gmem.bins());
  uint32_t wrong = 0;
  for (uint32_t y = 0; y < 150; ++y)
    for (uint32_t x = 0; x < 200; ++x) {
      wrong += model.read32(p.color_address + uint64_t{y} * p.color_pitch + x * 4u) != (pattern(x, y) ^ 0x5a5a);
      wrong += model.read32(p.depth_address + uint64_t{y} * p.depth_pitch + x * 4u) != 0xdeadbeefu;
    }
  CHECK_EQ(wrong, 0);
}

void test_pass_stream_shape() {
  Pass p;
  CHECK(make_pass(kA830, 12 * 1024 * 1024, 640, 480, true, &p));
  DmaArena arena;
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  CHECK(emit_render_pass(p.in, w) == StateStatus::Ok);
  const std::vector<Item> v = items(s);
  CHECK(!v.empty() && !v[0].reg && v[0].what == op::kCpThreadControl && v[0].value == kStreamThreads);
  // The placement comes before any bin; the bin size before the first marker; the LRZ off.
  const int64_t ccu = find_reg(v, kRbCcuCacheCntl), bin = find_reg(v, kGrasScBinCntl), scissor = find_reg(v, kGrasScWindowScissorTl);
  CHECK(ccu >= 0 && bin > ccu && scissor > bin);
  FakeA8xxStreamModel m;
  CHECK(m.run(s));
  CHECK_EQ(m.reg(kGrasLrzCntl), 0);
  CHECK_EQ(m.reg(kRbLrzCntl), 0);
  CHECK_EQ(m.reg(kRbBufferCntl), 0);
  CHECK_EQ(m.reg(kRbMrtBaseGmem.at(0)), p.gmem.base[0]);
  CHECK_EQ(m.reg(kRbDepthGmemBase), p.gmem.base[1]);
  CHECK_EQ(kRbDepthBufferInfo_DepthFormat.take(m.reg(kRbDepthBufferInfo)), hw::a6xx_depth_format::kDepth6_32);
  CHECK_EQ(kRbDepthBufferInfo_Tilemode.take(m.reg(kRbDepthBufferInfo)), hw::a6xx_tile_mode::kTile6_3);
  CHECK_EQ(m.reg64(kRbMrtBase.at(0)), p.color_address);
  CHECK_EQ(m.reg(kRbResolveCntl2), ((640u - 1) & 0x3fff) | ((480u - 1) << 16));
  // The end: blit cache clean, then the barrier order, then a wait for idle.
  const uint8_t tail[7] = {ev::kCcuResolveClean, ev::kCcuCleanColor, ev::kCcuCleanDepth, ev::kCcuInvalidateColor, ev::kCcuInvalidateDepth,
                           ev::kCacheClean, ev::kCacheInvalidate7};
  CHECK(v.size() > 8);
  if (v.size() > 8) {
    for (uint32_t i = 0; i < 7; ++i) {
      const Item& it = v[v.size() - 8 + i];
      CHECK(!it.reg && it.what == op::kCpEventWrite7);
      CHECK_EQ(it.value & 0xff, tail[i]);
    }
    CHECK(!v.back().reg && v.back().what == op::kCpWaitForIdle);
  }
  // sRGB and several colour targets.
  Pass q;
  CHECK(make_pass(kA830, 12 * 1024 * 1024, 64, 64, false, &q));
  GmemInput gi;
  gi.width = gi.height = 64;
  gi.buffers = 3;
  gi.buffer_cpp[0] = gi.buffer_cpp[1] = gi.buffer_cpp[2] = 4;
  gi.usable_bytes = q.caches.free_bytes;
  CHECK(gmem_layout(*q.device, gi, &q.gmem) == LayoutStatus::Ok);
  q.in.colors = 3;
  q.in.color[1] = q.in.color[2] = q.in.color[0];
  q.in.color[2].srgb = true;
  List<uint32_t> s2(arena);
  adreno_cs::StreamWriter w2(adreno_cs::Generation::A8xx, s2);
  CHECK(emit_render_pass(q.in, w2) == StateStatus::Ok);
  FakeA8xxStreamModel m2;
  CHECK(m2.run(s2));
  CHECK_EQ(m2.reg(kRbSrgbCntl), 4);
  CHECK_EQ(m2.reg(kSpSrgbCntl), 4);
  CHECK_EQ(m2.reg(kRbMrtBaseGmem.at(2)), q.gmem.base[2]);
  CHECK_EQ(m2.reg(kRbMrtBufInfo.at(3)), 0);
  CHECK_EQ(m2.reg(kRbDepthBufferInfo), 0);
}

void test_model_catches() {
  // The model must refuse streams that break the rules the pass follows; otherwise the pass tests prove nothing.
  Pass p;
  CHECK(make_pass(kA810, 576 * 1024, 64, 64, false, &p));
  DmaArena arena;
  {
    // A7xx-form marker (USES_GMEM in bit 4).
    List<uint32_t> s(arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
    CHECK(emit_render_pass(p.in, w) == StateStatus::Ok);
    // Rewrite every CP_SET_MARKER payload 0x84 to 0x14.
    for (uint64_t i = 0; i + 1 < s.count(); ++i) {
      const adreno_cs::PacketHeader h = adreno_cs::decode_header(adreno_cs::Generation::A8xx, s[i]);
      if (h.ok() && h.is_opcode() && h.opcode == op::kCpSetMarker && s[i + 1] == 0x84) s[i + 1] = 0x14;
    }
    FakeA8xxGmemModel model(p.gmem_bytes, kMemBase, p.mem_bytes);
    model.draw_address = kDraws;
    CHECK(!model.run(s));
  }
  {
    // A unit left with another bin size.
    List<uint32_t> s3(arena);
    adreno_cs::StreamWriter w3(adreno_cs::Generation::A8xx, s3);
    w3.thread_control(kStreamThreads);
    GmemCacheLayout c = p.caches;
    CHECK(emit_cache_placement(c, w3) == StateStatus::Ok);
    CHECK(emit_bin_size(p.gmem.bin_w, p.gmem.bin_h, 0, true, w3) == StateStatus::Ok);
    w3.write_register(kSpBinSize, 0);
    w3.set_marker(0x84);
    w3.indirect_buffer(kDraws, 64);
    FakeA8xxGmemModel model(p.gmem_bytes, kMemBase, p.mem_bytes);
    model.draw_address = kDraws;
    CHECK(!model.run(s3));
    CHECK(model.error && strstr(model.error, "bin size"));
  }
  {
    // A placement on a CCU holding data.
    List<uint32_t> s(arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
    CHECK(emit_cache_placement(p.caches, w) == StateStatus::Ok);
    CHECK(emit_bin_size(p.gmem.bin_w, p.gmem.bin_h, 0, true, w) == StateStatus::Ok);
    w.write_register(kRbMrtBufInfo.at(0), kRbMrtBufInfo_ColorFormat.place(fmt::kFmt6_8_8_8_8Unorm));
    w.set_marker(0x84);
    w.indirect_buffer(kDraws, 64);
    uint32_t cntl = 0;
    CHECK(rb_ccu_cache_cntl(p.caches, &cntl));
    w.write_register(kRbCcuCacheCntl, cntl);
    FakeA8xxGmemModel model(p.gmem_bytes, kMemBase, p.mem_bytes);
    model.draw_address = kDraws;
    CHECK(!model.run(s));
    CHECK(model.error && strstr(model.error, "CCU placement"));
  }
  {
    // Stores without the blit-cache clean: the pass without its last packets.
    List<uint32_t> s(arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
    p.in.draws = 0;
    p.in.draw_dwords = 0;
    CHECK(emit_render_pass(p.in, w) == StateStatus::Ok);
    // The tail is 7 one-dword events of two dwords each and a one-dword wait for idle.
    List<uint32_t> cut(arena);
    for (uint64_t i = 0; i + 15 < s.count(); ++i) cut.push_back(s[i]);
    FakeA8xxGmemModel model(p.gmem_bytes, kMemBase, p.mem_bytes);
    CHECK(model.run(cut));
    CHECK(!model.finish());
  }
}

void test_pass_refusals() {
  Pass p;
  CHECK(make_pass(kA810, 576 * 1024, 300, 200, true, &p));
  DmaArena arena;
  List<uint32_t> s(arena);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
  const auto refused = [&](const PassInput& in, StateStatus expected) {
    const uint64_t before = s.count();
    const StateStatus st = emit_render_pass(in, w);
    CHECK(st == expected);
    CHECK_EQ(s.count(), before);
  };
  PassInput in = p.in;
  in.device = nullptr;
  refused(in, StateStatus::BadArgument);
  in = p.in;
  in.gmem = nullptr;
  refused(in, StateStatus::BadArgument);
  in = p.in;
  in.width = 0x4001;
  refused(in, StateStatus::BadArgument);
  in = p.in;
  in.colors = 9;
  refused(in, StateStatus::BadArgument);
  in = p.in;
  in.colors = 0;
  in.depth.present = false;
  refused(in, StateStatus::BadArgument);
  in = p.in;
  in.color[0].address += 32;
  refused(in, StateStatus::BadArgument);
  in = p.in;
  in.color[0].load = true;   // with clear
  refused(in, StateStatus::BadArgument);
  in = p.in;
  in.color[0].format = fmt::kFmt6None;
  refused(in, StateStatus::BadArgument);
  in = p.in;
  in.depth.address = 1ull << 49;
  refused(in, StateStatus::BadArgument);
  in = p.in;
  in.draws = kDraws + 2;
  refused(in, StateStatus::BadArgument);
  in = p.in;
  in.draw_dwords = 0;
  refused(in, StateStatus::BadArgument);
  // Bins that do not cover the framebuffer, or are not on the device's tile alignment.
  GmemLayout g = p.gmem;
  g.nbins_x = 1;
  g.nbins_y = 1;
  in = p.in;
  in.gmem = &g;
  refused(in, StateStatus::BadArgument);
  g = p.gmem;
  g.bin_w += 16;
  in.gmem = &g;
  refused(in, StateStatus::BadArgument);
  // A layout made for GMEM the caches do not leave: its buffers would overwrite the depth cache.
  g = p.gmem;
  g.end = p.caches.free_bytes + 4096;
  in.gmem = &g;
  refused(in, StateStatus::BadArgument);
  g = p.gmem;
  g.base[1] = g.end;
  in.gmem = &g;
  refused(in, StateStatus::BadArgument);
  g = p.gmem;
  g.base[1] += 1024;
  in.gmem = &g;
  refused(in, StateStatus::BadArgument);
  // GMEM too small for the device's caches.
  in = p.in;
  in.gmem_bytes = 64 * 1024;
  refused(in, StateStatus::Unsupported);
}

void test_pass_out_of_memory() {
  Pass p;
  CHECK(make_pass(kA810, 576 * 1024, 300, 200, true, &p));
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 64; ++n) {
    DmaArena small;
    List<uint32_t> s(small);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, s);
    small.fail_after(n);
    const StateStatus st = emit_render_pass(p.in, w);
    small.clear_failures();
    if (st == StateStatus::Ok) break;
    CHECK(st == StateStatus::Writer);
    ++failures;
  }
  CHECK(failures > 0);
}

}  // namespace

int main() {
  test_stream_start();
  test_cache_placement();
  test_bin_size();
  test_pass_a810();
  test_pass_a840_edges();
  test_pass_load_and_no_store();
  test_pass_stream_shape();
  test_model_catches();
  test_pass_refusals();
  test_pass_out_of_memory();
  if (g_failed) {
    printf("AdrenoA8xxPassTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxPassTest: all passed\n");
  return 0;
}
