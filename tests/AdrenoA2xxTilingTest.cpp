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

// Host test of the GMEM tile passes (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "GMEM tiling" steps 3 and 4): the surfaces, the frame check and its
// refusals, the frame state, the tile begin, the restore texture coordinates against the host FPU, mem2gmem and gmem2mem register by register in
// order on A22x and A20x, the tile draw setup (window offset, the helper-buffer scissor write, the copy offset, A20x PS C64), a whole tile with its
// IBs, every tile of a plan, the sysmem path, and memory failure at every allocation.
#include <stdio.h>
#include <functional>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA2xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxTiling.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using namespace a2xxtest;
using adreno_cs::Generation;
using adreno_cs::WriterError;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kHelper = 0x00800000;
constexpr uint32_t kColorAddress = 0x10000000, kDepthAddress = 0x10200000;
constexpr uint32_t kTexcoords = 0x00801000;
constexpr uint32_t kVteRestore = 0x30F, kVteNormal = 0x43F;
constexpr uint32_t kModeTriangles = 1u << 19 | 2u << 5 | 2u << 8;
constexpr uint32_t kColorControlCopy = 7u | 1u << 5 | 12u << 8;

GmemFrame make_frame(const ChipInfo& chip, ColorFormat color, bool depth, bool restore, bool store) {
  GmemFrame f;
  f.width = 800;
  f.height = 480;
  f.color = color_surface(color, kColorAddress, 800).value();
  if (depth) f.depth = depth_surface(DepthFormat::D24S8, kDepthAddress, 800).value();
  f.color.restore = f.depth.restore = restore;
  f.color.store = f.depth.store = store;
  CHECK(plan_bins(0, 0, 800, 480, f.color.cpp, depth ? 4 : 0, false, chip.gmem_bytes, f.plan) == BinError::None);
  f.helper_address = kHelper;
  return f;
}

std::vector<Item> run(DmaArena& arena, const std::function<void(StreamWriter&)>& emit, bool want_ok = true) {
  List<uint32_t> out(arena);
  StreamWriter w(Generation::A2xx, out);
  emit(w);
  CHECK(w.ok() == want_ok);
  if (!want_ok) CHECK_EQ(out.count(), 0);
  return parse(out);
}

uint32_t program_cntl(const ShaderProgram& vs, const ShaderProgram& ps) {
  return program_regs_field(vs.info.highest_register) | program_regs_field(ps.info.highest_register) << 8 | 1u << 16 | 1u << 17 | 2u << 27;
}

void test_surfaces() {
  const Optional<GmemSurface> c = color_surface(ColorFormat::B8G8R8A8, 0x20000000, 1024);
  CHECK(c.has_value());
  CHECK(c->present && !c->depth && c->colorx == 5 && c->swap == 1 && c->cpp == 4 && c->fetch.format == 6 && c->pitch_pixels == 1024);
  const Optional<GmemSurface> c16 = color_surface(ColorFormat::B5G6R5, 0x20000000, 32);
  CHECK(c16 && c16->colorx == 2 && c16->cpp == 2 && c16->swap == 1);
  const Optional<GmemSurface> d = depth_surface(DepthFormat::D24S8, 0x20001000, 64);
  CHECK(d && d->depth && d->colorx == 5 && d->depthx == 1 && d->cpp == 4 && d->fetch.format == 6 && d->swap == 0);
  const Optional<GmemSurface> d16 = depth_surface(DepthFormat::D16, 0x20001000, 64);
  CHECK(d16 && d16->colorx == 4 && d16->depthx == 0 && d16->cpp == 2 && d16->fetch.format == 10);
  // Refusals: unaligned address, pitch not a multiple of 32, beyond the texture PITCH field, a format outside the enumeration.
  CHECK(!color_surface(ColorFormat::R8G8B8A8, 0x20000800, 64));
  CHECK(!color_surface(ColorFormat::R8G8B8A8, 0x20000000, 0));
  CHECK(!color_surface(ColorFormat::R8G8B8A8, 0x20000000, 48));
  CHECK(color_surface(ColorFormat::R8G8B8A8, 0x20000000, 16352));
  CHECK(!color_surface(ColorFormat::R8G8B8A8, 0x20000000, 16384));
  CHECK(!color_surface(static_cast<ColorFormat>(15), 0x20000000, 64));
  CHECK(!depth_surface(static_cast<DepthFormat>(2), 0x20000000, 64));
  CHECK(!depth_surface(DepthFormat::D16, 0x20000004, 64));
}

