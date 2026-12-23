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

// Host test of the A4xx draws, queries and tiled rendering (AdrenoA4xxDraw, AdrenoA4xxBins; docs/Hardware/Qualcomm/AdrenoA4xx.md 10 "Draw
// packets" and 11 "Tiled rendering (GMEM)", "Queries"). Streams go through the CP model of FakeAdrenoA4xxStream.hpp. Covered: the draw initiator
// bits, direct draws with and without an index buffer (3 and 6 dwords), the first-index offset, base vertex and instance, restart; indirect
// draws; recorded initiator positions and VIS_CULL patching; the occlusion and time query sequences; the bin layout worked by hand for a 1080p
// frame and an offset scissor, and a randomized sweep of its invariants (coverage, pipes, indices, GMEM fit); the tile setup with and without
// binning, render prep, restore and resolve state, and the system-memory setup; every refusal appends nothing.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA4xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxBins.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;
using formats::ApiFormat;
namespace r = hardware::adreno_a4xx::reg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Stream {
  drivertest::DmaArena arena{1ull << 22};
  List<uint32_t> list{arena};
  StreamWriter out{Generation::A4xx, list};
  FakeAdrenoA4xxStream run() const { return FakeAdrenoA4xxStream::from(list); }
};

template <class F>
bool refused(F&& emit) {
  Stream t;
  emit(t.out);
  return !t.out.ok() && t.list.count() == 0;
}

void test_initiator() {
  CHECK(draw_initiator(Primitive::Triangles, IndexSize::None, Visibility::Ignore) == (4u | (2u << 6)));
  CHECK(draw_initiator(Primitive::TriangleStrip, IndexSize::U16, Visibility::Use) == (6u | (0u << 6) | (1u << 8) | (1u << 10)));
  CHECK(draw_initiator(Primitive::Lines, IndexSize::U8, Visibility::Ignore) == 2u);
  CHECK(draw_initiator(Primitive::TrianglesAdjacency, IndexSize::U32, Visibility::Ignore) == (0xcu | (2u << 10)));
  CHECK(with_visibility(0x506u, Visibility::Ignore) == 0x406u && with_visibility(0x406u, Visibility::Use) == 0x506u);
}

