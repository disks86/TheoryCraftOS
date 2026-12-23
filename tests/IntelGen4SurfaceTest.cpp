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

// Surface memory and BLT commands of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 9.2, 9.3 and 11.17), with values worked out by
// hand from the document: the tiling rules per use, fence pitches, the 2D mip layout (level 2 beside level 1, later levels under it,
// the slice size, QPitch), arrays, the 3D layout of volumes and of 965/G4X cube maps, Ironlake cube maps as arrays, compressed blocks,
// the limits, pitch and size per tiling, texel offsets in X and Y tiles; XY_COLOR_BLT and XY_SRC_COPY_BLT dword by dword (pitch in
// dwords when tiled, the byte mask for 32 bpp, the alpha fix-up), the refusals (Y tiling, pitches, alignment, pixel sizes), large pixels
// as several units, the 16384 chunks with tile-aligned bases, and a writer that is too small.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Blt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Surface.hpp"

using namespace hardware::intel_gen4;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_tiling_rules() {
  CHECK(check_tiling(SurfaceUse::Depth, Tiling::Linear, 256, 4) == MemStatus::Unsupported);
  CHECK(check_tiling(SurfaceUse::Depth, Tiling::X, 512, 4) == MemStatus::Unsupported);
  CHECK(check_tiling(SurfaceUse::Depth, Tiling::Y, 256, 4) == MemStatus::Ok);
  CHECK(check_tiling(SurfaceUse::Depth, Tiling::Y, 200, 4) == MemStatus::BadArgument);
  CHECK(check_tiling(SurfaceUse::Texture, Tiling::X, 1000, 4) == MemStatus::BadArgument);
  CHECK(check_tiling(SurfaceUse::Texture, Tiling::Linear, 1000, 4) == MemStatus::Ok);
  CHECK(check_tiling(SurfaceUse::ScanOut, Tiling::Y, 4096, 4) == MemStatus::Unsupported);
  CHECK(check_tiling(SurfaceUse::ScanOut, Tiling::X, 4096, 4) == MemStatus::Ok);
  CHECK(check_tiling(SurfaceUse::RenderTarget, Tiling::Y, 4096, 16) == MemStatus::Unsupported);
  CHECK(check_tiling(SurfaceUse::RenderTarget, Tiling::Y, 4096, 8) == MemStatus::Ok);
  CHECK(check_tiling(SurfaceUse::Texture, Tiling::Linear, 0, 4) == MemStatus::BadArgument);
  CHECK(preferred_tiling(SurfaceUse::Depth) == Tiling::Y && preferred_tiling(SurfaceUse::ScanOut) == Tiling::X);
  CHECK(fence_pitch_ok(128) && fence_pitch_ok(128 * 1024) && !fence_pitch_ok(128 * 1024 + 128) && !fence_pitch_ok(100) &&
        !fence_pitch_ok(0));
}

SurfaceDesc d2(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers = 1) {
  SurfaceDesc d;
  d.width = w;
  d.height = h;
  d.levels = levels;
  d.depth = layers;
  return d;
}