void test_frame_valid() {
  const ChipInfo& a220 = chip_info(Model::A220);
  GmemFrame f = make_frame(a220, ColorFormat::R8G8B8A8, true, true, true);
  CHECK(gmem_frame_valid(f));
  CHECK(f.plan.gmem.depth_base != 0 && f.plan.gmem.depth_base % 16384 == 0);
  GmemFrame bad = f;
  bad.color.present = false;
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.color = f.depth;   // a depth surface as colour
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.depth = f.color;   // a colour surface as depth
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.width = 799;       // the area reaches past the surfaces
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.width = bad.height = 8193;
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.plan.gmem.depth_base = 0x1000;   // inside the colour half
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.plan.gmem.depth_base += 0x800;   // not 4 KiB aligned
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.plan.gmem.bytes = bad.plan.gmem.depth_base;   // no room for the depth half
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.plan.bin_w = 544;
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.plan.bin_h = 33;
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.plan.nx += 1;      // the grid no longer covers the area exactly
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.plan.nx = 0;
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.helper_address = kHelper + 2;
  CHECK(!gmem_frame_valid(bad));
  bad = f;
  bad.helper_address = 0xFFFFFFF0u;
  CHECK(!gmem_frame_valid(bad));
  // A frame without depth.
  CHECK(gmem_frame_valid(make_frame(a220, ColorFormat::B5G6R5, false, false, true)));
}

void test_frame_state(DmaArena& arena) {
  const ChipInfo& a220 = chip_info(Model::A220);
  const GmemFrame f = make_frame(a220, ColorFormat::B8G8R8A8, true, false, true);
  std::vector<Item> items = run(arena, [&](StreamWriter& w) { emit_gmem_frame_state(w, f); });
  CHECK(matches(items, 0, {R(reg::kRbSurfaceInfo, f.plan.bin_w), R(reg::kRbColorInfo, 1u << 9 | 5), R(reg::kRbDepthInfo, f.plan.gmem.depth_base | 1),
                           R(reg::kVgtCurrentBinIdMin, 0), R(reg::kVgtCurrentBinIdMax, 0)}));
  CHECK_EQ(items.size(), 5);
  const GmemFrame nodepth = make_frame(a220, ColorFormat::R8G8B8A8, false, false, true);
  items = run(arena, [&](StreamWriter& w) { emit_gmem_frame_state(w, nodepth); });
  CHECK(matches(items, 0, {R(reg::kRbSurfaceInfo, nodepth.plan.bin_w), R(reg::kRbColorInfo, 5), R(reg::kRbDepthInfo, 0)}));
  GmemFrame bad = f;
  bad.color.present = false;
  run(arena, [&](StreamWriter& w) { emit_gmem_frame_state(w, bad); }, false);
}

void test_tile_begin_and_texcoords(DmaArena& arena) {
  const ChipInfo& a220 = chip_info(Model::A220);
  const GmemFrame f = make_frame(a220, ColorFormat::R8G8B8A8, true, true, true);
  const Tile t = tile(f.plan, 0).value();
  std::vector<Item> items = run(arena, [&](StreamWriter& w) { emit_tile_begin(w, f, t); });
  CHECK(matches(items, 0, {R(reg::kRbColorInfo, 1u << 9 | 5), R(reg::kPaScScreenScissorTl, 0), R(reg::kPaScScreenScissorBr, t.w | t.h << 16)}));
  CHECK_EQ(items.size(), 3);
  // A tile outside the plan.
  Tile bad = t;
  bad.w = f.plan.bin_w + 32;
  run(arena, [&](StreamWriter& w) { emit_tile_begin(w, f, bad); }, false);
  bad = t;
  bad.x = f.plan.origin_x + f.plan.width;   // starts past the area
  run(arena, [&](StreamWriter& w) { emit_tile_begin(w, f, bad); }, false);
  bad = t;
  bad.h = 0;
  run(arena, [&](StreamWriter& w) { emit_tile_begin(w, f, bad); }, false);

  // Texture coordinates of every tile against the host FPU.
  for (uint32_t i = 0; i < f.plan.tiles(); ++i) {
    const Tile ti = tile(f.plan, i).value();
    uint32_t tc[6];
    CHECK(restore_texcoords(f, ti, tc));
    const float x0 = static_cast<float>(ti.x) / 800.0f, x1 = static_cast<float>(ti.x + ti.w) / 800.0f;
    const float y0 = static_cast<float>(ti.y) / 480.0f, y1 = static_cast<float>(ti.y + ti.h) / 480.0f;
    CHECK(tc[0] == bits_of(x0) && tc[1] == bits_of(y0) && tc[2] == bits_of(x1) && tc[3] == bits_of(y0) && tc[4] == bits_of(x0) && tc[5] == bits_of(y1));
  }
  uint32_t tc[6];
  CHECK(!restore_texcoords(f, bad, tc));
}