void test_draws() {
  Stream s;
  DrawPositions positions(s.arena);
  Draw d;
  d.count = 36;
  d.instances = 4;
  d.first_vertex = 10;
  d.first_instance = 2;
  emit_draw(s.out, d, &positions);
  Draw i;
  i.primitive = Primitive::TriangleStrip;
  i.count = 100;
  i.index_size = IndexSize::U16;
  i.index_address = 0x10000;
  i.index_buffer_bytes = 400;
  i.first_index = 50;
  i.first_vertex = static_cast<uint32_t>(-5);
  i.restart = true;
  i.restart_index = 0xffff;
  emit_draw(s.out, i, &positions);
  CHECK(s.out.ok() && positions.count() == 2);
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok());
  const auto draws = m.commands_of(0x38);
  CHECK(draws.size() == 2);
  CHECK(draws[0].payload.size() == 3 && draws[0].payload[0] == (4u | (2u << 6)) && draws[0].payload[1] == 4 && draws[0].payload[2] == 36);
  CHECK(draws[1].payload.size() == 6 && draws[1].payload[0] == (6u | (1u << 10)) && draws[1].payload[1] == 1 && draws[1].payload[2] == 100 &&
        draws[1].payload[3] == 0 && draws[1].payload[4] == 0x10000 + 100 && draws[1].payload[5] == 300);
  CHECK(s.list[positions[0]] == draws[0].payload[0] && s.list[positions[1]] == draws[1].payload[0]);
  CHECK(m.reg(r::kVfdIndexOffset) == 0xfffffffbu && m.reg(r::kVfdIndexOffset + 1) == 0 && m.reg(r::kPcRestartIndex) == 0xffff);
  CHECK(m.writes_of(r::kVfdIndexOffset) == 2 && m.writes_of(r::kPcRestartIndex) == 2);
  // The first draw's values, before the second overwrote them.
  CHECK(m.writes()[0].reg == r::kVfdIndexOffset && m.writes()[0].value == 10 && m.writes()[1].value == 2 && m.writes()[2].reg == r::kPcRestartIndex &&
        m.writes()[2].value == 0xffffffffu);

  // Patching VIS_CULL.
  CHECK(patch_draw_visibility(s.list.view(), static_cast<const DrawPositions&>(positions).view(), Visibility::Use));
  CHECK(((s.list[positions[0]] >> 8) & 3) == 1 && ((s.list[positions[1]] >> 8) & 3) == 1 && (s.list[positions[1]] & 0xff) == 6);
  const uint32_t outside = static_cast<uint32_t>(s.list.count());
  const uint32_t before = s.list[positions[0]];
  const uint32_t bad[2] = {positions[0], outside};
  CHECK(!patch_draw_visibility(s.list.view(), ArrayView<const uint32_t>(bad, 2), Visibility::Ignore) && s.list[positions[0]] == before);

  // Indirect.
  Stream t;
  IndirectDraw a;
  a.arguments = 0x20000;
  emit_draw_indirect(t.out, a);
  IndirectDraw b;
  b.primitive = Primitive::Lines;
  b.arguments = 0x20010;
  b.index_size = IndexSize::U32;
  b.index_address = 0x30000;
  b.index_buffer_bytes = 0x1000;
  emit_draw_indirect(t.out, b);
  FakeAdrenoA4xxStream mt = t.run();
  CHECK(t.out.ok() && mt.ok());
  const auto plain = mt.commands_of(0x28), indexed = mt.commands_of(0x29);
  CHECK(plain.size() == 1 && plain[0].payload.size() == 2 && plain[0].payload[0] == (4u | (2u << 6)) && plain[0].payload[1] == 0x20000);
  CHECK(indexed.size() == 1 && indexed[0].payload.size() == 4 && indexed[0].payload[0] == (2u | (2u << 10)) && indexed[0].payload[1] == 0x30000 &&
        indexed[0].payload[2] == 0x1000 && indexed[0].payload[3] == 0x20010);
  CHECK(mt.reg(r::kPcRestartIndex) == 0xffffffffu && !mt.has(r::kVfdIndexOffset));

  // Refusals.
  Draw z = d;
  z.count = 0;
  CHECK(refused([&](StreamWriter& o) { emit_draw(o, z); }));
  z = d;
  z.instances = 0;
  CHECK(refused([&](StreamWriter& o) { emit_draw(o, z); }));
  z = d;
  z.restart = true;
  CHECK(refused([&](StreamWriter& o) { emit_draw(o, z); }));
  z = i;
  z.index_address = 0x10001;
  CHECK(refused([&](StreamWriter& o) { emit_draw(o, z); }));
  z = i;
  z.count = 151;   // 50 + 151 indices of 2 bytes > 400
  CHECK(refused([&](StreamWriter& o) { emit_draw(o, z); }));
  z.count = 150;
  Stream ok;
  emit_draw(ok.out, z);
  CHECK(ok.out.ok());
  z = i;
  z.first_index = 0x80000000u;
  CHECK(refused([&](StreamWriter& o) { emit_draw(o, z); }));
  z = i;
  z.index_address = 0xffffff00u;
  CHECK(refused([&](StreamWriter& o) { emit_draw(o, z); }));
  z = d;
  z.primitive = static_cast<Primitive>(0x1f);
  CHECK(refused([&](StreamWriter& o) { emit_draw(o, z); }));
  IndirectDraw y = a;
  y.arguments = 0x20002;
  CHECK(refused([&](StreamWriter& o) { emit_draw_indirect(o, y); }));
  y = b;
  y.index_address = 0;
  CHECK(refused([&](StreamWriter& o) { emit_draw_indirect(o, y); }));

  Stream rect;
  emit_rect_draw(rect.out);
  const auto rd = rect.run().commands_of(0x38);
  CHECK(rd.size() == 1 && rd[0].payload.size() == 3 && rd[0].payload[0] == (8u | (2u << 6)) && rd[0].payload[1] == 1 && rd[0].payload[2] == 2);
}

