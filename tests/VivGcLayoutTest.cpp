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

// The image layouts of GCSeries.md section 11 (VivGcLayout.hpp): padding per tiling and core, the texel address formulas checked against
// the document's own examples (the etna_viv tile numbering, the 0x1C00 resolve stride) and for being a bijection on whole tiles and
// super-tiles, the split alternation, the mip chain (64-byte aligned levels, layers, emulated 128-bit planes, MSAA), every refusal including
// the 4 GiB limit, the tiling choice, TEXTURE_HALIGN codes, and the modifiers (encoding, decoding with every single-bit flip, selection).
#include <stdint.h>
#include <stdio.h>
#include <set>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcLayout.hpp"

using namespace hardware;
using namespace hardware::viv_gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

LayoutCaps rs_core() { return LayoutCaps{}; }   // a pre-BLT core: RS, no TEXTURE_HALIGN, one pipe
LayoutCaps blt_core() {
  LayoutCaps c;
  c.blt = true;
  c.texture_halign = true;
  c.super_tiled = true;
  c.supertiled_texture = true;
  c.fast_clear = true;
  return c;
}
LayoutCaps two_pipe_core(bool single_buffer) {
  LayoutCaps c;
  c.pixel_pipes = 2;
  c.super_tiled = true;
  c.single_buffer = single_buffer;
  c.fast_clear = true;
  return c;
}

void test_padding() {
  // Linear: x 16 with RS alignment (RS core, rendered), else 4; y 4 without BLT, 1 with.
  CHECK(layout_padding(Tiling::Linear, rs_core(), false).x == 16 && layout_padding(Tiling::Linear, rs_core(), false).y == 4);
  CHECK(layout_padding(Tiling::Linear, rs_core(), true).x == 4);           // only sampled, no TEXTURE_HALIGN
  LayoutCaps halign = rs_core();
  halign.texture_halign = true;
  CHECK(layout_padding(Tiling::Linear, halign, true).x == 16);             // TEXTURE_HALIGN: RS alignment also when only sampled
  CHECK(layout_padding(Tiling::Linear, blt_core(), false).x == 4 && layout_padding(Tiling::Linear, blt_core(), false).y == 1);
  // Tiled: 16 x msaa_x or 4, by 4 x msaa_y.
  CHECK(layout_padding(Tiling::Tiled, rs_core(), false, 2, 2).x == 32 && layout_padding(Tiling::Tiled, rs_core(), false, 2, 2).y == 8);
  CHECK(layout_padding(Tiling::Tiled, blt_core(), false, 2, 1).x == 4 && layout_padding(Tiling::Tiled, blt_core(), false, 2, 1).y == 4);
  CHECK(layout_padding(Tiling::SuperTiled, rs_core(), false).x == 64 && layout_padding(Tiling::SuperTiled, rs_core(), false).y == 64);
  const LayoutCaps two = two_pipe_core(false);
  CHECK(layout_padding(Tiling::SplitTiled, two, false, 2, 2).x == 32 && layout_padding(Tiling::SplitTiled, two, false, 2, 2).y == 16);
  CHECK(layout_padding(Tiling::SplitSuperTiled, two, false).x == 64 && layout_padding(Tiling::SplitSuperTiled, two, false).y == 128);
  // HALIGN codes.
  CHECK(halign_code(Tiling::Tiled, Padding{16, 4}) == Halign::Sixteen && halign_code(Tiling::Tiled, Padding{4, 4}) == Halign::Four);
  CHECK(halign_code(Tiling::Linear, Padding{4, 1}) == Halign::Four);
  CHECK(uint32_t(halign_code(Tiling::SuperTiled, Padding{64, 64})) == 2 && uint32_t(halign_code(Tiling::SplitTiled, Padding{})) == 3 &&
        uint32_t(halign_code(Tiling::SplitSuperTiled, Padding{})) == 4);
}