void test_mem2gmem(DmaArena& arena, InternalPrograms& programs) {
  const ChipInfo& a220 = chip_info(Model::A220);
  const GmemFrame f = make_frame(a220, ColorFormat::B8G8R8A8, true, true, false);
  const Tile t = tile(f.plan, 1).value();
  std::vector<Item> items = run(arena, [&](StreamWriter& w) { emit_mem2gmem(w, a220, f, t, kTexcoords, programs); });
  // Slot 26: positions (36 bytes) and this tile's texture coordinates (24 bytes).
  CHECK(items.size() > 2 && items[0].opcode == 0x2d && items[1].opcode == 0x2d);
  CHECK(items[0].payload.size() == 3 && items[0].payload[0] == (1u << 16 | 156) && items[0].payload[1] == (kHelper | 3) && items[0].payload[2] == 36);
  CHECK(items[1].payload.size() == 3 && items[1].payload[0] == (1u << 16 | 158) && items[1].payload[1] == (kTexcoords | 3) && items[1].payload[2] == 24);
  // The blit program with one interpolated input.
  CHECK(items[2].opcode == 0x2b && items[3].opcode == 0x2b && items[2].payload.size() == 2 + programs.blit_vs.words.count());
  CHECK(matches(items, 4, {R(reg::kSqProgramCntl, program_cntl(programs.blit_vs, programs.blit_ps)), R(reg::kSqContextMisc, 1u << 2 | 1u << 8),
                           R(reg::kSqInterpolatorCntl, 0xFFFFFFFFu)}));
  const uint32_t half_w = float_bits_of_ratio(t.w, 2), half_h = float_bits_of_ratio(t.h, 2);
  CHECK_EQ(half_h | 0x80000000u, bits_of(-static_cast<float>(t.h) / 2.0f));
  CHECK(matches(items, 7,
                {R(reg::kTcCntlStatus, 1), R(reg::kVgtIndxOffset, 0), R(reg::kRbColorMask, 0xF), R(reg::kRbDepthcontrol, 1u << 3),
                 R(reg::kPaSuScModeCntl, kModeTriangles), R(reg::kPaScAaMask, 0xFFFF), R(reg::kRbColorcontrol, kColorControlCopy),
                 R(reg::kRbBlendControl, 0x00010001u), R(reg::kPaScWindowScissorTl, 1u << 31), R(reg::kPaScWindowScissorBr, t.w | t.h << 16),
                 R(reg::kPaClVportXscale, half_w), R(reg::kPaClVportXoffset, half_w), R(reg::kPaClVportYscale, half_h | 0x80000000u),
                 R(reg::kPaClVportYoffset, half_h), R(reg::kPaClVteCntl, kVteRestore), R(reg::kPaClClipCntl, 0)}));
  // Depth first (as colour, no swap), then colour (no swap).
  const size_t at = 23;
  CHECK(matches(items, at, {R(reg::kRbColorInfo, f.plan.gmem.depth_base | 5), P(0x2d), R(reg::kVgtMaxVtxIndx, 3), R(reg::kVgtMinVtxIndx, 0), P(0x22),
                            R(reg::kRbColorInfo, 5), P(0x2d), R(reg::kVgtMaxVtxIndx, 3), R(reg::kVgtMinVtxIndx, 0), P(0x22),
                            R(reg::kPaClVteCntl, kVteNormal)}));
  CHECK_EQ(items.size(), at + 11);
  // The texture constants: texture 0, the surface's memory, the frame's size.
  const auto expect_texture = [&](const Item& it, const GmemSurface& s) {
    TextureConstant tc;
    tc.width = 800;
    tc.height = 480;
    tc.pitch_field = 25;
    tc.base_address = s.address;
    tc.format = s.fetch;
    uint32_t want[6];
    CHECK(texture_constant(tc, ArrayView<uint32_t>(want, 6)));
    CHECK(it.payload.size() == 7 && it.payload[0] == (1u << 16));
    for (uint32_t i = 0; i < 6; ++i) CHECK_EQ(it.payload[1 + i], want[i]);
    CHECK_EQ(it.payload[2] & 0xFFFFF000u, s.address);
  };
  expect_texture(items[at + 1], f.depth);
  expect_texture(items[at + 6], f.color);
  const Item& draw = items[at + 4];
  CHECK(draw.payload.size() == 3 && draw.payload[0] == 0 && draw.payload[1] == (8u | 2u << 6 | 1u << 14) && draw.payload[2] == 3);

  // A20x: no index bounds, a wait after each draw.
  const ChipInfo& a200 = chip_info(Model::A200);
  const GmemFrame f20 = make_frame(a200, ColorFormat::R8G8B8A8, false, true, false);
  const Tile t20 = tile(f20.plan, 0).value();
  items = run(arena, [&](StreamWriter& w) { emit_mem2gmem(w, a200, f20, t20, kTexcoords, programs); });
  CHECK(matches(items, at, {R(reg::kRbColorInfo, 5), P(0x2d), P(0x22), P(0x26), R(reg::kPaClVteCntl, kVteNormal)}));
  CHECK_EQ(items.size(), at + 5);
  CHECK(items[at + 2].payload.size() == 2 && items[at + 2].payload[1] == (8u | 2u << 6 | 3u << 16));
  // Only depth restored.
  GmemFrame only_depth = f;
  only_depth.color.restore = false;
  items = run(arena, [&](StreamWriter& w) { emit_mem2gmem(w, a220, only_depth, t, kTexcoords, programs); });
  CHECK_EQ(count_packets(items, 0x22), 1);
  CHECK(matches(items, at, {R(reg::kRbColorInfo, f.plan.gmem.depth_base | 5)}));
  // Nothing to restore: nothing appended.
  GmemFrame none = f;
  none.color.restore = none.depth.restore = false;
  CHECK(!frame_needs_restore(none));
  items = run(arena, [&](StreamWriter& w) { emit_mem2gmem(w, a220, none, t, kTexcoords, programs); });
  CHECK(items.empty());
  // Refusals.
  run(arena, [&](StreamWriter& w) { emit_mem2gmem(w, a220, f, t, kTexcoords + 2, programs); }, false);
  run(arena, [&](StreamWriter& w) { emit_mem2gmem(w, a220, f, t, 0xFFFFFFF0u, programs); }, false);
  InternalPrograms unbuilt(arena);
  run(arena, [&](StreamWriter& w) { emit_mem2gmem(w, a220, f, t, kTexcoords, unbuilt); }, false);
  Tile bad = t;
  bad.w = 0;
  run(arena, [&](StreamWriter& w) { emit_mem2gmem(w, a220, f, bad, kTexcoords, programs); }, false);
}