void test_queries() {
  Stream s;
  emit_query_base(s.out, 0x40000);
  emit_occlusion_sample(s.out, 0x80);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok() && m.reg(r::kCpScratch(4)) == 0x40000);
  const auto& c = m.commands();
  CHECK(c.size() == 4 && c[0].opcode == 0x26);
  CHECK(c[1].opcode == 0x2d && c[1].payload.size() == 3 && c[1].payload[0] == ((4u << 16) | 0xfau | (1u << 31)) && c[1].payload[1] == 0x057c &&
        c[1].payload[2] == (0x80u | 2u));
  CHECK(c[2].opcode == 0x38 && c[2].payload.size() == 3 && c[2].payload[0] == (1u | (2u << 6) | (1u << 8)) && c[2].payload[1] == 1 && c[2].payload[2] == 0);
  CHECK(c[3].opcode == 0x46 && c[3].payload.size() == 1 && c[3].payload[0] == 0x15);
  CHECK(refused([](StreamWriter& o) { emit_occlusion_sample(o, 0x82); }));
  CHECK(refused([](StreamWriter& o) { emit_query_base(o, 0x40001); }));
  const uint64_t pairs[6] = {10, 30, 5, 5, 100, 140};
  CHECK(occlusion_result(ArrayView<const uint64_t>(pairs, 6)) == 60 && occlusion_result(ArrayView<const uint64_t>(pairs, 0)) == 0);

  Stream t;
  emit_timestamp_sample(t.out, 0x10, 0x5080);
  CHECK(t.out.ok());
  FakeAdrenoA4xxStream mt = t.run();
  const auto& tc = mt.commands();
  CHECK(tc.size() == 6);
  CHECK(tc[0].opcode == 0x3e && tc[0].payload.size() == 2 && tc[0].payload[0] == (0x9cu | (1u << 18) | (1u << 30)) && tc[0].payload[1] == 0x5080);
  CHECK(tc[1].opcode == 0x3d && tc[1].payload.size() == 2 && tc[1].payload[0] == 0x5088 && tc[1].payload[1] == 0x10);
  CHECK(tc[2].opcode == 0x3e && tc[2].payload[0] == (0x57cu | (1u << 18) | (1u << 31)) && tc[2].payload[1] == 0x5088);
  CHECK(tc[3].opcode == 0x42 && tc[3].payload[0] == ((1u << 16) | 0x20cu) && tc[3].payload[1] == 0x5088);
  CHECK(tc[4].opcode == 0x42 && tc[4].payload[0] == ((1u << 16) | 0x20du) && tc[4].payload[1] == 0x5080);
  CHECK(tc[5].opcode == 0x42 && tc[5].payload[0] == ((1u << 16) | 0x20du) && tc[5].payload[1] == 0x5084);
  CHECK(refused([](StreamWriter& o) { emit_timestamp_sample(o, 0x10, 0x5084); }));
  CHECK(refused([](StreamWriter& o) { emit_timestamp_sample(o, 0x11, 0x5080); }));
  CHECK(refused([](StreamWriter& o) { emit_timestamp_sample(o, 0x10, 0); }));
  CHECK(cycles_to_nanoseconds(600000000, 600000000) == 1000000000ull && cycles_to_nanoseconds(3, 600000000) == 5 &&
        cycles_to_nanoseconds(1, 0) == 0 && cycles_to_nanoseconds(~0ull, 500000000) == (~0ull / 500000000) * 1000000000ull + ((~0ull % 500000000) * 2));
}

void test_half_of() {
  CHECK(half_of(0) == 0 && half_of(2) == 0x3f800000u && half_of(1) == 0x3f000000u && half_of(-2) == 0xbf800000u);
  CHECK(half_of(1920) == 0x44700000u /* 960 */ && half_of(-1080) == 0xc4070000u /* -540 */ && half_of(3) == 0x3fc00000u);
}

BinRequest request_1080p() {
  BinRequest q;
  q.area = Rect{0, 0, 1920, 1080};
  q.color_cpp[0] = 4;
  q.depth_cpp = 4;
  q.gmem_bytes = 1u << 20;
  return q;
}

