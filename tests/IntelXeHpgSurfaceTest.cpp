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

// Host test of docs/Hardware/Intel/XeHPG.md section 11.6 (IntelXeHpgSurface.cpp, IntelXeHpgSurfaceTables.hpp):
//  - the Tile4 and the 13 Tile64 swizzles against a reference that reads the bit strings of 11.6 (copied into this test from the
//    document, independently of the generator), over every coordinate of every tile, and that each is a bijection onto the tile;
//  - the tile shapes, addresses of whole surfaces (worked out by hand), the mip-tail slot offsets and start levels, the surface-state
//    encodings, the aux rules, the buffer alignments and the copy-engine rule;
//  - every refusal (sizes the tables do not have, coordinates outside the tile, overflowing addresses, samples outside the tile).
#include <stdio.h>
#include <string.h>
#include <vector>

#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgSurface.hpp"

using namespace hardware::intel_xehpg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The layout strings of 11.6, highest bit first.
uint32_t reference(const char* layout, uint32_t u, uint32_t v, uint32_t s, uint32_t r) {
  std::vector<std::pair<char, int>> bits;
  const char* p = layout;
  while (*p) {
    while (*p == ' ') ++p;
    if (!*p) break;
    const char c = *p++;
    int n = 0;
    while (*p >= '0' && *p <= '9') n = n * 10 + (*p++ - '0');
    bits.push_back({c, n});
  }
  uint32_t out = 0;
  const uint32_t count = static_cast<uint32_t>(bits.size());
  for (uint32_t i = 0; i < count; ++i) {
    const auto& b = bits[count - 1 - i];
    const uint32_t value = b.first == 'u' ? u : b.first == 'v' ? v : b.first == 's' ? s : r;
    out |= ((value >> b.second) & 1u) << i;
  }
  return out;
}

struct Row {
  uint32_t dims, bpp, samples;
  const char* layout;
  uint32_t width_bytes, height, depth, samples_in_tile;
};
const Row kRows[] = {
    {2, 128, 1, "v5 u9 u8 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0", 1024, 64, 1, 1},
    {2, 64, 1, "v5 u9 u8 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0", 1024, 64, 1, 1},
    {2, 32, 1, "v6 v5 u8 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0", 512, 128, 1, 1},
    {2, 16, 1, "v6 v5 u8 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0", 512, 128, 1, 1},
    {2, 8, 1, "v7 v6 v5 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0", 256, 256, 1, 1},
    {2, 128, 2, "v5 u8 u7 u6 v4 v3 u5 v2 s0 u4 v1 v0 u3 u2 u1 u0", 512, 64, 1, 2},
    {2, 32, 2, "v6 v5 u7 u6 v4 v3 u5 v2 s0 u4 v1 v0 u3 u2 u1 u0", 256, 128, 1, 2},
    {2, 8, 2, "v7 v6 v5 u6 v4 v3 u5 v2 s0 u4 v1 v0 u3 u2 u1 u0", 128, 256, 1, 2},
    {2, 64, 4, "v4 u8 u7 u6 v3 v2 u5 s1 s0 u4 v1 v0 u3 u2 u1 u0", 512, 32, 1, 4},
    {2, 16, 8, "v5 v4 u7 u6 v3 v2 u5 s1 s0 u4 v1 v0 u3 u2 u1 u0", 256, 64, 1, 4},
    {2, 8, 16, "v6 v5 v4 u6 v3 v2 u5 s1 s0 u4 v1 v0 u3 u2 u1 u0", 128, 128, 1, 4},
    {3, 128, 1, "r3 r2 v3 u7 u6 u5 r1 v2 r0 u4 v1 v0 u3 u2 u1 u0", 256, 16, 16, 1},
    {3, 64, 1, "r3 r2 v3 u7 u6 u5 r1 v2 r0 u4 v1 v0 u3 u2 u1 u0", 256, 16, 16, 1},
    {3, 32, 1, "r3 r2 v4 u6 v3 u5 r1 v2 r0 u4 v1 v0 u3 u2 u1 u0", 128, 32, 16, 1},
    {3, 16, 1, "r4 r3 r2 v4 v3 u5 r1 v2 r0 u4 v1 v0 u3 u2 u1 u0", 64, 32, 32, 1},
    {3, 8, 1, "r4 r3 r2 u5 v4 v3 r1 v2 r0 u4 v1 v0 u3 u2 u1 u0", 64, 32, 32, 1},
};