void test_tiled_offsets() {
  // 4x4 tiles row-major, pixels row-major inside; a row of tiles is 4 x stride.
  const uint32_t stride = 64 * 4;   // 64 pixels, 32 bpp
  CHECK(tiled_offset(0, 0, 4, stride) == 0);
  CHECK(tiled_offset(1, 0, 4, stride) == 4 && tiled_offset(0, 1, 4, stride) == 16 && tiled_offset(3, 3, 4, stride) == 60);
  CHECK(tiled_offset(4, 0, 4, stride) == 64);              // the next tile
  CHECK(tiled_offset(0, 4, 4, stride) == 4 * stride);      // the next row of tiles
  // A bijection on a padded 16 x 8 image of 2 bpp.
  std::set<uint64_t> seen;
  for (uint32_t y = 0; y < 8; ++y)
    for (uint32_t x = 0; x < 16; ++x) seen.insert(tiled_offset(x, y, 2, 32));
  CHECK(seen.size() == 128 && *seen.rbegin() == 254);
}

void test_super_tiled_offsets() {
  const uint32_t bpp = 4, stride = 448 * bpp;   // 448 pixels wide: 7 super-tiles per row
  // The etna_viv numbering: tiles 0-7 fill the top-left 8 x 16 pixels (two across, four down), the next 8 the block to their right,
  // tiles 64-127 the second band of 16 rows.
  auto tile = [&](uint32_t x, uint32_t y) { return super_tiled_offset(x, y, bpp, stride) / (16 * bpp); };
  CHECK(tile(0, 0) == 0 && tile(4, 0) == 1 && tile(0, 4) == 2 && tile(4, 4) == 3 && tile(4, 12) == 7);
  CHECK(tile(8, 0) == 8 && tile(12, 12) == 15 && tile(56, 12) == 62 && tile(60, 12) == 63);
  CHECK(tile(0, 16) == 64 && tile(63, 63) == 255);
  // Pixels inside a tile row-major.
  CHECK(super_tiled_offset(1, 0, bpp, stride) == 4 && super_tiled_offset(0, 1, bpp, stride) == 16);
  // Super-tile n at n x 4096 x bpp: (64, 0) is n = 1; (0, 64) is n = 7 on a 448-pixel row.
  CHECK(super_tiled_offset(64, 0, bpp, stride) == 4096 * bpp && super_tiled_offset(0, 64, bpp, stride) == 7 * 4096 * bpp);
  // The resolve stride of the notes: 0x1C00 for 448 pixels at 32 bpp (one row of tiles).
  ImageRequest r;
  r.width = 448;
  r.height = 64;
  r.tiling = Tiling::SuperTiled;
  ImageLayout layout;
  CHECK(compute_layout(r, blt_core(), &layout) == LayoutStatus::Done && layout.levels[0].rs_stride == 0x1C00);
  // A bijection over a whole super-tile, covering exactly [0, 4096 * bpp).
  std::set<uint64_t> seen;
  for (uint32_t y = 0; y < 64; ++y)
    for (uint32_t x = 0; x < 64; ++x) {
      const uint64_t o = super_tiled_offset(x, y, 1, 64);
      CHECK(o < 4096);
      seen.insert(o);
    }
  CHECK(seen.size() == 4096);
}

void test_split() {
  // Every second 4x4 tile goes to pipe 1; offsets halved.
  const uint32_t stride = 32 * 4;
  const SplitAddress t0 = texel_address(Tiling::SplitTiled, 0, 0, 4, stride);
  const SplitAddress t1 = texel_address(Tiling::SplitTiled, 4, 0, 4, stride);
  const SplitAddress t2 = texel_address(Tiling::SplitTiled, 8, 0, 4, stride);
  const SplitAddress t3p = texel_address(Tiling::SplitTiled, 13, 2, 4, stride);   // tile 3, pixel (1, 2)
  CHECK(t0.pipe == 0 && t0.offset == 0);
  CHECK(t1.pipe == 1 && t1.offset == 0);
  CHECK(t2.pipe == 0 && t2.offset == 64);
  CHECK(t3p.pipe == 1 && t3p.offset == 64 + (2 * 4 + 1) * 4);
  // Both halves together hold every texel once.
  std::set<std::pair<uint32_t, uint64_t>> seen;
  for (uint32_t y = 0; y < 8; ++y)
    for (uint32_t x = 0; x < 32; ++x) {
      const SplitAddress a = texel_address(Tiling::SplitSuperTiled, x, y, 2, 128);
      seen.insert({a.pipe, a.offset});
    }
  CHECK(seen.size() == 256);
  CHECK(texel_address(Tiling::Linear, 3, 2, 4, 64).offset == 2 * 64 + 12);
  CHECK(split_offset(100, 0).offset == 0);   // a bpp of 0 is refused (no division)
}