void test_layout_hand() {
  drivertest::DmaArena arena(1ull << 22);
  List<Bin> bins(arena);
  BinLayout l;
  CHECK(layout_bins(request_1080p(), l, bins));
  // Worked by hand (see the status file): 4 x 5 fits first, then (3, 6) has fewer bins and fits; 640 x 192 bins.
  CHECK(l.bin_width == 640 && l.bin_height == 192 && l.nx == 3 && l.ny == 6 && l.tpp_x == 3 && l.tpp_y == 1 && l.binning);
  CHECK(l.color_base[0] == 0 && l.depth_base == 491520 && l.stencil_base == 0);
  for (uint32_t p = 0; p < 6; ++p) CHECK(l.pipes[p].x == 0 && l.pipes[p].y == p && l.pipes[p].w == 3 && l.pipes[p].h == 1);
  CHECK(l.pipes[6].w == 0 && l.pipes[7].h == 0);
  CHECK(bins.count() == 18);
  CHECK(bins[0].x == 1280 && bins[0].y == 0 && bins[0].width == 640 && bins[0].height == 192 && bins[0].pipe == 0 && bins[0].index == 2);
  CHECK(bins[2].x == 0 && bins[2].index == 0 && bins[3].x == 0 && bins[3].y == 192 && bins[3].pipe == 1 && bins[3].index == 0);
  CHECK(bins[15].x == 0 && bins[15].y == 960 && bins[15].height == 120 && bins[15].pipe == 5 && bins[15].index == 0);

  BinRequest off;
  off.area = Rect{40, 70, 100, 50};
  off.color_cpp[0] = 4;
  off.gmem_bytes = 1u << 20;
  CHECK(layout_bins(off, l, bins));
  CHECK(l.minx == 32 && l.miny == 64 && l.width == 108 && l.height == 56 && l.bin_width == 128 && l.bin_height == 64 && l.nx == 1 && l.ny == 1 &&
        !l.binning);
  CHECK(bins.count() == 1 && bins[0].x == 32 && bins[0].y == 64 && bins[0].width == 108 && bins[0].height == 56);

  // Two bins only: no binning.
  BinRequest two;
  two.area = Rect{0, 0, 2000, 100};
  two.color_cpp[0] = 4;
  two.gmem_bytes = 1u << 20;
  CHECK(layout_bins(two, l, bins) && l.nx == 2 && l.ny == 1 && !l.binning && bins.count() == 2 && bins[0].x == 1024 && bins[1].x == 0 &&
        bins[0].width == 2000 - 1024);

  BinRequest tight = request_1080p();
  tight.gmem_bytes = 4095;
  CHECK(!layout_bins(tight, l, bins));
  BinRequest empty = request_1080p();
  empty.area.width = 0;
  CHECK(!layout_bins(empty, l, bins));
  BinRequest big = request_1080p();
  big.area = Rect{0, 0, 0x4001, 16};
  CHECK(!layout_bins(big, l, bins));
  BinRequest fat = request_1080p();
  fat.color_cpp[3] = 17;
  CHECK(!layout_bins(fat, l, bins));
  // The Z32F_S8X24 stencil plane comes after depth; MRT bases in order with 16 KiB alignment.
  BinRequest mrt;
  mrt.area = Rect{0, 0, 64, 64};
  mrt.color_cpp[0] = 4;
  mrt.color_cpp[2] = 8;
  mrt.depth_cpp = 4;
  mrt.stencil_cpp = 1;
  mrt.gmem_bytes = 1u << 20;
  CHECK(layout_bins(mrt, l, bins) && l.color_base[0] == 0 && l.color_base[1] == 0 && l.color_base[2] == 16384 && l.depth_base == 49152 &&
        l.stencil_base == 65536);
  // Out of memory for the bin list.
  drivertest::DmaArena small(1ull << 22);
  List<Bin> few(small);
  small.fail_after(0);
  CHECK(!layout_bins(request_1080p(), l, few));
  small.clear_failures();
}

uint32_t lcg(uint32_t& s) {
  s = s * 1664525u + 1013904223u;
  return s >> 8;
}