void test_tile4() {
  const char* layout = "v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0";
  std::vector<uint8_t> seen(4096, 0);
  bool all = true;
  for (uint32_t v = 0; v < 32; ++v) {
    for (uint32_t u = 0; u < 128; ++u) {
      const uint32_t o = tile4_offset(u, v);
      all &= o == reference(layout, u, v, 0, 0) && o < 4096 && seen[o] == 0;
      if (o < 4096) seen[o] = 1;
    }
  }
  CHECK(all);
  CHECK(tile4_offset(0x7F, 0x1F) == 0xFFF && tile4_offset(0x10, 0) == 0x40 && tile4_offset(0, 4) == 0x100 && tile4_offset(0x40, 0) == 0x200);
  uint64_t offset = 0;
  CHECK(tile4_address(130, 33, 512, &offset) && offset == 5u * 4096u + (2u | 0x10u));
  CHECK(tile4_address(0, 0, 128, &offset) && offset == 0);
  CHECK(!tile4_address(0, 0, 100, &offset) && !tile4_address(0, 0, 0, &offset) && !tile4_address(512, 0, 512, &offset));
  CHECK(!tile4_address(0, uint64_t{1} << 62, 1u << 20, &offset));   // overflow
  CHECK(!tile4_address(0, (uint64_t{1} << 48) / 4096 * 32, 128, &offset));   // above 2^48
}

void test_tile64() {
  for (const Row& row : kRows) {
    Tile64Shape shape;
    CHECK(tile64_shape(row.dims, row.bpp, row.samples, false, &shape));
    CHECK(shape.width_bytes == row.width_bytes && shape.height == row.height && shape.depth == row.depth &&
          shape.samples_in_tile == row.samples_in_tile && shape.width_elements == row.width_bytes / (row.bpp / 8));
    std::vector<uint8_t> seen(65536, 0);
    bool all = true;
    uint32_t hits = 0;
    for (uint32_t r = 0; r < shape.depth; ++r)
      for (uint32_t s = 0; s < shape.samples_in_tile; ++s)
        for (uint32_t v = 0; v < shape.height; ++v)
          for (uint32_t u = 0; u < shape.width_bytes; ++u) {
            uint32_t o = 0;
            const bool ok = tile64_offset(shape, u, v, s, r, &o);
            all &= ok && o == reference(row.layout, u, v, s, r) && seen[o] == 0;
            if (ok && o < 65536) seen[o] = 1;
            ++hits;
          }
    CHECK(all && hits == 65536);
    uint32_t o = 0;
    CHECK(!tile64_offset(shape, shape.width_bytes, 0, 0, 0, &o) && !tile64_offset(shape, 0, shape.height, 0, 0, &o));
    CHECK(!tile64_offset(shape, 0, 0, shape.samples_in_tile, 0, &o) && !tile64_offset(shape, 0, 0, 0, shape.depth, &o));
  }
  Tile64Shape shape;
  // A multisampled depth surface takes the single-sampled layout.
  CHECK(tile64_shape(2, 32, 4, true, &shape) && shape.samples_in_tile == 1 && shape.height == 128);
  // Refused: 1D, 24 bpp, 3 samples, 32 samples, a multisampled 3D surface.
  CHECK(!tile64_shape(1, 32, 1, false, &shape) && !tile64_shape(2, 24, 1, false, &shape) && !tile64_shape(2, 32, 3, false, &shape));
  CHECK(!tile64_shape(2, 32, 32, false, &shape) && !tile64_shape(3, 32, 2, false, &shape) && !tile64_shape(2, 256, 1, false, &shape));
  uint32_t o = 0;
  CHECK(!tile64_offset(Tile64Shape{}, 0, 0, 0, 0, &o));

  // A 2D 32 bpp surface two tiles wide: element (130, 129) is in tile row 1, column 1 (tile 3), at byte 8 of row 1 inside it.
  CHECK(tile64_shape(2, 32, 1, false, &shape));
  uint64_t offset = 0;
  CHECK(tile64_address(shape, 1024, 256, 130, 129, 0, 0, &offset));
  CHECK(offset == 3u * 65536u + reference(kRows[2].layout, 8, 1, 0, 0));
  CHECK(!tile64_address(shape, 1000, 256, 0, 0, 0, 0, &offset));   // pitch not a tile multiple
  CHECK(!tile64_address(shape, 1024, 256, 0, 256, 0, 0, &offset));  // y past the surface
  CHECK(!tile64_address(shape, 1024, 256, 0, 0, 1, 0, &offset));    // z on a 2D surface
  CHECK(!tile64_address(shape, 1024, 256, 256, 0, 0, 0, &offset));  // x past the pitch
  CHECK(!tile64_address(shape, 1024, 0, 0, 0, 0, 0, &offset));
  // 3D 32 bpp: tiles of 32 x 32 x 16; two wide, two rows per slab: (33, 40, 17) is slab 1, row 1, column 1, tile 7.
  CHECK(tile64_shape(3, 32, 1, false, &shape));
  CHECK(tile64_address(shape, 256, 64, 33, 40, 17, 0, &offset) && offset == 7u * 65536u + reference(kRows[13].layout, 4, 8, 0, 1));
  // 8x MSAA: samples 4 to 7 lie in further tiles 11.6 does not place.
  CHECK(tile64_shape(2, 32, 8, false, &shape) && shape.samples_in_tile == 4);
  CHECK(tile64_address(shape, 256, 64, 0, 0, 0, 3, &offset));
  CHECK(!tile64_address(shape, 256, 64, 0, 0, 0, 4, &offset));
  CHECK(!tile64_address(Tile64Shape{}, 256, 64, 0, 0, 0, 0, &offset));
}

