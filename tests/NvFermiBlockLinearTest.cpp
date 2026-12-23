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

// The block-linear layout of NVC0Fermi.md section 9.4 (NvFermiBlockLinear): tile-mode words (with every single-bit flip), Mesa's block
// choice, level and layer sizes worked out by hand for a 256x256 RGBA8 mip chain and a 32^3 volume, texel offsets, the colour GOB table,
// and linear <-> tiled copies in both GOB arrangements, with the failure paths.
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiBlockLinear.hpp"

using namespace hardware::nv_fermi;

namespace {

void tile_modes() {
  CHECK(nvf_tile_mode_word(NvFermiTileMode{4, 0}) == 0x40);
  CHECK(nvf_tile_mode_word(NvFermiTileMode{2, 5}) == 0x520);
  NvFermiTileMode m;
  CHECK(nvf_tile_mode_decode(0x520, &m) && m.log2_height == 2 && m.log2_depth == 5);
  CHECK(!nvf_tile_mode_decode(0x001, &m));    // width is always 0 on Fermi
  CHECK(!nvf_tile_mode_decode(0x060, &m));    // height above 5
  CHECK(!nvf_tile_mode_decode(0x600, &m));    // depth above 5
  CHECK(!nvf_tile_mode_decode(0x1000, &m));
  // Every single-bit flip of a valid word either is refused or decodes to exactly the fields of the flipped word.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const uint32_t word = 0x0340u ^ (1u << bit);
    NvFermiTileMode d;
    if (nvf_tile_mode_decode(word, &d)) CHECK(nvf_tile_mode_word(d) == word);
  }

  const uint32_t rows[][2] = {{1, 0}, {8, 0}, {9, 1}, {16, 1}, {17, 2}, {32, 2}, {33, 3}, {64, 3}, {65, 4}, {4096, 4}};
  for (const auto& r : rows) CHECK(nvf_choose_tile_mode(r[0], 1, false).log2_height == r[1] && nvf_choose_tile_mode(r[0], 9, false).log2_depth == 0);
  CHECK(nvf_choose_tile_mode(100, 1, true).log2_height == 2);
  CHECK(nvf_choose_tile_mode(12, 17, true).log2_depth == 5);    // height 1: 5 allowed
  CHECK(nvf_choose_tile_mode(100, 17, true).log2_depth == 4);   // height 2: not
  const uint32_t depths[][2] = {{1, 0}, {2, 1}, {3, 2}, {4, 2}, {5, 3}, {8, 3}, {9, 4}, {16, 4}};
  for (const auto& d : depths) CHECK(nvf_choose_tile_mode(1, d[0], true).log2_depth == d[1]);
}