void test_layout_sweep() {
  drivertest::DmaArena arena(1ull << 24);
  List<Bin> bins(arena);
  uint32_t seed = 0x1234;
  uint32_t layouts = 0;
  for (uint32_t n = 0; n < 3000; ++n) {
    BinRequest q;
    q.area.x = lcg(seed) % 2048;
    q.area.y = lcg(seed) % 2048;
    q.area.width = 1 + lcg(seed) % 4096;
    q.area.height = 1 + lcg(seed) % 4096;
    const uint32_t targets = lcg(seed) % 9;
    for (uint32_t i = 0; i < targets; ++i) q.color_cpp[i] = 1u << (lcg(seed) % 5);
    q.depth_cpp = (lcg(seed) % 3) * 2;
    q.stencil_cpp = q.depth_cpp == 4 ? lcg(seed) % 2 : 0;
    q.gmem_bytes = (lcg(seed) & 1) ? (1u << 20) : (lcg(seed) % (2u << 20));
    BinLayout l;
    if (!layout_bins(q, l, bins)) continue;
    ++layouts;
    CHECK(l.bin_width % 32 == 0 && l.bin_height % 32 == 0 && l.bin_width <= 1024 && l.bin_height <= 992 && l.minx % 32 == 0 && l.miny % 32 == 0);
    CHECK(bins.count() == uint64_t{l.nx} * l.ny && l.nx * l.bin_width >= l.width && (l.nx - 1) * l.bin_width < l.width &&
          l.ny * l.bin_height >= l.height && (l.ny - 1) * l.bin_height < l.height);
    // GMEM fit.
    uint64_t end = 0;
    for (uint32_t i = 0; i < kMaxRenderTargets; ++i)
      if (q.color_cpp[i] != 0) {
        CHECK(l.color_base[i] % kGmemPageAlignment == 0 && l.color_base[i] >= end);
        end = l.color_base[i] + uint64_t{q.color_cpp[i]} * l.bin_width * l.bin_height;
      }
    if (q.depth_cpp) end = l.depth_base + uint64_t{q.depth_cpp} * l.bin_width * l.bin_height;
    if (q.stencil_cpp) end = l.stencil_base + uint64_t{q.stencil_cpp} * l.bin_width * l.bin_height;
    CHECK(end <= q.gmem_bytes);
    // Coverage, pipes, indices.
    uint64_t area = 0;
    std::vector<std::vector<bool>> used(kVscPipes);
    uint32_t pipes = 0;
    for (const VscPipe& p : l.pipes) pipes += p.w != 0;
    CHECK(pipes <= kVscPipes && pipes >= 1);
    for (uint32_t p = 0; p < kVscPipes; ++p) used[p].assign(uint32_t{l.pipes[p].w} * l.pipes[p].h, false);
    for (uint64_t i = 0; i < bins.count(); ++i) {
      const Bin& b = bins[i];
      area += uint64_t{b.width} * b.height;
      CHECK(b.x >= l.minx && b.y >= l.miny && b.x + b.width <= l.minx + l.width && b.y + b.height <= l.miny + l.height);
      CHECK((b.x - l.minx) % l.bin_width == 0 && (b.y - l.miny) % l.bin_height == 0);
      const uint32_t column = (b.x - l.minx) / l.bin_width, row = (b.y - l.miny) / l.bin_height;
      CHECK(b.pipe < kVscPipes);
      const VscPipe& p = l.pipes[b.pipe];
      CHECK(column >= p.x && column < uint32_t{p.x} + p.w && row >= p.y && row < uint32_t{p.y} + p.h);
      CHECK(b.index == (row - p.y) * p.w + (column - p.x) && b.index < used[b.pipe].size() && !used[b.pipe][b.index]);
      if (b.index < used[b.pipe].size()) used[b.pipe][b.index] = true;
      // Serpentine order.
      CHECK(row == i / l.nx && column == ((row & 1) == 0 ? l.nx - 1 - i % l.nx : i % l.nx));
    }
    CHECK(area == uint64_t{l.width} * l.height);
    CHECK(l.binning == (l.minx == 0 && l.miny == 0 && l.tpp_x * l.tpp_y <= 32 && l.tpp_x <= 15 && l.tpp_y <= 15 && l.nx * l.ny > 2));
  }
  CHECK(layouts > 1000);
}

TileSetup setup_for() {
  TileSetup t;
  t.framebuffer_width = 1920;
  t.framebuffer_height = 1080;
  t.size_address = 0x100000;
  for (uint32_t p = 0; p < kVscPipes; ++p) t.pipe_data[p] = 0x200000 + p * kVscPipeDataBytes;
  t.binning_ib = 0x800000;
  t.binning_ib_dwords = 64;
  return t;
}