void test_2d_layout() {
  SurfaceLayout s;
  CHECK(layout_surface(Group::G45, d2(16, 16, 5, 3), &s) == MemStatus::Ok);
  CHECK(!s.three_d && s.levels == 5 && s.slices == 3);
  const uint32_t w[5] = {16, 8, 4, 4, 4}, h[5] = {16, 8, 4, 2, 2}, x[5] = {0, 0, 8, 8, 8}, y[5] = {0, 16, 16, 20, 22};
  for (int l = 0; l < 5; ++l)
    CHECK(s.level[l].width == w[l] && s.level[l].height == h[l] && s.level[l].x == x[l] && s.level[l].y == y[l]);
  CHECK(s.slice_width == 16 && s.slice_height == 24 && s.qpitch == 46);
  CHECK(s.total_width == 16 && s.total_height == 46 * 2 + 24);
  uint32_t px = 0, py = 0;
  CHECK(slice_position(s, 2, 1, &px, &py) == MemStatus::Ok && px == 8 && py == 62);
  CHECK(slice_position(s, 5, 0, &px, &py) == MemStatus::BadArgument);
  CHECK(slice_position(s, 0, 3, &px, &py) == MemStatus::BadArgument);
  // Non-power-of-two.
  CHECK(layout_surface(Group::I965G, d2(13, 7, 3), &s) == MemStatus::Ok);
  CHECK(s.level[0].width == 16 && s.level[0].height == 8 && s.level[1].width == 8 && s.level[1].height == 4);
  CHECK(s.level[2].width == 4 && s.level[2].height == 2 && s.level[2].x == 8 && s.level[2].y == 8);
  CHECK(s.slice_width == 16 && s.slice_height == 12);
  // Level 1 and 2 wider than level 0.
  CHECK(layout_surface(Group::I965G, d2(4, 4, 3), &s) == MemStatus::Ok);
  CHECK(s.slice_width == 8 && s.slice_height == 6);
  // One level: just the level.
  CHECK(layout_surface(Group::I965G, d2(100, 30, 1), &s) == MemStatus::Ok);
  CHECK(s.slice_width == 100 && s.slice_height == 30 && s.total_height == 30);
  // 1D.
  SurfaceDesc one = d2(64, 1, 7);
  one.kind = SurfaceKind::Surface1D;
  CHECK(layout_surface(Group::Ironlake, one, &s) == MemStatus::Ok && s.level[0].height == 2);
  // Compressed (4 x 4 blocks of 8 bytes).
  SurfaceDesc dxt = d2(16, 16, 3, 2);
  dxt.block_width = dxt.block_height = 4;
  dxt.bytes_per_block = 8;
  CHECK(layout_surface(Group::G45, dxt, &s) == MemStatus::Ok);
  CHECK(s.level[2].width == 4 && s.level[2].height == 4 && s.qpitch == 48);
  uint32_t pitch = 0;
  uint64_t bytes = 0;
  CHECK(surface_size(s, Tiling::Linear, &pitch, &bytes) == MemStatus::Ok);
  CHECK(pitch == 4 * 8 && bytes == uint64_t{32} * ((48 + 24) / 4));
}

void test_3d_and_cube() {
  SurfaceDesc v = d2(8, 8, 4, 4);
  v.kind = SurfaceKind::Surface3D;
  SurfaceLayout s;
  CHECK(layout_surface(Group::G45, v, &s) == MemStatus::Ok);
  CHECK(s.three_d && s.level[0].slices == 4 && s.level[1].slices == 2 && s.level[2].slices == 1);
  CHECK(s.level[1].y == 32 && s.level[2].y == 36 && s.level[3].y == 38 && s.total_height == 40 && s.total_width == 8);
  uint32_t x = 0, y = 0;
  CHECK(slice_position(s, 0, 3, &x, &y) == MemStatus::Ok && x == 0 && y == 24);
  CHECK(slice_position(s, 1, 1, &x, &y) == MemStatus::Ok && x == 4 && y == 32);
  CHECK(slice_position(s, 1, 2, &x, &y) == MemStatus::BadArgument);
  SurfaceDesc c = d2(8, 8, 2);
  c.kind = SurfaceKind::Cube;
  CHECK(layout_surface(Group::GM45, c, &s) == MemStatus::Ok);
  CHECK(s.three_d && s.level[1].y == 48 && s.total_height == 60 && s.total_width == 8);
  CHECK(slice_position(s, 1, 5, &x, &y) == MemStatus::Ok && x == 4 && y == 48 + 8);
  CHECK(layout_surface(Group::Ironlake, c, &s) == MemStatus::Ok);
  CHECK(!s.three_d && s.slices == 6 && s.qpitch == 34 && s.total_height == 34 * 5 + 12);
  CHECK(slice_position(s, 1, 5, &x, &y) == MemStatus::Ok && x == 0 && y == 8 + 34 * 5);
}