void layouts() {
  NvFermiBlSurface s;
  CHECK(nvf_bl_layout(256, 256, 1, 4, 9, 3, false, &s) == NvFermiStatus::Ok);
  const uint32_t pitch[9] = {1024, 512, 256, 128, 64, 64, 64, 64, 64};
  const uint64_t size[9] = {262144, 65536, 16384, 4096, 1024, 512, 512, 512, 512};
  const uint8_t height[9] = {4, 4, 3, 2, 1, 0, 0, 0, 0};
  uint64_t offset = 0;
  for (uint32_t i = 0; i < 9; ++i) {
    CHECK(s.level[i].pitch == pitch[i] && s.level[i].size == size[i] && s.level[i].tile.log2_height == height[i]);
    CHECK(s.level[i].offset == offset && s.level[i].depth == 1);
    offset += size[i];
  }
  CHECK(offset == 351232);
  CHECK(s.layer_stride == 352256 && s.size == 3 * 352256ull);

  const NvFermiBlLevel& l0 = s.level[0];
  CHECK(nvf_bl_offset(l0, 5, 3, 0) == 197);
  CHECK(nvf_bl_offset(l0, 0, 8, 0) == 512);
  CHECK(nvf_bl_offset(l0, 64, 0, 0) == 8192);
  CHECK(nvf_bl_offset(l0, 0, 128, 0) == 16 * 8192);
  CHECK(nvf_bl_offset(l0, 1023, 255, 0) == 262143);

  NvFermiBlSurface v;
  CHECK(nvf_bl_layout(32, 32, 32, 4, 1, 1, true, &v) == NvFermiStatus::Ok);
  CHECK(v.level[0].tile.log2_height == 2 && v.level[0].tile.log2_depth == 4 && v.level[0].size == 131072);
  CHECK(nvf_bl_offset(v.level[0], 0, 0, 1) == 2048);         // GOB 4 of the block: depth after the four rows of GOBs
  CHECK(nvf_bl_offset(v.level[0], 0, 0, 16) == 65536);       // the second block in depth (2 blocks across)
  CHECK(nvf_bl_offset(v.level[0], 64, 0, 0) == 32768);
  // A 3D chain shrinks in depth too.
  CHECK(nvf_bl_layout(32, 32, 32, 4, 6, 1, true, &v) == NvFermiStatus::Ok);
  CHECK(v.level[5].width == 1 && v.level[5].depth == 1 && v.level[3].depth == 4 && v.level[3].tile.log2_depth == 2);

  // Failures.
  CHECK(nvf_bl_layout(0, 1, 1, 4, 1, 1, false, &s) == NvFermiStatus::BadArgument);
  CHECK(nvf_bl_layout(16385, 1, 1, 4, 1, 1, false, &s) == NvFermiStatus::BadArgument);
  CHECK(nvf_bl_layout(16, 16, 1, 0, 1, 1, false, &s) == NvFermiStatus::BadArgument);
  CHECK(nvf_bl_layout(16, 16, 1, 17, 1, 1, false, &s) == NvFermiStatus::BadArgument);
  CHECK(nvf_bl_layout(256, 256, 1, 4, 10, 1, false, &s) == NvFermiStatus::BadArgument);   // 9 levels at most
  CHECK(nvf_bl_layout(16, 16, 2, 4, 1, 1, false, &s) == NvFermiStatus::BadArgument);      // depth on a 2D surface
  CHECK(nvf_bl_layout(16, 16, 2, 4, 1, 2, true, &s) == NvFermiStatus::BadArgument);       // layers on a 3D surface
  CHECK(nvf_bl_layout(16, 16, 1, 4, 1, 0, false, &s) == NvFermiStatus::BadArgument);
  CHECK(nvf_bl_layout(16, 16, 2049, 4, 1, 1, true, &s) == NvFermiStatus::BadArgument);
  CHECK(nvf_bl_layout(16384, 16384, 1, 16, 15, 2048, false, &s) == NvFermiStatus::Ok);    // the largest fits in 64 bits
  CHECK(s.size / 2048 == s.layer_stride);
}

void color_gob() {
  CHECK(nvf_gob_color_offset(0, 2) == 0x000 && nvf_gob_color_offset(0, 3) == 0x010 && nvf_gob_color_offset(0, 0) == 0x020);
  CHECK(nvf_gob_color_offset(0, 1) == 0x030 && nvf_gob_color_offset(16, 0) == 0x040 && nvf_gob_color_offset(31, 7) == 0x0bf);
  CHECK(nvf_gob_color_offset(0, 6) == 0x0c0 && nvf_gob_color_offset(0, 7) == 0x0d0 && nvf_gob_color_offset(0, 4) == 0x0e0);
  CHECK(nvf_gob_color_offset(15, 5) == 0x0ff && nvf_gob_color_offset(32, 2) == 0x100 && nvf_gob_color_offset(63, 7) == 0x1bf);
  bool seen[512] = {};
  for (uint32_t y = 0; y < 8; ++y) {
    for (uint32_t x = 0; x < 64; ++x) {
      const uint32_t o = nvf_gob_color_offset(x, y);
      CHECK(o < 512);
      if (o < 512) {
        CHECK(!seen[o]);
        seen[o] = true;
      }
    }
  }
}