void test_tile_setup() {
  drivertest::DmaArena arena(1ull << 22);
  List<Bin> bins(arena);
  BinLayout l;
  CHECK(layout_bins(request_1080p(), l, bins));
  const TileSetup t = setup_for();
  Stream s;
  emit_tile_setup(s.out, l, t);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok());
  CHECK(m.reg(r::kVscBinSize) == (20u | (6u << 5)) && m.reg(r::kVscSizeAddress) == 0x100000);
  CHECK(m.reg(r::kVscPipeConfig(0)) == (0u | (0u << 10) | (3u << 20) | (1u << 24)) && m.reg(r::kVscPipeConfig(5)) == ((5u << 10) | (3u << 20) | (1u << 24)) &&
        m.reg(r::kVscPipeConfig(6)) == 0);
  CHECK(m.reg(r::kVscPipeDataAddress(7)) == 0x200000 + 7 * 0x40000 && m.reg(r::kVscPipeDataLength(3)) == 0x40000 - 32);
  CHECK(m.reg(r::kRbFrameBufferDimension) == (1920u | (1080u << 16)) && m.writes_of(r::kRbFrameBufferDimension) == 2);
  CHECK(m.reg(r::kPcBinningCommand) == 0 && m.writes_of(r::kPcBinningCommand) == 2);
  CHECK(m.reg(r::kRbRenderControl) == 0x29 && m.reg(r::kRbBinOffset) == 0 && m.reg(r::kGrasScScreenScissorBr) == (1919u | (1079u << 16)));
  CHECK(m.reg(r::kRbMrtControl(0)) == (0xfu << 24) && m.reg(r::kRbMrtControl(7)) == (0xfu << 24));
  CHECK(m.reg(r::kGrasScControl) == 0x800 && m.writes_of(r::kGrasScControl) == 2);
  CHECK(m.reg(r::kRbModeControl) == (20u | (6u << 8) | (1u << 16)) && m.writes_of(r::kRbModeControl) == 2);
  // The binning IB between the two PC_BINNING_COMMAND writes, CACHE_FLUSH after.
  const auto ib = m.commands_of(0x37);
  CHECK(ib.size() == 1 && ib[0].payload.size() == 2 && ib[0].payload[0] == 0x800000 && ib[0].payload[1] == 64);
  const auto flush = m.commands_of(0x46);
  CHECK(flush.size() == 1 && flush[0].payload[0] == 6 && flush[0].position > ib[0].position);
  // The tiling-pass GRAS_SC_CONTROL came first.
  for (const auto& w : m.writes())
    if (w.reg == r::kGrasScControl) {
      CHECK(w.value == 0x804);
      break;
    }

  // Without binning.
  BinRequest off;
  off.area = Rect{40, 70, 100, 50};
  off.color_cpp[0] = 4;
  off.gmem_bytes = 1u << 20;
  CHECK(layout_bins(off, l, bins));
  TileSetup t2 = setup_for();
  t2.binning_ib = 0;
  Stream s2;
  emit_tile_setup(s2.out, l, t2);
  FakeAdrenoA4xxStream m2 = s2.run();
  CHECK(s2.out.ok() && !m2.has(r::kPcBinningCommand) && m2.reg(r::kRbModeControl) == (4u | (2u << 8) | (1u << 16)) && m2.commands_of(0x37).empty());
  // Refusals.
  CHECK(refused([&](StreamWriter& o) {
    TileSetup bad = setup_for();
    bad.framebuffer_width = 0;
    emit_tile_setup(o, l, bad);
  }));
  BinLayout binned;
  CHECK(layout_bins(request_1080p(), binned, bins));
  CHECK(refused([&](StreamWriter& o) {
    TileSetup bad = setup_for();
    bad.pipe_data[3] = 0;
    emit_tile_setup(o, binned, bad);
  }));
  CHECK(refused([&](StreamWriter& o) {
    TileSetup bad = setup_for();
    bad.binning_ib = 0;
    emit_tile_setup(o, binned, bad);
  }));
}