void test_mip_chain() {
  ImageRequest r;
  r.width = 100;
  r.height = 30;
  r.levels = 7;   // 100x30, 50x15, 25x7, 12x3, 6x1, 3x1, 1x1
  r.bpp = 4;
  r.tiling = Tiling::Tiled;
  r.layers = 3;
  ImageLayout layout;
  CHECK(compute_layout(r, rs_core(), &layout) == LayoutStatus::Done);
  CHECK(layout.level_count == 7 && layout.padding.x == 16 && layout.padding.y == 4);
  const LevelLayout& l0 = layout.levels[0];
  CHECK(l0.width == 100 && l0.padded_width == 112 && l0.padded_height == 32 && l0.stride == 448 && l0.rs_stride == 1792);
  CHECK(l0.layer_stride == 448u * 32 && l0.size == 448u * 32 * 3 && l0.offset == 0);
  uint64_t end = 0;
  for (uint32_t i = 0; i < layout.level_count; ++i) {
    const LevelLayout& l = layout.levels[i];
    CHECK(l.offset % 64 == 0 && l.offset >= end && l.layers == 3);
    CHECK(l.padded_width % 16 == 0 && l.padded_height % 4 == 0 && l.padded_width >= l.width && l.padded_height >= l.height);
    end = l.offset + l.size;
  }
  CHECK(layout.levels[6].width == 1 && layout.levels[6].padded_width == 16 && layout.size == end);
  CHECK(layout.levels[3].width == 12 && layout.levels[3].height == 3);

  // 3D: the depth halves too.
  ImageRequest v = r;
  v.is_3d = true;
  v.layers = 8;
  v.levels = 7;
  CHECK(compute_layout(v, rs_core(), &layout) == LayoutStatus::Done);
  CHECK(layout.levels[0].layers == 8 && layout.levels[1].layers == 4 && layout.levels[4].layers == 1);

  // Emulated 128-bit: two 8-bpp planes, the second after the first within each level.
  ImageRequest wide;
  wide.width = 16;
  wide.height = 16;
  wide.bpp = 16;
  wide.emulate_128bit = true;
  wide.levels = 2;
  wide.tiling = Tiling::Tiled;
  CHECK(compute_layout(wide, rs_core(), &layout) == LayoutStatus::Done);
  CHECK(layout.bpp == 8 && layout.levels[0].stride == 128 && layout.levels[0].size == 2 * 128 * 16);
  CHECK(layout.levels[0].second_plane == 128 * 16 && layout.levels[1].second_plane == layout.levels[1].offset + layout.levels[1].layer_stride);
  // MSAA: 2x renders at 2x1, 4x at 2x2 the size.
  ImageRequest ms;
  ms.width = 64;
  ms.height = 64;
  ms.samples = 4;
  ms.tiling = Tiling::Tiled;
  CHECK(compute_layout(ms, rs_core(), &layout) == LayoutStatus::Done && layout.levels[0].width == 128 && layout.levels[0].height == 128);
  CHECK(layout.padding.x == 32 && layout.padding.y == 8);
  ms.samples = 2;
  CHECK(compute_layout(ms, rs_core(), &layout) == LayoutStatus::Done && layout.levels[0].width == 128 && layout.levels[0].height == 64);
  // Split tiled on a two-pipe core: height padded to 4 x pipes.
  ImageRequest split;
  split.width = 30;
  split.height = 10;
  split.tiling = Tiling::SplitTiled;
  CHECK(compute_layout(split, two_pipe_core(false), &layout) == LayoutStatus::Done);
  CHECK(layout.levels[0].padded_width == 32 && layout.levels[0].padded_height == 16 && layout.halign == Halign::SplitTiled);
}