void test_mip_tail() {
  surface_tables::MipTailOffset m;
  CHECK(mip_tail_slot_offset(2, 32, 5, &m) && m.x == 8 && m.y == 16 && m.z == 0);
  CHECK(mip_tail_slot_offset(2, 128, 14, &m) && m.x == 3 && m.y == 0);
  CHECK(mip_tail_slot_offset(2, 8, 13, &m) && m.x == 0 && m.y == 8);
  CHECK(mip_tail_slot_offset(2, 16, 0, &m) && m.x == 128 && m.y == 0);
  CHECK(mip_tail_slot_offset(3, 16, 5, &m) && m.x == 0 && m.y == 4 && m.z == 8);
  CHECK(mip_tail_slot_offset(3, 128, 8, &m) && m.x == 3 && m.y == 0 && m.z == 0);
  CHECK(mip_tail_slot_offset(3, 8, 0, &m) && m.x == 32 && m.y == 0 && m.z == 0);
  CHECK(!mip_tail_slot_offset(2, 32, 15, &m) && !mip_tail_slot_offset(1, 32, 0, &m) && !mip_tail_slot_offset(2, 12, 0, &m));
  // Every slot lies inside the tile.
  const uint32_t sizes[] = {8, 16, 32, 64, 128};
  for (uint32_t dims = 2; dims <= 3; ++dims)
    for (uint32_t bpp : sizes) {
      Tile64Shape shape;
      CHECK(tile64_shape(dims, bpp, 1, false, &shape));
      for (uint32_t slot = 0; slot < kMipTailSlots; ++slot) {
        CHECK(mip_tail_slot_offset(dims, bpp, slot, &m));
        CHECK(m.x < shape.width_elements && m.y < shape.height && m.z < shape.depth);
      }
    }

  uint32_t lod = 99;
  MipTailRequest r;
  r.bpp = 32;
  r.width = r.height = 256;
  r.levels = 9;
  // Tile 128 x 128, slot 0 at (64, 0): the area is 64 x 128; level 2 (64 x 64) is the first that fits.
  CHECK(mip_tail_start_lod(r, &lod) && lod == 2);
  r.compressible = true;
  CHECK(mip_tail_start_lod(r, &lod) && lod == 2);
  r.compressible = false;
  r.levels = 2;   // 256 and 128: neither fits, no tail
  CHECK(mip_tail_start_lod(r, &lod) && lod == 2);
  r.levels = 1;
  r.width = 64;
  r.height = 128;
  CHECK(mip_tail_start_lod(r, &lod) && lod == 0);   // the whole surface in the tail
  // A tall 8 bpp surface, 15 levels: area 128 x 256, level 6 (256 rows) fits.
  r.bpp = 8;
  r.width = 1;
  r.height = 16384;
  r.levels = 15;
  CHECK(mip_tail_start_lod(r, &lod) && lod == 6);
  r.compressible = true;   // limit 11: start at least 4
  CHECK(mip_tail_start_lod(r, &lod) && lod == 6);
  // 3D 32 bpp 64 x 64 x 64: tile 32 x 32 x 16, slot 0 at (16, 0, 0): area 16 x 32 x 16, level 2 fits.
  MipTailRequest t;
  t.dimensions = 3;
  t.bpp = 32;
  t.width = t.height = t.depth = 64;
  t.levels = 7;
  CHECK(mip_tail_start_lod(t, &lod) && lod == 2);
  t.depth = 256;   // the depth decides: level 4 (16 slices)
  t.levels = 9;
  CHECK(mip_tail_start_lod(t, &lod) && lod == 4);
  // No tail: 1D, multisampled, YUV, software de-tiling, shared compressed.
  MipTailRequest n = MipTailRequest{};
  n.width = n.height = 64;
  n.levels = 7;
  MipTailRequest c = n;
  c.dimensions = 1;
  CHECK(mip_tail_start_lod(c, &lod) && lod == kNoMipTail);
  c = n;
  c.samples = 4;
  c.levels = 1;
  CHECK(mip_tail_start_lod(c, &lod) && lod == kNoMipTail);
  c = n;
  c.planar_or_yuv = true;
  CHECK(mip_tail_start_lod(c, &lod) && lod == kNoMipTail);
  c = n;
  c.software_detile = true;
  CHECK(mip_tail_start_lod(c, &lod) && lod == kNoMipTail);
  c = n;
  c.shared_compressed = true;
  CHECK(mip_tail_start_lod(c, &lod) && lod == kNoMipTail);
  // Refused.
  c = n;
  c.bpp = 24;
  CHECK(!mip_tail_start_lod(c, &lod));
  c = n;
  c.levels = 0;
  CHECK(!mip_tail_start_lod(c, &lod));
  c = n;
  c.levels = 16;
  CHECK(!mip_tail_start_lod(c, &lod));
  c = n;
  c.levels = 8;   // 64 has 7 levels
  CHECK(!mip_tail_start_lod(c, &lod));
  c = n;
  c.width = 0;
  CHECK(!mip_tail_start_lod(c, &lod));
  c = n;
  c.dimensions = 4;
  CHECK(!mip_tail_start_lod(c, &lod));
  c = n;
  c.samples = 3;
  CHECK(!mip_tail_start_lod(c, &lod));
}