void test_bin_passes() {
  drivertest::DmaArena arena(1ull << 22);
  List<Bin> bins(arena);
  BinLayout l;
  CHECK(layout_bins(request_1080p(), l, bins));
  const TileSetup t = setup_for();
  RenderTarget rt;
  rt.format = ApiFormat::R8G8B8A8_UNORM;
  rt.gmem_base = l.color_base[0];
  MrtState mrt;
  mrt.targets = ArrayView<const RenderTarget>(&rt, 1);
  mrt.gmem = true;
  mrt.bin_width = l.bin_width;

  Stream s;
  emit_tile_prep(s.out, l, ApiFormat::Z24_UNORM_S8_UINT);
  emit_render_prep(s.out, l, bins[15], t, mrt);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok());
  CHECK(m.reg(r::kRbDepthInfo) == (2u | 491520u) && m.reg(r::kRbDepthPitch) == 640 * 4 / 32);
  CHECK(m.reg(r::kPcVstreamControl) == ((3u << 16) | (0u << 22)));
  const auto set_bin_data = m.commands_of(0x2f), set_bin = m.commands_of(0x4c);
  CHECK(set_bin_data.size() == 1 && set_bin_data[0].payload[0] == 0x200000 + 5 * 0x40000 && set_bin_data[0].payload[1] == 0x100000 + 20);
  CHECK(set_bin.size() == 1 && set_bin[0].payload.size() == 3 && set_bin[0].payload[0] == 0 && set_bin[0].payload[1] == (0u | (960u << 16)) &&
        set_bin[0].payload[2] == (639u | (1079u << 16)));
  CHECK(m.commands_of(0x46).size() == 1 && m.commands_of(0x46)[0].payload[0] == 7);
  CHECK(m.reg(r::kRbMrtBufInfo(0)) == (26u | (2u << 6) | (160u << 14)) && m.reg(r::kRbBinOffset) == (960u << 16) &&
        m.reg(r::kGrasScScreenScissorTl) == (960u << 16) && m.reg(r::kGrasScScreenScissorBr) == (639u | (1079u << 16)) && m.reg(r::kRbRenderControl) == 8);
  CHECK(refused([&](StreamWriter& o) {
    MrtState linear = mrt;
    linear.gmem = false;
    emit_render_prep(o, l, bins[0], t, linear);
  }));
  // Without binning: PC_VSTREAM_CONTROL 0, no visibility stream.
  BinLayout nb = l;
  nb.binning = false;
  Stream s2;
  emit_render_prep(s2.out, nb, bins[0], t, mrt);
  FakeAdrenoA4xxStream m2 = s2.run();
  CHECK(m2.reg(r::kPcVstreamControl) == 0 && m2.commands_of(0x2f).empty() && m2.commands_of(0x46).empty());

  // Restore.
  Stream rs;
  emit_restore_coordinates(rs.out, 0x9000, bins[0], 1920, 1080);
  emit_restore_state(rs.out, l, bins[15], 1);
  emit_restore_depth_state(rs.out);
  emit_restore_end(rs.out, l);
  CHECK(rs.out.ok());
  FakeAdrenoA4xxStream mr = rs.run();
  const auto coords = mr.commands_of(0x3d);
  // 1280/1920 = 2/3, 0, 1, 192/1080.
  CHECK(coords.size() == 1 && coords[0].payload.size() == 5 && coords[0].payload[0] == 0x9000 && coords[0].payload[1] == 0x3f2aaaabu &&
        coords[0].payload[2] == 0 && coords[0].payload[3] == 0x3f800000u && coords[0].payload[4] == 0x3e360b61u);
  CHECK(mr.reg(r::kRbMrtControl(3)) == ((0xcu << 8) | (0xfu << 24)) && mr.reg(r::kRbMrtBlendControl(5)) == 0x00010001u);
  CHECK(mr.reg(r::kRbRenderComponents) == 0xf && mr.reg(r::kGrasSuModeControl) == (1u << 20));
  CHECK(mr.reg(r::kGrasClVportXoffset0) == 0x43a00000u /* 320 */ && mr.reg(r::kGrasClVportYoffset0) == 0x42700000u /* 60 */ &&
        mr.reg(r::kGrasClVportYscale0) == 0xc2700000u && mr.reg(r::kGrasClVportZscale0) == 0x3f800000u);
  CHECK(mr.reg(r::kGrasScWindowScissorBr) == (639u | (119u << 16)) && mr.reg(r::kGrasScScreenScissorBr) == (639u | (119u << 16)));
  CHECK(mr.reg(r::kRbStencilControl) == ((7u << 8) | (7u << 20)) && mr.reg(r::kRbStencilControl2) == 0 &&
        mr.reg(r::kPcPrimVtxCntl) == ((1u << 25) | 1u) && mr.reg(r::kVfdIndexOffset) == 0 && mr.reg(r::kVfdIndexOffset + 1) == 0);
  // The depth restore overrides, then the end state.
  CHECK(mr.reg(r::kRbDepthControl) == (2u | 4u | (7u << 4) | (1u << 16)) && mr.reg(r::kGrasAlphaControl) == 4 && mr.reg(r::kGrasClClipCntl) == 0x80000);
  CHECK(mr.writes_of(r::kGrasClClipCntl) == 2 && mr.reg(r::kGrasScControl) == 0 && mr.reg(r::kRbModeControl) == (20u | (6u << 8) | (1u << 16)));
  for (const auto& w : mr.writes())
    if (w.reg == r::kGrasScControl) {
      CHECK(w.value == 0x1800);
      break;
    }
  CHECK(refused([&](StreamWriter& o) { emit_restore_coordinates(o, 0x9002, bins[0], 1920, 1080); }));
  CHECK(refused([&](StreamWriter& o) { emit_restore_state(o, l, bins[0], 9); }));

  // Resolve.
  Stream rv;
  emit_resolve_state(rv.out, 1920, 1080);
  ResolveTarget depth;
  depth.format = ApiFormat::Z24_UNORM_S8_UINT;
  depth.gmem_base = l.depth_base;
  depth.address = 0x1000000;
  depth.pitch = 7680;
  emit_resolve_target(rv.out, depth);
  ResolveTarget color;
  color.format = ApiFormat::B5G6R5_UNORM;
  color.gmem_base = 0;
  color.address = 0x2000020;
  color.pitch = 3840;
  emit_resolve_target(rv.out, color);
  emit_resolve_end(rv.out);
  CHECK(rv.out.ok());
  FakeAdrenoA4xxStream mv = rv.run();
  CHECK(mv.reg(r::kRbStencilrefmask) == 0xffff0000u && mv.reg(r::kRbStencilrefmaskBf) == 0xffff0000u && mv.reg(r::kGrasSuModeControl) == 0);
  CHECK(mv.reg(r::kGrasClVportXoffset0) == 0x44700000u && mv.reg(r::kGrasClVportYscale0) == 0xc4070000u && mv.reg(r::kRbRenderControl) == 0x2a);
  CHECK(mv.reg(r::kPcPrimVtxCntl) == (1u << 25) && mv.reg(r::kGrasAlphaControl) == 2 && mv.reg(r::kGrasScWindowScissorBr) == (1919u | (1079u << 16)));
  CHECK(mv.reg(r::kRbCopyControl) == ((1u << 4) | 0u) && mv.reg(r::kRbCopyDestBase) == 0x2000020 && mv.reg(r::kRbCopyDestPitch) == 120 &&
        mv.reg(r::kRbCopyDestInfo) == ((14u << 2) | (1u << 8) | (0xfu << 14)));
  CHECK(mv.writes_of(r::kRbCopyControl) == 2 && mv.commands_of(0x38).size() == 2 && mv.reg(r::kGrasScControl) == 0x800);
  for (const auto& w : mv.writes())
    if (w.reg == r::kRbCopyControl) {
      CHECK(w.value == ((1u << 4) | 491520u));
      break;
    }
  for (const auto& w : mv.writes())
    if (w.reg == r::kGrasScControl) {
      CHECK(w.value == 0x1808);
      break;
    }
  ResolveTarget bad = color;
  bad.gmem_base = 0x1000;
  CHECK(refused([&](StreamWriter& o) { emit_resolve_target(o, bad); }));
  bad = color;
  bad.pitch = 3848;
  CHECK(refused([&](StreamWriter& o) { emit_resolve_target(o, bad); }));
  bad = color;
  bad.format = ApiFormat::R8_USCALED;
  CHECK(refused([&](StreamWriter& o) { emit_resolve_target(o, bad); }));

  // System memory.
  RenderTarget sys;
  sys.format = ApiFormat::R8G8B8A8_UNORM;
  sys.address = 0x3000000;
  sys.pitch = 7680;
  MrtState linear;
  linear.targets = ArrayView<const RenderTarget>(&sys, 1);
  Stream sm;
  emit_sysmem_setup(sm.out, 1920, 1080, linear);
  FakeAdrenoA4xxStream ms = sm.run();
  CHECK(sm.out.ok() && ms.reg(r::kRbFrameBufferDimension) == (1920u | (1080u << 16)) && ms.reg(r::kRbMrtBase(0)) == 0x3000000 &&
        ms.reg(r::kRbBinOffset) == 0 && ms.reg(r::kGrasScScreenScissorBr) == (1919u | (1079u << 16)) && ms.reg(r::kRbModeControl) == 0x00c00000u &&
        ms.reg(r::kRbRenderControl) == 8);
  CHECK(refused([&](StreamWriter& o) { emit_sysmem_setup(o, 1920, 1080, mrt); }));
  CHECK(refused([&](StreamWriter& o) { emit_sysmem_setup(o, 0x4000, 1080, linear); }));
}

}  // namespace

int main() {
  test_initiator();
  test_draws();
  test_queries();
  test_half_of();
  test_layout_hand();
  test_layout_sweep();
  test_tile_setup();
  test_bin_passes();
  if (g_failed) {
    printf("AdrenoA4xxDrawTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxDrawTest: all passed\n");
  return 0;
}