void test_limits() {
  SurfaceLayout s;
  CHECK(layout_surface(Group::G45, d2(16, 16, 6), &s) == MemStatus::BadArgument);   // the chain has 5 levels
  CHECK(layout_surface(Group::G45, d2(8192, 8192, 14), &s) == MemStatus::Ok);
  CHECK(layout_surface(Group::G45, d2(8193, 16, 1), &s) == MemStatus::BadArgument);
  CHECK(layout_surface(Group::G45, d2(16, 16, 1, 512), &s) == MemStatus::Ok);
  CHECK(layout_surface(Group::G45, d2(16, 16, 1, 513), &s) == MemStatus::BadArgument);
  CHECK(layout_surface(Group::G45, d2(0, 16, 1), &s) == MemStatus::BadArgument);
  CHECK(layout_surface(Group::G45, d2(16, 16, 0), &s) == MemStatus::BadArgument);
  SurfaceDesc v = d2(2048, 2048, 1, 2049);
  v.kind = SurfaceKind::Surface3D;
  CHECK(layout_surface(Group::G45, v, &s) == MemStatus::BadArgument);
  v.depth = 2048;
  v.width = 2049;
  CHECK(layout_surface(Group::G45, v, &s) == MemStatus::BadArgument);
  SurfaceDesc one = d2(16, 2, 1);
  one.kind = SurfaceKind::Surface1D;
  CHECK(layout_surface(Group::G45, one, &s) == MemStatus::BadArgument);
  SurfaceDesc cube = d2(16, 8, 1);
  cube.kind = SurfaceKind::Cube;
  CHECK(layout_surface(Group::G45, cube, &s) == MemStatus::BadArgument);
  SurfaceDesc odd = d2(16, 16, 1);
  odd.block_width = 3;
  CHECK(layout_surface(Group::G45, odd, &s) == MemStatus::BadArgument);
  odd.block_width = 1;
  odd.bytes_per_block = 17;
  CHECK(layout_surface(Group::G45, odd, &s) == MemStatus::BadArgument);
  // 8192 x 8192, 512 layers of 16 bytes: more than 4 GiB is refused by the size.
  SurfaceDesc huge = d2(8192, 8192, 1, 512);
  huge.bytes_per_block = 16;
  CHECK(layout_surface(Group::G45, huge, &s) == MemStatus::Ok);
  uint32_t pitch = 0;
  uint64_t bytes = 0;
  CHECK(surface_size(s, Tiling::X, &pitch, &bytes) == MemStatus::BadArgument && pitch == 0);
}

void test_sizes_and_offsets() {
  SurfaceLayout s;
  CHECK(layout_surface(Group::G45, d2(16, 16, 5), &s) == MemStatus::Ok);
  uint32_t pitch = 0;
  uint64_t bytes = 0;
  CHECK(surface_size(s, Tiling::X, &pitch, &bytes) == MemStatus::Ok && pitch == 512 && bytes == 512 * 24);
  CHECK(surface_size(s, Tiling::Y, &pitch, &bytes) == MemStatus::Ok && pitch == 128 && bytes == 4096);
  CHECK(surface_size(s, Tiling::Linear, &pitch, &bytes) == MemStatus::Ok && pitch == 64 && bytes == 64 * 24);
  uint64_t offset = 0;
  CHECK(texel_offset(s, Tiling::X, 1024, 130, 9, &offset) == MemStatus::Ok && offset == 12808);
  CHECK(texel_offset(s, Tiling::Y, 256, 5, 33, &offset) == MemStatus::Ok && offset == 8724);
  CHECK(texel_offset(s, Tiling::Linear, 64, 3, 2, &offset) == MemStatus::Ok && offset == 2 * 64 + 12);
  CHECK(texel_offset(s, Tiling::Linear, 64, 16, 0, &offset) == MemStatus::BadArgument);   // past the pitch
  CHECK(texel_offset(s, Tiling::X, 1000, 0, 0, &offset) == MemStatus::BadArgument);
  SurfaceDesc dxt = d2(16, 16, 1);
  dxt.block_width = dxt.block_height = 4;
  dxt.bytes_per_block = 16;
  CHECK(layout_surface(Group::G45, dxt, &s) == MemStatus::Ok);
  CHECK(texel_offset(s, Tiling::Linear, 64, 2, 0, &offset) == MemStatus::BadArgument);   // inside a block
  CHECK(texel_offset(s, Tiling::Linear, 64, 8, 4, &offset) == MemStatus::Ok && offset == 64 + 32);
}