void test_surface_state() {
  uint32_t code = 0;
  CHECK(surface_halign_code(16, &code) && code == 0 && surface_halign_code(128, &code) && code == 3);
  CHECK(surface_halign_code(64, &code) && code == 2 && !surface_halign_code(4, &code) && !surface_halign_code(8, &code));
  CHECK(surface_valign_code(4, &code) && code == 1 && surface_valign_code(16, &code) && code == 3 && !surface_valign_code(2, &code));
  CHECK(scratch_surface_pitch(64, &code) && code == 63 && scratch_surface_pitch(256 * 1024, &code) && code == 256 * 1024 - 1);
  CHECK(!scratch_surface_pitch(0, &code) && !scratch_surface_pitch(100, &code) && !scratch_surface_pitch(256 * 1024 + 64, &code));
  CHECK(static_cast<uint32_t>(TileMode::Tile4) == 3 && static_cast<uint32_t>(TileMode::Tile64) == 1);

  CHECK(!aux_usage_allowed(AuxUsage::CcsD, false) && !aux_usage_allowed(AuxUsage::Hiz, false));
  CHECK(aux_usage_allowed(AuxUsage::HizCcs, false) && !aux_usage_allowed(AuxUsage::HizCcs, true) && aux_usage_allowed(AuxUsage::HizCcsWt, true));
  CHECK(aux_usage_allowed(AuxUsage::CcsE, false) && aux_usage_allowed(AuxUsage::McsCcs, false) && aux_usage_allowed(AuxUsage::DepthZcs, true));
  CHECK(aux_needs_surface_address(AuxUsage::Mcs) && aux_needs_surface_address(AuxUsage::HizCcsWt));
  CHECK(!aux_needs_surface_address(AuxUsage::CcsE) && !aux_needs_surface_address(AuxUsage::StencilCcs) && !aux_needs_surface_address(AuxUsage::None));

  XeHpgIdentity dg2;
  CHECK(identify(0x56A0, 8, nullptr, &dg2) == XeHpgStatus::Ok);
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl(70, 4);
  XeHpgIdentity mtl;
  CHECK(identify(0x7D55, 0, &bar0.regs, &mtl) == XeHpgStatus::Ok);
  BufferPlacement p;
  CHECK(buffer_alignment(dg2, p) == 4096);
  p.local_memory = true;
  CHECK(buffer_alignment(dg2, p) == 65536);
  p = BufferPlacement{};
  p.tile64 = true;
  CHECK(buffer_alignment(mtl, p) == 65536);
  p = BufferPlacement{};
  p.image_shared_by_engines = true;
  CHECK(buffer_alignment(mtl, p) == 65536);
  p = BufferPlacement{};
  p.compressed = true;
  CHECK(buffer_alignment(mtl, p) == 1024 * 1024 && buffer_alignment(dg2, p) == 4096);   // flat CCS needs no 1 MiB
  p.local_memory = true;
  CHECK(buffer_alignment(dg2, p) == 65536);

  CHECK(copy_engine_may_copy(SurfaceKind::Color, true) && copy_engine_may_copy(SurfaceKind::Depth, false));
  CHECK(!copy_engine_may_copy(SurfaceKind::Depth, true) && !copy_engine_may_copy(SurfaceKind::Stencil, true) &&
        !copy_engine_may_copy(SurfaceKind::Hiz, true));
}

}  // namespace

int main() {
  test_tile4();
  test_tile64();
  test_mip_tail();
  test_surface_state();
  if (g_failed) {
    printf("IntelXeHpgSurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgSurfaceTest: all passed\n");
  return 0;
}