void test_draw_setup(DmaArena& arena) {
  const ChipInfo& a200 = chip_info(Model::A200);
  const GmemFrame f = make_frame(a200, ColorFormat::B8G8R8A8, true, false, true);
  CHECK(f.plan.tiles() > 2);
  // A tile away from the origin.
  Tile t = tile(f.plan, 0).value();
  for (uint32_t i = 0; i < f.plan.tiles(); ++i) {
    const Tile c = tile(f.plan, i).value();
    if (c.x != 0 && c.y != 0) t = c;
  }
  CHECK(t.x != 0 && t.y != 0);
  std::vector<Item> items = run(arena, [&](StreamWriter& w) { emit_tile_draw_setup(w, a200, f, t); });
  const uint32_t offset = ((0x8000u - t.x) & 0x7FFFu) | ((0x8000u - t.y) & 0x7FFFu) << 16;
  CHECK(matches(items, 0, {R(reg::kRbColorInfo, 1u << 9 | 5), R(reg::kPaScWindowOffset, offset), P(0x3d), R(reg::kRbCopyDestOffset, t.x | t.y << 13),
                           P(0x2d)}));
  CHECK_EQ(items.size(), 5);
  CHECK(items[2].payload.size() == 2 && items[2].payload[0] == kHelper + 60 && items[2].payload[1] == (t.w | t.h << 16));
  const Item& c64 = items[4];
  CHECK(c64.payload.size() == 5 && c64.payload[0] == 0x580 && c64.payload[1] == bits_of(static_cast<float>(t.x)) &&
        c64.payload[2] == bits_of(static_cast<float>(t.y)) && c64.payload[3] == 0 && c64.payload[4] == 0);
  // A22x: no PS C64.
  const ChipInfo& a225 = chip_info(Model::A225);
  const GmemFrame f22 = make_frame(a225, ColorFormat::R8G8B8A8, true, false, true);
  const Tile t22 = tile(f22.plan, 0).value();
  items = run(arena, [&](StreamWriter& w) { emit_tile_draw_setup(w, a225, f22, t22); });
  CHECK_EQ(items.size(), 4);
  CHECK(matches(items, 0, {R(reg::kRbColorInfo, 5)}));
  Tile bad = t;
  bad.y = 0x2000;
  run(arena, [&](StreamWriter& w) { emit_tile_draw_setup(w, a200, f, bad); }, false);
}