struct Buffer {
  std::vector<uint32_t> words = std::vector<uint32_t>(4096, 0xAAAAAAAAu);
  IntelMemCommandWriter writer() { return IntelMemCommandWriter(ArrayView<uint32_t>(words.data(), words.size())); }
};

bool equal(const IntelMemCommandWriter& w, const std::vector<uint32_t>& want) {
  if (w.count() != want.size()) return false;
  for (size_t i = 0; i < want.size(); ++i)
    if (w.written()[i] != want[i]) {
      printf("  dword %zu: %#x, want %#x\n", i, w.written()[i], want[i]);
      return false;
    }
  return true;
}

void test_blt_fill() {
  for (GenIndex g : {GenIndex::Gen4, GenIndex::G4x, GenIndex::Ironlake}) {
    Buffer b;
    IntelMemCommandWriter w = b.writer();
    BltSurface dst{0x10000, 4096, Tiling::Linear, 4};
    CHECK(blt_fill(g, dst, 10, 20, 100, 50, 0x11223344u, w) == MemStatus::Ok);
    CHECK(equal(w, {0x54300004u, (3u << 24) | (0xF0u << 16) | 4096u, (20u << 16) | 10u, (70u << 16) | 110u, 0x10000u, 0x11223344u}));
    CHECK(blt_fill_dwords(g, dst, 10, 20, 100, 50) == 6);
  }
  Buffer b;
  IntelMemCommandWriter w = b.writer();
  // X tiled 16 bpp: pitch in dwords, tiling bit, no byte mask.
  BltSurface x16{0x20000, 2048, Tiling::X, 2};
  CHECK(blt_fill(GenIndex::G4x, x16, 0, 0, 8, 8, 0xF800u, w) == MemStatus::Ok);
  CHECK(equal(w, {0x54000004u | (1u << 11), (1u << 24) | (0xF0u << 16) | 512u, 0, (8u << 16) | 8u, 0x20000u, 0xF800u}));
  // 8 bpp, colour too wide.
  IntelMemCommandWriter w2 = b.writer();
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x20000, 64, Tiling::Linear, 1}, 0, 0, 1, 1, 0x100u, w2) == MemStatus::BadArgument);
  // The alpha fix-up.
  IntelMemCommandWriter w3 = b.writer();
  CHECK(blt_alpha_fixup(GenIndex::Ironlake, BltSurface{0x30000, 256, Tiling::Linear, 4}, 0, 0, 4, 4, w3) == MemStatus::Ok);
  CHECK(equal(w3, {0x54200004u, (3u << 24) | (0xF0u << 16) | 256u, 0, (4u << 16) | 4u, 0x30000u, 0xFFFFFFFFu}));
  IntelMemCommandWriter w4 = b.writer();
  CHECK(blt_alpha_fixup(GenIndex::Ironlake, BltSurface{0x30000, 256, Tiling::Linear, 2}, 0, 0, 4, 4, w4) == MemStatus::BadArgument);
  // Refusals: nothing written.
  IntelMemCommandWriter w5 = b.writer();
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40000, 512, Tiling::Y, 4}, 0, 0, 4, 4, 0, w5) == MemStatus::Unsupported);
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40000, 4094, Tiling::Linear, 4}, 0, 0, 4, 4, 0, w5) == MemStatus::Unsupported);
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40002, 4096, Tiling::Linear, 4}, 0, 0, 4, 4, 0, w5) == MemStatus::Unsupported);
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40000, 1000, Tiling::X, 4}, 0, 0, 4, 4, 0, w5) == MemStatus::Unsupported);
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40800, 1024, Tiling::X, 4}, 0, 0, 4, 4, 0, w5) == MemStatus::Unsupported);
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40000, 4096, Tiling::Linear, 3}, 0, 0, 4, 4, 0, w5) == MemStatus::Unsupported);
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40000, 4096, Tiling::Linear, 8}, 0, 0, 4, 4, 0, w5) == MemStatus::Unsupported);
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40000, 32768, Tiling::Linear, 4}, 0, 0, 4, 4, 0, w5) == MemStatus::Unsupported);
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40000, 0, Tiling::Linear, 4}, 0, 0, 4, 4, 0, w5) == MemStatus::BadArgument);
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40000, 4096, Tiling::Linear, 4}, 0, 0, 0, 4, 0, w5) == MemStatus::Ok);
  CHECK(w5.count() == 0);
  CHECK(blt_fill_dwords(GenIndex::G4x, BltSurface{0x40000, 512, Tiling::Y, 4}, 0, 0, 4, 4) == 0);
  // Too small a writer: NoSpace, nothing written.
  std::vector<uint32_t> five(5, 0);
  IntelMemCommandWriter small(ArrayView<uint32_t>(five.data(), five.size()));
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0x40000, 4096, Tiling::Linear, 4}, 0, 0, 4, 4, 0, small) == MemStatus::NoSpace);
  CHECK(small.count() == 0);
}