void test_layout_refusals() {
  ImageLayout layout;
  layout.size = 12345;
  auto refused = [&](ImageRequest r, const LayoutCaps& caps, LayoutStatus want) {
    const LayoutStatus got = compute_layout(r, caps, &layout);
    if (got != want) printf("  got %s, wanted %s\n", layout_status_name(got), layout_status_name(want));
    return got == want && layout.size == 12345;   // nothing written on refusal
  };
  ImageRequest r;
  r.width = 16;
  r.height = 16;
  ImageRequest bad = r;
  bad.width = 0;
  CHECK(refused(bad, rs_core(), LayoutStatus::BadSize));
  bad = r;
  bad.height = 16385;
  CHECK(refused(bad, rs_core(), LayoutStatus::BadSize));
  bad = r;
  bad.layers = 0;
  CHECK(refused(bad, rs_core(), LayoutStatus::BadSize));
  for (const uint32_t bpp : {0u, 3u, 5u, 12u, 32u}) {
    bad = r;
    bad.bpp = bpp;
    CHECK(refused(bad, rs_core(), LayoutStatus::BadFormat));
  }
  bad = r;
  bad.emulate_128bit = true;   // bpp 4
  CHECK(refused(bad, rs_core(), LayoutStatus::BadFormat));
  bad = r;
  bad.samples = 3;
  CHECK(refused(bad, rs_core(), LayoutStatus::BadSamples));
  bad = r;
  bad.samples = 2;
  bad.levels = 2;
  CHECK(refused(bad, rs_core(), LayoutStatus::BadSamples));
  bad = r;
  bad.levels = 6;   // 16x16 has 5 levels
  CHECK(refused(bad, rs_core(), LayoutStatus::BadLevels));
  bad.levels = 0;
  CHECK(refused(bad, rs_core(), LayoutStatus::BadLevels));
  bad = r;
  bad.tiling = Tiling::SplitTiled;
  CHECK(refused(bad, rs_core(), LayoutStatus::BadTiling));
  // 4 GiB: 16384 x 16384 x 16 bpp is 4 GiB exactly (too large); with layers the multiplication must not wrap.
  bad = r;
  bad.width = bad.height = 16384;
  bad.bpp = 16;
  CHECK(refused(bad, blt_core(), LayoutStatus::TooLarge));
  bad.bpp = 8;
  bad.layers = 0xFFFFFFFFu;
  CHECK(refused(bad, blt_core(), LayoutStatus::TooLarge));
  bad.layers = 1;
  CHECK(compute_layout(bad, blt_core(), &layout) == LayoutStatus::Done && layout.size == 16384ull * 16384 * 8);
}

void test_choose_tiling() {
  ImageUse use;
  use.rs_format = true;
  use.blt_format = true;
  use.bpp = 4;
  // Colour: super-tiled when SUPER_TILED, SUPERTILED_TEXTURE and the format can be tiled.
  CHECK(choose_tiling(use, blt_core()) == Tiling::SuperTiled);
  CHECK(choose_tiling(use, rs_core()) == Tiling::Tiled);
  LayoutCaps rs_super = rs_core();
  rs_super.super_tiled = rs_super.supertiled_texture = true;
  CHECK(choose_tiling(use, rs_super) == Tiling::SuperTiled);
  ImageUse eight = use;
  eight.bpp = 8;   // the RS tiles only 16- and 32-bit formats
  CHECK(choose_tiling(eight, rs_super) == Tiling::Tiled && choose_tiling(eight, blt_core()) == Tiling::SuperTiled);
  ImageUse no_blt = use;
  no_blt.blt_format = false;
  CHECK(choose_tiling(no_blt, blt_core()) == Tiling::Tiled);
  // Linear: scanout, asked for, compressed.
  for (int i = 0; i < 3; ++i) {
    ImageUse l = use;
    (i == 0 ? l.scanout : i == 1 ? l.linear : l.compressed) = true;
    CHECK(choose_tiling(l, blt_core()) == Tiling::Linear);
  }
  // Depth: split on multi-pipe cores without SINGLE_BUFFER, super-tiled where supported.
  ImageUse depth = use;
  depth.depth_stencil = true;
  CHECK(choose_tiling(depth, two_pipe_core(false)) == Tiling::SplitSuperTiled);
  CHECK(choose_tiling(depth, two_pipe_core(true)) == Tiling::SuperTiled);
  LayoutCaps two_plain = two_pipe_core(false);
  two_plain.super_tiled = false;
  CHECK(choose_tiling(depth, two_plain) == Tiling::SplitTiled);
  CHECK(choose_tiling(depth, rs_core()) == Tiling::Tiled);
}