void test_gmem2mem(DmaArena& arena, InternalPrograms& programs) {
  const ChipInfo& a220 = chip_info(Model::A220);
  const GmemFrame f = make_frame(a220, ColorFormat::R8G8B8A8, true, false, true);
  std::vector<Item> items = run(arena, [&](StreamWriter& w) { emit_gmem2mem(w, a220, f, programs); });
  CHECK(items[0].opcode == 0x2d && items[0].payload.size() == 3 && items[0].payload[1] == (kHelper | 3));
  CHECK(matches(items, 1, {R(reg::kPaScWindowOffset, 0), R(reg::kVgtIndxOffset, 0), R(reg::kVgtVertexReuseBlockCntl, 0x28F), P(0x2b), P(0x2b),
                           R(reg::kSqProgramCntl, program_cntl(programs.solid_vs, programs.solid_ps)), R(reg::kSqContextMisc, 1u << 2),
                           R(reg::kSqInterpolatorCntl, 0xFFFFFFFFu)}));
  const uint32_t half_w = float_bits_of_ratio(f.plan.bin_w, 2), half_h = float_bits_of_ratio(f.plan.bin_h, 2);
  CHECK(matches(items, 9,
                {R(reg::kPaScAaMask, 0xFFFF), R(reg::kRbDepthcontrol, 1u << 3), R(reg::kPaSuScModeCntl, kModeTriangles), R(reg::kPaScWindowScissorTl, 0),
                 R(reg::kPaScWindowScissorBr, 800u | 480u << 16), R(reg::kPaClClipCntl, 0), R(reg::kPaClVportXscale, half_w),
                 R(reg::kPaClVportXoffset, half_w), R(reg::kPaClVportYscale, half_h), R(reg::kPaClVportYoffset, half_h), R(reg::kPaClVteCntl, kVteNormal)}));
  const uint32_t dest_info = 5u << 4 | 1u << 3 | 0xFu << 14;
  const auto surface = [&](uint32_t gmem_base, uint32_t address) {
    return std::vector<Want>{R(reg::kRbModecontrol, 6), R(reg::kRbColorInfo, gmem_base | 5), R(reg::kRbCopyControl, 0), R(reg::kRbCopyDestBase, address),
                             R(reg::kRbCopyDestPitch, 25), R(reg::kRbCopyDestInfo, dest_info), P(0x26), R(reg::kVgtMaxVtxIndx, 3), P(0x22),
                             R(reg::kRbModecontrol, 4), R(reg::kVgtVertexReuseBlockCntl, 0x3B)};
  };
  CHECK(matches(items, 20, surface(f.plan.gmem.depth_base, kDepthAddress)));
  CHECK(matches(items, 31, surface(0, kColorAddress)));
  CHECK_EQ(items.size(), 42);
  CHECK(items[28].payload.size() == 3 && items[28].payload[1] == (8u | 2u << 6 | 1u << 14) && items[28].payload[2] == 3);

  // A20x, colour only, a BGR format (resolved without swap): no reuse writes, no wait before, a wait after.
  const ChipInfo& a200 = chip_info(Model::A200);
  GmemFrame f20 = make_frame(a200, ColorFormat::B5G6R5, true, false, true);
  f20.depth.store = false;
  items = run(arena, [&](StreamWriter& w) { emit_gmem2mem(w, a200, f20, programs); });
  CHECK(matches(items, 1, {R(reg::kPaScWindowOffset, 0), R(reg::kVgtIndxOffset, 0), P(0x2b)}));
  const size_t at = find_reg(items, reg::kRbModecontrol);
  CHECK(matches(items, at, {R(reg::kRbModecontrol, 6), R(reg::kRbColorInfo, 2), R(reg::kRbCopyControl, 0), R(reg::kRbCopyDestBase, kColorAddress),
                            R(reg::kRbCopyDestPitch, 25), R(reg::kRbCopyDestInfo, 2u << 4 | 1u << 3 | 0xFu << 14), P(0x22), P(0x26),
                            R(reg::kRbModecontrol, 4)}));
  CHECK_EQ(items.size(), at + 9);
  // Nothing stored: nothing appended.
  GmemFrame none = f;
  none.color.store = none.depth.store = false;
  CHECK(run(arena, [&](StreamWriter& w) { emit_gmem2mem(w, a220, none, programs); }).empty());
  InternalPrograms unbuilt(arena);
  run(arena, [&](StreamWriter& w) { emit_gmem2mem(w, a220, f, unbuilt); }, false);
}