void test_blt_copy() {
  Buffer b;
  IntelMemCommandWriter w = b.writer();
  BltSurface dst{0x100000, 4096, Tiling::X, 4}, src{0x200000, 8192, Tiling::X, 4};
  CHECK(blt_copy(GenIndex::G4x, dst, 5, 6, src, 7, 8, 10, 20, w) == MemStatus::Ok);
  // Re-check with the intra-tile rebasing: y 6 and 8 are inside the first tile row (8 rows), x inside the first tile column.
  CHECK(w.written()[0] == 0x54F08806u);
  CHECK(w.written()[2] == ((6u << 16) | 5u) && w.written()[3] == ((26u << 16) | 15u));
  CHECK(w.written()[4] == 0x100000u);
  CHECK(w.written()[5] == 7u && w.written()[6] == 2048u && w.written()[7] == 0x200000u + 8 * 8192);   // row 8 starts the second tile row
  // 8-byte pixels as two 32-bit units: x doubled.
  IntelMemCommandWriter w2 = b.writer();
  BltSurface d8{0x300000, 4096, Tiling::Linear, 8}, s8{0x400000, 4096, Tiling::Linear, 8};
  CHECK(blt_copy(GenIndex::Gen4, d8, 3, 1, s8, 2, 0, 10, 2, w2) == MemStatus::Ok);
  CHECK(w2.written()[0] == 0x54F00006u && ((w2.written()[1] >> 24) & 3) == 3);
  CHECK(w2.written()[2] == ((1u << 16) | 6u) && w2.written()[3] == ((3u << 16) | 26u));
  CHECK(w2.written()[4] == 0x300000u && w2.written()[5] == 4u && w2.written()[7] == 0x400000u);
  // 6-byte pixels: three 16-bit units, no byte mask.
  IntelMemCommandWriter w3 = b.writer();
  BltSurface d6{0x300000, 600, Tiling::Linear, 6}, s6{0x400004, 600, Tiling::Linear, 6};
  CHECK(blt_copy(GenIndex::G4x, d6, 1, 0, s6, 0, 0, 4, 1, w3) == MemStatus::Unsupported);   // 0x400004 is not a multiple of 6
  BltSurface s6b{0x400002, 600, Tiling::Linear, 6};
  CHECK(blt_copy(GenIndex::G4x, d6, 1, 0, s6b, 0, 0, 4, 1, w3) == MemStatus::Ok);
  CHECK(w3.written()[0] == 0x54C00006u && ((w3.written()[1] >> 24) & 3) == 1);
  CHECK(w3.written()[2] == 3u && w3.written()[3] == ((1u << 16) | 15u));
  // Mixed pixel sizes and Y sources are refused.
  IntelMemCommandWriter w4 = b.writer();
  CHECK(blt_copy(GenIndex::G4x, d8, 0, 0, dst, 0, 0, 1, 1, w4) == MemStatus::BadArgument);
  CHECK(blt_copy(GenIndex::G4x, dst, 0, 0, BltSurface{0x200000, 512, Tiling::Y, 4}, 0, 0, 1, 1, w4) == MemStatus::Unsupported);
  CHECK(w4.count() == 0);
  CHECK(blt_copy_dwords(GenIndex::G4x, dst, src, 10, 20) == 8);
}