void test_modifiers() {
  CHECK(make_modifier(ModifierInfo{Tiling::Tiled, {}, {}}) == 0x0600000000000001ull);
  CHECK(make_modifier(ModifierInfo{Tiling::SuperTiled, {}, {}}) == 0x0600000000000002ull);
  CHECK(make_modifier(ModifierInfo{Tiling::SplitTiled, {}, {}}) == 0x0600000000000003ull);
  CHECK(make_modifier(ModifierInfo{Tiling::SplitSuperTiled, {}, {}}) == 0x0600000000000004ull);
  CHECK(make_modifier(ModifierInfo{Tiling::SuperTiled, modifier::TileStatus::Ts256x4, modifier::Compression::Dec400}) == 0x0614000000000002ull);
  CHECK(make_modifier(ModifierInfo{}) == modifier::kLinear);
  CHECK(make_modifier(ModifierInfo{Tiling::Linear, modifier::TileStatus::Ts64x4, {}}) == modifier::kInvalid);
  // Round trip of every valid combination, and every single-bit flip of each is either refused or another valid modifier that encodes back.
  const Tiling tilings[] = {Tiling::Tiled, Tiling::SuperTiled, Tiling::SplitTiled, Tiling::SplitSuperTiled};
  for (const Tiling t : tilings)
    for (uint32_t ts = 0; ts <= 4; ++ts)
      for (uint32_t comp = 0; comp <= 1; ++comp) {
        const ModifierInfo info{t, static_cast<modifier::TileStatus>(ts), static_cast<modifier::Compression>(comp)};
        const uint64_t m = make_modifier(info);
        const Optional<ModifierInfo> back = decode_modifier(m);
        CHECK(back && back->tiling == t && uint32_t(back->ts) == ts && uint32_t(back->compression) == comp);
        for (uint32_t bit = 0; bit < 64; ++bit) {
          const uint64_t flipped = m ^ (uint64_t{1} << bit);
          const Optional<ModifierInfo> f = decode_modifier(flipped);
          if (f) CHECK(make_modifier(*f) == flipped || flipped == modifier::kLinear);
        }
      }
  CHECK(decode_modifier(modifier::kLinear) && decode_modifier(modifier::kLinear)->tiling == Tiling::Linear);
  CHECK(!decode_modifier(modifier::kInvalid));
  CHECK(!decode_modifier(0x0100000000000001ull));    // another vendor
  CHECK(!decode_modifier(0x0600000000000005ull));    // unknown tiling
  CHECK(!decode_modifier(0x0600000000000000ull));    // vendor without a tiling
  CHECK(!decode_modifier(0x0605000000000001ull));    // TS 5
  CHECK(!decode_modifier(0x0620000000000001ull));    // compression 2
  CHECK(!decode_modifier(0x0600000000000101ull));    // a reserved bit
}