void test_whole_tile(DmaArena& arena, InternalPrograms& programs) {
  const ChipInfo& a220 = chip_info(Model::A220);
  const GmemFrame f = make_frame(a220, ColorFormat::R8G8B8A8, true, true, true);
  const Tile t = tile(f.plan, 0).value();
  TileStreams s;
  s.texcoord_address = kTexcoords;
  s.draws_address = 0x01000000;
  s.draws_dwords = 100;
  s.resolve_address = 0x01001000;
  s.resolve_dwords = 60;
  std::vector<Item> items = run(arena, [&](StreamWriter& w) { emit_tile(w, a220, f, t, s, programs); });
  CHECK(matches(items, 0, {R(reg::kRbColorInfo, 1u << 9 | 5), R(reg::kPaScScreenScissorTl, 0)}));
  CHECK_EQ(count_packets(items, 0x22), 2);   // the two restores
  CHECK(items.size() >= 2 && items[items.size() - 2].opcode == 0x37 && items.back().opcode == 0x37);
  CHECK(items[items.size() - 2].payload == (std::vector<uint32_t>{0x01000000, 100}));
  CHECK(items.back().payload == (std::vector<uint32_t>{0x01001000, 60}));
  // Draw setup comes after the restore, the IBs after the setup.
  CHECK(find_reg(items, reg::kPaScWindowOffset) > find_reg(items, reg::kPaClVteCntl));
  // Without draws or resolve: no IB packets.
  TileStreams empty;
  empty.texcoord_address = kTexcoords;
  items = run(arena, [&](StreamWriter& w) { emit_tile(w, a220, f, t, empty, programs); });
  CHECK_EQ(count_packets(items, 0x37), 0);
  // Refusals: a restore without texture coordinates in range, an IB with no address, unaligned IBs.
  TileStreams bad = s;
  bad.texcoord_address = 0xFFFFFFF0u;
  run(arena, [&](StreamWriter& w) { emit_tile(w, a220, f, t, bad, programs); }, false);
  bad = s;
  bad.draws_address = 0;
  run(arena, [&](StreamWriter& w) { emit_tile(w, a220, f, t, bad, programs); }, false);
  bad = s;
  bad.resolve_address = 0x01001002;
  run(arena, [&](StreamWriter& w) { emit_tile(w, a220, f, t, bad, programs); }, false);
  // A20x binning (M1): the tile's bin code and its pipe's stream between the draw setup and the draw IB; A22x has no such stream (refused), nor
  // has a misaligned one.
  {
    const ChipInfo& a200 = chip_info(Model::A200);
    const GmemFrame g = make_frame(a200, ColorFormat::R8G8B8A8, true, true, true);
    const Optional<Tile> ti = tile(g.plan, 0);
    CHECK(ti.has_value());
    if (ti.has_value()) {
      TileStreams binned = s;
      binned.bin_stream_address = 0x02000000;
      items = run(arena, [&](StreamWriter& w) { emit_tile(w, a200, g, ti.value(), binned, programs); });
      const size_t at = find_reg(items, reg::kVgtCurrentBinIdMin);
      const uint32_t code = ((ti.value().row % 6 + 1) << 3) | (ti.value().column % 6 + 1);
      CHECK(at + 3 < items.size() && items[at].value == code);
      CHECK(matches(items, at, {R(reg::kVgtCurrentBinIdMin, code), R(reg::kVgtCurrentBinIdMax, code), P(0x4b), P(0x37)}));
      if (at + 2 < items.size()) CHECK(items[at + 2].payload == (std::vector<uint32_t>{0x02000000}));
      CHECK(find_reg(items, reg::kPaScWindowOffset) < at);   // after the draw setup
      binned.bin_stream_address = 0x02000002;
      run(arena, [&](StreamWriter& w) { emit_tile(w, a200, g, ti.value(), binned, programs); }, false);
    }
    TileStreams a22x = s;
    a22x.bin_stream_address = 0x02000000;
    run(arena, [&](StreamWriter& w) { emit_tile(w, a220, f, t, a22x, programs); }, false);
  }

  // Every tile of plans for every chip: valid, and together they cover the area once.
  for (const ChipInfo& chip : all_chips()) {
    GmemFrame g = make_frame(chip, ColorFormat::R8G8B8A8, true, true, true);
    uint64_t area = 0;
    for (uint32_t i = 0; i < g.plan.tiles(); ++i) {
      const Tile ti = tile(g.plan, i).value();
      area += uint64_t{ti.w} * ti.h;
      List<uint32_t> out(arena);
      StreamWriter w(Generation::A2xx, out);
      emit_tile(w, chip, g, ti, s, programs);
      CHECK(w.ok());
    }
    CHECK_EQ(area, 800u * 480u);
  }

  // Memory failure at every allocation: an error, nothing kept.
  const uint64_t heap = arena.live_heap_allocations();
  bool done = false;
  for (uint32_t n = 0; n < 64 && !done; ++n) {
    List<uint32_t> out(arena);
    StreamWriter w(Generation::A2xx, out);
    arena.fail_after(n);
    emit_tile(w, a220, f, t, s, programs);
    emit_gmem2mem(w, a220, f, programs);
    arena.clear_failures();
    done = w.ok();
    if (!done) CHECK(w.error() == WriterError::OutOfMemory);
  }
  CHECK(done);
  CHECK_EQ(arena.live_heap_allocations(), heap);
}