void test_blt_chunks() {
  Buffer b;
  // 1 bpp linear, 20000 x 20000: four chunks; the second column's base moved by 16384 bytes, the second row's by 16384 rows.
  IntelMemCommandWriter w = b.writer();
  BltSurface dst{0x1000000, 32000, Tiling::Linear, 1};
  CHECK(blt_fill_dwords(GenIndex::G4x, dst, 0, 0, 20000, 20000) == 24);
  CHECK(blt_fill(GenIndex::G4x, dst, 0, 0, 20000, 20000, 0x5A, w) == MemStatus::Ok);
  CHECK(w.count() == 24);
  const auto c = w.written();
  CHECK(c[2] == 0 && c[3] == ((16384u << 16) | 16384u) && c[4] == 0x1000000u);
  CHECK(c[8] == 0 && c[9] == ((16384u << 16) | 3616u) && c[10] == 0x1000000u + 16384u);
  CHECK(c[14] == 0 && c[15] == ((3616u << 16) | 16384u) && c[16] == 0x1000000u + 16384u * 32000u);
  CHECK(c[22] == 0x1000000u + 16384u * 32000u + 16384u);
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t x2 = c[i * 6 + 3] & 0xFFFF, y2 = c[i * 6 + 3] >> 16;
    CHECK(x2 < kBltCoordinateLimit && y2 < kBltCoordinateLimit);
  }
  // X tiled, 4 bpp, pitch 65536: a chunk origin far down and right is addressed from its tile.
  IntelMemCommandWriter w2 = b.writer();
  BltSurface big{0x0, 65536, Tiling::X, 4};
  CHECK(blt_fill(GenIndex::Ironlake, big, 100, 17000, 16500, 10, 0x1, w2) == MemStatus::Ok);
  CHECK(w2.count() == 12);
  const auto d = w2.written();
  CHECK(d[2] == 100u && d[3] == ((10u << 16) | 16484u) && d[4] == 2125u * 8u * 65536u);
  CHECK(d[8] == 100u && d[9] == ((10u << 16) | 216u) && d[10] == 2125u * 8u * 65536u + 128u * 4096u);
  // An origin whose tile lies beyond 4 GiB is refused before anything is written.
  IntelMemCommandWriter w3 = b.writer();
  CHECK(blt_fill(GenIndex::G4x, BltSurface{0xFFFF0000u, 65536, Tiling::X, 4}, 0, 8, 4, 4, 0, w3) == MemStatus::BadArgument);
  CHECK(w3.count() == 0);
}

}  // namespace

int main() {
  test_tiling_rules();
  test_2d_layout();
  test_3d_and_cube();
  test_limits();
  test_sizes_and_offsets();
  test_blt_fill();
  test_blt_copy();
  test_blt_chunks();
  if (g_failed) {
    printf("IntelGen4SurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4SurfaceTest: all passed\n");
  return 0;
}