void copies() {
  NvFermiBlSurface s;
  CHECK(nvf_bl_layout(100, 37, 1, 4, 4, 2, false, &s) == NvFermiStatus::Ok);
  std::vector<uint8_t> tiled(s.size, 0xee);
  for (NvFermiGobLayout layout : {NvFermiGobLayout::Plain, NvFermiGobLayout::Color}) {
    for (uint8_t level = 0; level < s.levels; ++level) {
      const NvFermiBlLevel& l = s.level[level];
      const uint32_t row = l.width * 4;
      const uint32_t lpitch = row + 12;
      std::vector<uint8_t> src(uint64_t{lpitch} * l.height);
      for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<uint8_t>(i * 7 + level * 31 + 1);
      CHECK(nvf_bl_store(s, level, 1, 0, layout, ConstByteView(src.data(), src.size()), lpitch, ByteView(tiled.data(), tiled.size())) ==
            NvFermiStatus::Ok);
      std::vector<uint8_t> back(src.size(), 0);
      CHECK(nvf_bl_load(s, level, 1, 0, layout, ConstByteView(tiled.data(), tiled.size()), ByteView(back.data(), back.size()), lpitch) ==
            NvFermiStatus::Ok);
      for (uint32_t y = 0; y < l.height; ++y) {
        for (uint32_t x = 0; x < row; ++x) CHECK(back[uint64_t{y} * lpitch + x] == src[uint64_t{y} * lpitch + x]);
      }
      if (layout == NvFermiGobLayout::Plain) {
        // A byte lands where nvf_bl_offset says, in layer 1.
        const uint32_t x = row - 1;
        const uint32_t y = l.height - 1;
        CHECK(tiled[s.layer_stride + l.offset + nvf_bl_offset(l, x, y, 0)] == src[uint64_t{y} * lpitch + x]);
      } else if (level == 0) {
        // Row 0 bytes 0-15 sit at GOB offset 0x20 in the colour arrangement.
        CHECK(tiled[s.layer_stride + l.offset + 0x20] == src[0] && tiled[s.layer_stride + l.offset + 0x40] == src[16]);
      }
    }
  }
  // Layer 0 was never written.
  CHECK(tiled[0] == 0xee && tiled[s.layer_stride - 1] == 0xee);

  // Failures: nothing is touched.
  std::vector<uint8_t> small(16);
  std::vector<uint8_t> linear(400 * 37);
  const ConstByteView lin(linear.data(), linear.size());
  const ByteView tv(tiled.data(), tiled.size());
  CHECK(nvf_bl_store(s, 4, 0, 0, NvFermiGobLayout::Plain, lin, 400, tv) == NvFermiStatus::BadArgument);    // level
  CHECK(nvf_bl_store(s, 0, 2, 0, NvFermiGobLayout::Plain, lin, 400, tv) == NvFermiStatus::BadArgument);    // layer
  CHECK(nvf_bl_store(s, 0, 0, 1, NvFermiGobLayout::Plain, lin, 400, tv) == NvFermiStatus::BadArgument);    // slice
  CHECK(nvf_bl_store(s, 0, 0, 0, NvFermiGobLayout::Plain, lin, 399, tv) == NvFermiStatus::BadArgument);    // pitch below a row
  CHECK(nvf_bl_store(s, 0, 0, 0, NvFermiGobLayout::Plain, lin.first(400 * 36 + 399), 400, tv) == NvFermiStatus::BadArgument);
  CHECK(nvf_bl_store(s, 0, 0, 0, NvFermiGobLayout::Plain, lin, 400, tv.first(s.size - 1)) == NvFermiStatus::BadArgument);
  CHECK(nvf_bl_load(s, 0, 0, 0, NvFermiGobLayout::Color, ConstByteView(small.data(), small.size()), ByteView(linear.data(), linear.size()),
                    400) == NvFermiStatus::BadArgument);
  CHECK(tiled[0] == 0xee);
  CHECK(nvf_bl_store(s, 0, 0, 0, NvFermiGobLayout::Plain, lin.first(400 * 36 + 400), 400, tv) == NvFermiStatus::Ok);   // exact fit
}

}  // namespace

int main() {
  tile_modes();
  layouts();
  color_gob();
  copies();
  return nvfermitest::report("NvFermiBlockLinearTest");
}