void test_choose_modifier() {
  const uint64_t linear = modifier::kLinear, tiled = 0x0600000000000001ull, super = 0x0600000000000002ull, split = 0x0600000000000003ull,
                 split_super = 0x0600000000000004ull;
  const uint64_t super_ts1 = 0x0601000000000002ull, super_ts4 = 0x0604000000000002ull, super_ts4_dec = 0x0614000000000002ull;
  const uint64_t all[] = {linear, tiled, super, split, split_super, super_ts1, super_ts4, super_ts4_dec, 0x0700000000000001ull};
  const ArrayView<const uint64_t> list(all);
  ModifierChoice choice;
  // One pipe: super-tiled, without TS (no shared TS).
  CHECK(choose_modifier(list, blt_core(), choice) == super);
  choice.shared_ts = true;
  CHECK(choose_modifier(list, blt_core(), choice) == super_ts4);       // the highest TS bits
  choice.allow_compression = true;
  CHECK(choose_modifier(list, blt_core(), choice) == super_ts4_dec);   // then the highest compression bits
  LayoutCaps no_fc = blt_core();
  no_fc.fast_clear = false;
  CHECK(choose_modifier(list, no_fc, choice) == super);                // TS needs FAST_CLEAR
  choice = ModifierChoice{};
  choice.tileable = false;
  CHECK(choose_modifier(list, blt_core(), choice) == tiled);           // not tileable: no super-tiling
  // Split-pipe core: no TILED or SUPER_TILED; split super first.
  choice = ModifierChoice{};
  CHECK(choose_modifier(list, two_pipe_core(false), choice) == split_super);
  const uint64_t no_split_super[] = {linear, tiled, super, split};
  CHECK(choose_modifier(ArrayView<const uint64_t>(no_split_super), two_pipe_core(false), choice) == split);
  // Two pipes with SINGLE_BUFFER: not a split-pipe core, so super-tiled is allowed.
  CHECK(choose_modifier(list, two_pipe_core(true), choice) == super);
  // Single-pipe core: the split ones are never chosen.
  const uint64_t only_split[] = {split, split_super, linear};
  CHECK(choose_modifier(ArrayView<const uint64_t>(only_split), rs_core(), choice) == linear);
  const uint64_t unknown[] = {0x0700000000000001ull, modifier::kInvalid};
  CHECK(choose_modifier(ArrayView<const uint64_t>(unknown), rs_core(), choice) == modifier::kInvalid);
  CHECK(choose_modifier(ArrayView<const uint64_t>(), rs_core(), choice) == modifier::kInvalid);
}

void test_caps_from_identity() {
  VivGcIdentity id;
  id.set(kMinor5_BltEngine);
  id.set(kMinor1_TextureHalign);
  id.set(kMinor0_SuperTiled);
  id.set(kFeatures_FastClear);
  id.pixel_pipes = 2;
  LayoutCaps caps = layout_caps(id);
  CHECK(caps.blt && caps.texture_halign && caps.super_tiled && !caps.supertiled_texture && caps.fast_clear && caps.pixel_pipes == 2);
  id.fast_clear_disabled_by_window = true;
  id.pixel_pipes = 0;
  caps = layout_caps(id);
  CHECK(!caps.fast_clear && caps.pixel_pipes == 1);
  // A core in the vendor database: the 3D view's facts win over the registers (GC2000: two pixel pipes the registers do not report).
  const VendorDatabaseEntry entry{};
  id.view.vendor_entry = &entry;
  id.view.pixel_pipes = 2;
  id.view.features = MesaFeatureSet{};
  id.view.features.set(MesaFeature::SuperTiled);
  id.view.features.set(MesaFeature::SingleBuffer);
  id.view.features.set(MesaFeature::FastClear);
  id.pixel_pipes = 1;
  id.fast_clear_disabled_by_window = false;
  caps = layout_caps(id);
  CHECK(caps.pixel_pipes == 2 && caps.single_buffer && caps.super_tiled && caps.fast_clear && !caps.blt && !caps.texture_halign);
  id.view.pixel_pipes = 0;
  id.view.features = MesaFeatureSet{};
  caps = layout_caps(id);
  CHECK(caps.pixel_pipes == 1 && !caps.single_buffer && !caps.super_tiled && !caps.fast_clear);
  for (const LayoutStatus s : {LayoutStatus::Done, LayoutStatus::BadSize, LayoutStatus::BadFormat, LayoutStatus::BadSamples,
                               LayoutStatus::BadLevels, LayoutStatus::BadTiling, LayoutStatus::TooLarge})
    CHECK(layout_status_name(s)[0] != 0);
  CHECK(tiling_name(Tiling::SplitSuperTiled)[0] == 's');
}

}  // namespace

int main() {
  test_padding();
  test_tiled_offsets();
  test_super_tiled_offsets();
  test_split();
  test_mip_chain();
  test_layout_refusals();
  test_choose_tiling();
  test_modifiers();
  test_choose_modifier();
  test_caps_from_identity();
  if (g_failed) {
    printf("VivGcLayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcLayoutTest: all passed\n");
  return 0;
}