void test_sysmem(DmaArena& arena) {
  const ChipInfo& a200 = chip_info(Model::A200);
  const GmemSurface c = color_surface(ColorFormat::B8G8R8A8, kColorAddress, 832).value();
  std::vector<Item> items = run(arena, [&](StreamWriter& w) { emit_sysmem_setup(w, a200, c, 800, 480); });
  CHECK(matches(items, 0, {R(reg::kRbSurfaceInfo, 832), R(reg::kRbColorInfo, kColorAddress | 1u << 6 | 1u << 9 | 5), R(reg::kPaScScreenScissorTl, 1u << 31),
                           R(reg::kPaScScreenScissorBr, 800u | 480u << 16), R(reg::kPaScWindowOffset, 0), R(reg::kVgtCurrentBinIdMin, 0),
                           R(reg::kVgtCurrentBinIdMax, 0), P(0x2d)}));
  CHECK_EQ(items.size(), 8);
  CHECK(items[7].payload == (std::vector<uint32_t>{0x580, 0, 0, 0, 0}));
  const ChipInfo& a220 = chip_info(Model::A220);
  items = run(arena, [&](StreamWriter& w) { emit_sysmem_setup(w, a220, c, 800, 480); });
  CHECK_EQ(items.size(), 7);
  // Refusals: a depth surface, wider than the pitch, zero size, a missing surface.
  const GmemSurface d = depth_surface(DepthFormat::D24S8, kDepthAddress, 832).value();
  run(arena, [&](StreamWriter& w) { emit_sysmem_setup(w, a220, d, 800, 480); }, false);
  run(arena, [&](StreamWriter& w) { emit_sysmem_setup(w, a220, c, 833, 480); }, false);
  run(arena, [&](StreamWriter& w) { emit_sysmem_setup(w, a220, c, 800, 0); }, false);
  run(arena, [&](StreamWriter& w) { emit_sysmem_setup(w, a220, GmemSurface(), 800, 480); }, false);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  {
    InternalPrograms programs(arena);
    CHECK(programs.build() == isa::ProgramError::None);
    test_surfaces();
    test_frame_valid();
    test_frame_state(arena);
    test_tile_begin_and_texcoords(arena);
    test_mem2gmem(arena, programs);
    test_draw_setup(arena);
    test_gmem2mem(arena, programs);
    test_whole_tile(arena, programs);
    test_sysmem(arena);
  }
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("AdrenoA2xxTilingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxTilingTest: all passed\n");
  return 0;
}
