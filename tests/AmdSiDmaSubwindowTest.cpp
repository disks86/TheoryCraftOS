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

// Host test of the rectangle copies of the copy engines (docs/Hardware/AMD/SouthernSeaIslands.md 10.8 sub-commands 0x41, 0x49, 0x4D and
// 10.9 sub-opcodes 4, 5, 6):
//   - every packet compared word by word with words worked out by hand from the tables of 10.8 / 10.9 (not from the generated fields);
//   - the width defect split of 10.8, the tile-to-tile edge rounding and the linear-access granularity of 10.9;
//   - every refusal the document gives (field limits, alignments, the chip rules of Bonaire, Kaveri and Kabini, the mapped linear range)
//     leaves the buffer untouched, and every copy is tried at every buffer size below the one it needs;
//   - a copy-engine model written here from the packet tables decodes the packets, checks that the tiled fields agree with the surface
//     at that address, and moves the elements through the element addresses of 9.9: linear -> tiled -> linear and tiled -> tiled copies of
//     real chip surfaces (Cape Verde, Tahiti, Bonaire, Hawaii, Kabini; 1D and 2D, two slices) must give back the source and leave every
//     element outside the rectangle untouched.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDmaSubwindow.hpp"

using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Words = std::vector<uint32_t>;

struct Buf {
  explicit Buf(Generation g, size_t words = 64) : data(words, 0xA5A5A5A5u), w(g, ArrayView<uint32_t>(data.data(), data.size())) {}
  Words out() const { return Words(data.begin(), data.begin() + w.position()); }
  std::vector<uint32_t> data;
  AmdSiDmaWriter w;
};

bool same(const Words& got, const Words& want) {
  if (got == want) return true;
  printf("  got %zu words:", got.size());
  for (uint32_t v : got) printf(" %08X", v);
  printf("\n  want %zu words:", want.size());
  for (uint32_t v : want) printf(" %08X", v);
  printf("\n");
  return false;
}

Generation gen_of(Chip chip) { return chip_info(chip).generation; }

// Runs `emit` on a fresh writer; returns the words, or an empty vector with `ok` false.
template <typename F>
Words run(Chip chip, F&& emit, bool* ok = nullptr) {
  Buf b(gen_of(chip));
  emit(b.w);
  if (ok != nullptr) *ok = b.w.ok();
  return b.w.ok() ? b.out() : Words{};
}

// A refused copy writes nothing and fails the writer (after one NOP, which stays).
template <typename F>
void check_refused(Chip chip, F&& emit, int line) {
  Buf b(gen_of(chip));
  b.w.nop();
  emit(b.w);
  if (b.w.ok() || b.w.position() != 1 || b.data[1] != 0xA5A5A5A5u) {
    printf("FAILED line %d: copy not refused (ok %d, position %u)\n", line, b.w.ok() ? 1 : 0, b.w.position());
    ++g_failed;
  }
}
#define REFUSED(chip, ...) check_refused(chip, [&](AmdSiDmaWriter& w) { __VA_ARGS__; }, __LINE__)

// Tried at every buffer size below the size it needs: fails and writes nothing.
template <typename F>
void check_sizes(Chip chip, F&& emit, int line) {
  bool ok = false;
  const Words full = run(chip, emit, &ok);
  if (!ok || full.empty()) {
    printf("FAILED line %d: copy refused in a large buffer\n", line);
    ++g_failed;
    return;
  }
  for (size_t size = 0; size < full.size(); ++size) {
    std::vector<uint32_t> data(size + 1, 0x5A5A5A5Au);
    AmdSiDmaWriter w(gen_of(chip), ArrayView<uint32_t>(data.data(), size));
    emit(w);
    if (w.ok() || w.position() != 0 || data[0] != 0x5A5A5A5Au) {
      printf("FAILED line %d: size %zu accepted or partly written\n", line, size);
      ++g_failed;
    }
  }
}

// The hand-made tiled surface of the word tests: 2D thin1, thin micro tiles, P4_8x16, 1 KiB tile split, 8 banks, bank width 1, bank height
// 2, macro aspect 2; pitch 256, height 128, 4 slices.
TileInfo hand_tile() {
  TileInfo t;
  t.array_mode = ArrayMode::Tiled2DThin1;
  t.micro = MicroTileType::Thin;
  t.pipe_config = 4;
  t.pipes = 4;
  t.banks = 8;
  t.bank_width = 1;
  t.bank_height = 2;
  t.macro_aspect = 2;
  t.tile_split_bytes = 1024;
  return t;
}
DmaTiledSurface hand_tiled(uint64_t address, uint32_t pitch = 256, uint32_t height = 128, uint32_t slices = 4) {
  DmaTiledSurface s;
  s.address = address;
  s.width = pitch;
  s.height = height;
  s.pitch = pitch;
  s.aligned_height = height;
  s.slices = slices;
  s.tile = hand_tile();
  return s;
}
DmaLinearSurface linear_surface(uint64_t address, uint32_t pitch, uint64_t slice, uint64_t size) {
  DmaLinearSurface s;
  s.address = address;
  s.pitch = pitch;
  s.slice_pitch = slice;
  s.size = size;
  return s;
}

constexpr uint64_t kGfx6Tiled = 0x1234567800ull;
constexpr uint64_t kGfx7Tiled = 0x123456789A00ull;
const DmaLinearSurface kBigLinear = linear_surface(0x0100001000ull, 300, 60000, 0x1000000);

void test_codes_and_helpers() {
  const Optional<DmaTilingCodes> c = dma_tiling_codes(Generation::Gfx6, hand_tile());
  CHECK(c.has_value());
  if (c) {
    CHECK_EQ(c->array_mode, 4);
    CHECK_EQ(c->micro, 1);
    CHECK_EQ(c->pipe_config, 4);
    CHECK_EQ(c->tile_split, 4);
    CHECK_EQ(c->num_banks, 2);
    CHECK_EQ(c->bank_width, 0);
    CHECK_EQ(c->bank_height, 1);
    CHECK_EQ(c->macro_aspect, 1);
  }
  TileInfo t = hand_tile();
  t.array_mode = ArrayMode::LinearAligned;
  CHECK(!dma_tiling_codes(Generation::Gfx6, t).has_value());
  t = hand_tile();
  t.micro = MicroTileType::Thick;
  CHECK(!dma_tiling_codes(Generation::Gfx6, t).has_value());   // GFX6 MICRO_TILE_MODE has 2 bits
  CHECK(dma_tiling_codes(Generation::Gfx7, t).has_value());    // GFX7 MICRO_TILE_MODE_NEW 4 = thick
  t = hand_tile();
  t.banks = 3;
  CHECK(!dma_tiling_codes(Generation::Gfx7, t).has_value());
  t = hand_tile();
  t.tile_split_bytes = 8192;
  CHECK(!dma_tiling_codes(Generation::Gfx7, t).has_value());
  t = hand_tile();
  t.bank_height = 16;
  CHECK(!dma_tiling_codes(Generation::Gfx6, t).has_value());

  // 10.8 width defect: multiples of 0x4000 >> log2(bpe).
  CHECK(dma_gfx6_width_defect(4096, 4));
  CHECK(dma_gfx6_width_defect(8192, 4));
  CHECK(!dma_gfx6_width_defect(4088, 4));
  CHECK(dma_gfx6_width_defect(1024, 16));
  CHECK(!dma_gfx6_width_defect(1024, 8));
  CHECK(dma_gfx6_width_defect(2048, 8));
  CHECK(!dma_gfx6_width_defect(8192, 1));   // 16384 does not fit the 14-bit width
  CHECK(!dma_gfx6_width_defect(0, 4));

  // 10.9 granularity: display 64 / (8 * bpe) for 1 byte, else 128 / (8 * bpe); thin / depth 64, 128, 256 by size; at least 1.
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Display, 1), 8);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Display, 2), 8);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Display, 4), 4);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Display, 8), 2);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Display, 16), 1);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Thin, 1), 8);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Thin, 2), 4);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Depth, 4), 4);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Thin, 8), 2);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Thin, 16), 2);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Rotated, 4), 0);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Thick, 4), 0);
  CHECK_EQ(sdma_linear_granularity(MicroTileType::Thin, 3), 0);

  // The range: tiled x 6 with g 4 starts 2 elements early; width 9 + 2 rounds up to 12; two rows of pitch 100.
  const DmaLinearSurface lin = linear_surface(0x1000, 100, 10000, 0x100000);
  const Optional<DmaByteRange> r = sdma_tiled_linear_range(MicroTileType::Thin, 4, lin, DmaPoint{10, 1, 0}, 6, DmaExtent{9, 2, 1});
  CHECK(r.has_value());
  if (r) {
    CHECK_EQ(r->first, 0x1000 + (100 + 8) * 4);
    CHECK_EQ(r->end, 0x1000 + (200 + 8 + 12) * 4);
  }
  // Starting at element 0 with a lead of 2 would read before the surface.
  CHECK(!sdma_tiled_linear_range(MicroTileType::Thin, 4, lin, DmaPoint{0, 0, 0}, 6, DmaExtent{9, 2, 1}).has_value());

  // dma_tiled_level takes the level's offset, sizes and adjusted tile.
  LevelLayout level;
  level.offset = 0x10000;
  level.width = 100;
  level.height_unaligned = 50;
  level.pitch = 128;
  level.height = 64;
  level.slices = 3;
  level.tile = hand_tile();
  const DmaTiledSurface s = dma_tiled_level(0x400000, level);
  CHECK_EQ(s.address, 0x410000);
  CHECK_EQ(s.width, 100);
  CHECK_EQ(s.height, 50);
  CHECK_EQ(s.pitch, 128);
  CHECK_EQ(s.aligned_height, 64);
  CHECK_EQ(s.slices, 3);
  CHECK_EQ(static_cast<uint32_t>(s.tile.array_mode), 4);
}

void test_gfx6_words() {
  const Chip chip = Chip::CapeVerde;
  // 0x41: source box at (4, 2, 3) of the big linear surface, destination at 0x2000, pitch 64, slice 2048.
  const DmaLinearSurface dst = linear_surface(0x2000, 64, 64 * 32, 0x10000);
  CHECK(same(run(chip, [&](AmdSiDmaWriter& w) {
               dma_copy_linear_subwindow(w, chip, 4, dst, DmaPoint{}, kBigLinear, DmaPoint{4, 2, 3}, DmaExtent{32, 16, 1});
             }),
             Words{0x34100000, 0x000B15F0, 0x00960001, 0x0003A980, 0x00002000, 0x00200000, 0x00002000, 0x00100020, 0x40000001}));

  // 0x49, linear to tiled: tiled at (16, 8, 1), linear box at (4, 2, 3).
  const DmaTiledSurface tiled = hand_tiled(kGfx6Tiled);
  const Words l2t{0x34900000, 0x12345678, 0x22210000, 0x007F001F, 0x100001FF, 0x00040010,
                  0x0C800008, 0x000B15F0, 0x00960001, 0x0003A980, 0x00100020, 0x00000001};
  CHECK(same(run(chip, [&](AmdSiDmaWriter& w) {
               dma_copy_tiled_subwindow(w, chip, 4, DmaTiledDirection::LinearToTiled, tiled, DmaPoint{16, 8, 1}, kBigLinear,
                                        DmaPoint{4, 2, 3}, DmaExtent{32, 16, 1});
             }),
             l2t));
  Words t2l = l2t;
  t2l[2] |= 0x80000000u;
  CHECK(same(run(chip, [&](AmdSiDmaWriter& w) {
               dma_copy_tiled_subwindow(w, chip, 4, DmaTiledDirection::TiledToLinear, tiled, DmaPoint{16, 8, 1}, kBigLinear,
                                        DmaPoint{4, 2, 3}, DmaExtent{32, 16, 1});
             }),
             t2l));

  // 0x4D: source (16, 8, 1) of the tiled surface, destination (8, 16, 0) of a 128 x 64 x 2 one with the same tiling.
  const DmaTiledSurface dst_t = hand_tiled(0x200000, 128, 64, 2);
  CHECK(same(run(chip, [&](AmdSiDmaWriter& w) {
               dma_copy_tiled_to_tiled(w, chip, 4, dst_t, DmaPoint{8, 16, 0}, tiled, DmaPoint{16, 8, 1}, DmaExtent{32, 16, 1});
             }),
             Words{0x34D00000, 0x12345678, 0x007F001F, 0x100001FF, 0x00002000, 0x003F000F, 0x1000007F, 0x22210320, 0x00100008,
                   0x00080010, 0x00010000, 0x00100020, 0x00000001}));

  // Width defect, 0x41 at 4 bytes per element and width 4096: 4088 elements, then 8 with both addresses 4088 * 4 further.
  const DmaLinearSurface wide_src = linear_surface(0x100000, 4096, 4096 * 2, 0x100000);
  const DmaLinearSurface wide_dst = linear_surface(0x200000, 4096, 4096 * 2, 0x100000);
  CHECK(same(run(chip, [&](AmdSiDmaWriter& w) {
               dma_copy_linear_subwindow(w, chip, 4, wide_dst, DmaPoint{}, wide_src, DmaPoint{}, DmaExtent{4096, 2, 1});
             }),
             Words{0x34100000, 0x00100000, 0x08000000, 0x00008000, 0x00200000, 0x08000000, 0x00008000, 0x00020FF8, 0x40000001,
                   0x34100000, 0x00103FE0, 0x08000000, 0x00008000, 0x00203FE0, 0x08000000, 0x00008000, 0x00020008, 0x40000001}));
  // 0x49 split: word 5 x advances by 4088, word 7 the linear address by 4088 * 4.
  const DmaTiledSurface wide_t = hand_tiled(0x400000, 4096, 8, 1);
  const Words split = run(chip, [&](AmdSiDmaWriter& w) {
    dma_copy_tiled_subwindow(w, chip, 4, DmaTiledDirection::LinearToTiled, wide_t, DmaPoint{}, wide_src, DmaPoint{}, DmaExtent{4096, 2, 1});
  });
  CHECK_EQ(split.size(), 24);
  if (split.size() == 24) {
    CHECK_EQ(split[5], 0);
    CHECK_EQ(split[10], 0x00020FF8);
    CHECK_EQ(split[12 + 5], 4088);
    CHECK_EQ(split[12 + 7], 0x00100000 + 4088 * 4);
    CHECK_EQ(split[12 + 10], 0x00020008);
  }
  // 0x4D split: word 8 has both x advanced.
  const DmaTiledSurface wide_t2 = hand_tiled(0x800000, 4096, 8, 1);
  const Words split2 = run(chip, [&](AmdSiDmaWriter& w) {
    dma_copy_tiled_to_tiled(w, chip, 4, wide_t2, DmaPoint{}, wide_t, DmaPoint{}, DmaExtent{4096, 8, 1});
  });
  CHECK_EQ(split2.size(), 26);
  if (split2.size() == 26) {
    CHECK_EQ(split2[8], 0);
    CHECK_EQ(split2[11], 0x00080FF8);
    CHECK_EQ(split2[13 + 8], 4088 | 4088u << 16);
    CHECK_EQ(split2[13 + 11], 0x00080008);
  }
}

void test_gfx7_words() {
  const Chip chip = Chip::Hawaii;
  const DmaLinearSurface dst = linear_surface(0x2000, 64, 64 * 32, 0x10000);
  CHECK(same(run(chip, [&](AmdSiDmaWriter& w) {
               dma_copy_linear_subwindow(w, chip, 4, dst, DmaPoint{}, kBigLinear, DmaPoint{4, 2, 3}, DmaExtent{32, 16, 1});
             }),
             Words{0x40000401, 0x00001000, 0x00000001, 0x00020004, 0x012B0003, 0x0000EA5F, 0x00002000, 0x00000000, 0x00000000,
                   0x003F0000, 0x000007FF, 0x00100020, 0x00000001}));

  const DmaTiledSurface tiled = hand_tiled(kGfx7Tiled);
  const Words t2l{0x80000501, 0x56789A00, 0x00001234, 0x00080010, 0x001F0001, 0x000001FF, 0x11442122,
                  0x00001000, 0x00000001, 0x00020004, 0x012B0003, 0x0000EA5F, 0x00100020, 0x00000001};
  CHECK(same(run(chip, [&](AmdSiDmaWriter& w) {
               dma_copy_tiled_subwindow(w, chip, 4, DmaTiledDirection::TiledToLinear, tiled, DmaPoint{16, 8, 1}, kBigLinear,
                                        DmaPoint{4, 2, 3}, DmaExtent{32, 16, 1});
             }),
             t2l));
  Words l2t = t2l;
  l2t[0] = 0x00000501;
  CHECK(same(run(chip, [&](AmdSiDmaWriter& w) {
               dma_copy_tiled_subwindow(w, chip, 4, DmaTiledDirection::LinearToTiled, tiled, DmaPoint{16, 8, 1}, kBigLinear,
                                        DmaPoint{4, 2, 3}, DmaExtent{32, 16, 1});
             }),
             l2t));

  const DmaTiledSurface dst_t = hand_tiled(0x200000, 128, 64, 2);
  CHECK(same(run(chip, [&](AmdSiDmaWriter& w) {
               dma_copy_tiled_to_tiled(w, chip, 4, dst_t, DmaPoint{8, 16, 0}, tiled, DmaPoint{16, 8, 1}, DmaExtent{32, 16, 1});
             }),
             Words{0x00000601, 0x56789A00, 0x00001234, 0x00080010, 0x001F0001, 0x000001FF, 0x11442122, 0x00200000, 0x00000000,
                   0x00100008, 0x000F0000, 0x0000007F, 0x11442120, 0x00100020, 0x00000001}));

  // Tile-to-tile edge rounding: a 30 x 13 rectangle ending at the destination's unaligned 38 x 29 edge goes as 32 x 16.
  DmaTiledSurface edge = hand_tiled(0x200000, 128, 64, 2);
  edge.width = 38;
  edge.height = 29;
  const Words rounded = run(chip, [&](AmdSiDmaWriter& w) {
    dma_copy_tiled_to_tiled(w, chip, 4, edge, DmaPoint{8, 16, 0}, tiled, DmaPoint{16, 8, 1}, DmaExtent{30, 13, 1});
  });
  CHECK_EQ(rounded.size(), 15);
  if (rounded.size() == 15) CHECK_EQ(rounded[13], 0x00100020);

  // GFX7 has no width defect: width 4096 at 4 bytes is one packet.
  const DmaLinearSurface wide = linear_surface(0x100000, 4096, 4096 * 2, 0x100000);
  CHECK_EQ(run(chip, [&](AmdSiDmaWriter& w) {
             dma_copy_linear_subwindow(w, chip, 4, wide, DmaPoint{}, wide, DmaPoint{0, 1, 0}, DmaExtent{4096, 1, 1});
           }).size(),
           13);
}

void test_gfx6_refusals() {
  const Chip c = Chip::Tahiti;
  const DmaLinearSurface a = linear_surface(0x10000, 64, 64 * 64, 0x10000);
  const DmaLinearSurface b = linear_surface(0x40000, 64, 64 * 64, 0x10000);
  const DmaTiledSurface t = hand_tiled(0x100000, 64, 64, 2);
  const DmaTiledSurface t2 = hand_tiled(0x200000, 64, 64, 2);
  const DmaExtent e{16, 8, 1};
  // The accepted forms of the arguments below.
  CHECK(!run(c, [&](AmdSiDmaWriter& w) { dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, a, DmaPoint{}, e); }).empty());
  CHECK(!run(c, [&](AmdSiDmaWriter& w) {
           dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, t, DmaPoint{}, a, DmaPoint{}, e);
         }).empty());
  CHECK(!run(c, [&](AmdSiDmaWriter& w) { dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{}, t, DmaPoint{}, e); }).empty());

  // Generation, element size, empty extents.
  REFUSED(c, dma_copy_linear_subwindow(w, Chip::Bonaire, 4, b, DmaPoint{}, a, DmaPoint{}, e));
  REFUSED(c, dma_copy_linear_subwindow(w, Chip::Count, 4, b, DmaPoint{}, a, DmaPoint{}, e));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 3, b, DmaPoint{}, a, DmaPoint{}, e));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 32, b, DmaPoint{}, a, DmaPoint{}, e));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, a, DmaPoint{}, DmaExtent{0, 8, 1}));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, a, DmaPoint{}, DmaExtent{16, 0, 1}));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, a, DmaPoint{}, DmaExtent{16, 8, 0}));
  // 0x41: the row width in bytes and both addresses multiples of 4.
  REFUSED(c, dma_copy_linear_subwindow(w, c, 1, b, DmaPoint{}, a, DmaPoint{}, DmaExtent{6, 8, 1}));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 1, b, DmaPoint{}, a, DmaPoint{1, 0, 0}, DmaExtent{8, 8, 1}));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 2, b, DmaPoint{1, 0, 0}, a, DmaPoint{}, DmaExtent{8, 8, 1}));
  // Boxes that leave the rows, the slices or the mapped bytes.
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, a, DmaPoint{56, 0, 0}, e));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, a, DmaPoint{0, 60, 1}, e));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, a, DmaPoint{0, 0, 4}, e));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, linear_surface(0x10000, 64, 4096, 64 * 7 * 4 + 15 * 4), DmaPoint{}, e));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, linear_surface(0xFFFFFF0000ull, 64, 4096, 0x20000), DmaPoint{}, e));
  // Field limits: a row pitch of 2^19 bytes, depth 2048, width 16384.
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, linear_surface(0x10000, 1u << 17, 1u << 17, 0x200000), DmaPoint{}, DmaExtent{16, 1, 1}));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, linear_surface(0, 64, 64, 64 * 4 * 2048), DmaPoint{},
                                      linear_surface(0, 64, 64, 64 * 4 * 2048), DmaPoint{}, DmaExtent{16, 1, 2048}));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 1, linear_surface(0, 16384, 16384, 16384), DmaPoint{},
                                      linear_surface(0x100000, 16384, 16384, 16384), DmaPoint{}, DmaExtent{16384, 1, 1}));

  // 0x49.
  DmaTiledSurface bad = t;
  bad.address = 0x100080;
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  bad = t;
  bad.tile.array_mode = ArrayMode::LinearAligned;
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  bad = t;
  bad.tile.micro = MicroTileType::Thick;
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  bad = t;
  bad.pitch = 60;
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  bad = t;
  bad.pitch = 16392;  // pitch in tiles - 1 = 2049: beyond 11 bits
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  bad = t;
  bad.address = 0xFFFFFFF000ull;  // the level runs past 40 bits
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, t, DmaPoint{56, 0, 0}, a, DmaPoint{}, e));
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, t, DmaPoint{0, 60, 0}, a, DmaPoint{}, e));
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, t, DmaPoint{0, 0, 2}, a, DmaPoint{}, e));
  // PAL: tiled x * bpe and the width in bytes multiples of 4; the linear address 4-aligned.
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 1, DmaTiledDirection::LinearToTiled, t, DmaPoint{2, 0, 0}, a, DmaPoint{}, DmaExtent{8, 8, 1}));
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 1, DmaTiledDirection::LinearToTiled, t, DmaPoint{}, a, DmaPoint{}, DmaExtent{6, 8, 1}));
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 2, DmaTiledDirection::LinearToTiled, t, DmaPoint{}, a, DmaPoint{1, 0, 0}, DmaExtent{8, 8, 1}));
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, t, DmaPoint{}, a, DmaPoint{50, 0, 0}, e));

  // 0x4D: the same tiling, tile units.
  bad = t2;
  bad.tile.banks = 16;
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, bad, DmaPoint{}, t, DmaPoint{}, e));
  bad = t2;
  bad.tile.array_mode = ArrayMode::Tiled1DThin1;
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, bad, DmaPoint{}, t, DmaPoint{}, e));
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{4, 0, 0}, t, DmaPoint{}, e));
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{}, t, DmaPoint{0, 4, 0}, e));
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{}, t, DmaPoint{}, DmaExtent{12, 8, 1}));
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{}, t, DmaPoint{}, DmaExtent{16, 12, 1}));
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{56, 0, 0}, t, DmaPoint{}, e));
  // A pipe configuration that differs is carried per surface: accepted.
  DmaTiledSurface other_pipes = t2;
  other_pipes.tile.pipe_config = 0;
  CHECK(!run(c, [&](AmdSiDmaWriter& w) { dma_copy_tiled_to_tiled(w, c, 4, other_pipes, DmaPoint{}, t, DmaPoint{}, e); }).empty());

  check_sizes(c, [&](AmdSiDmaWriter& w) { dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, a, DmaPoint{}, e); }, __LINE__);
  check_sizes(c, [&](AmdSiDmaWriter& w) {
    dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::TiledToLinear, t, DmaPoint{}, a, DmaPoint{}, e);
  }, __LINE__);
  check_sizes(c, [&](AmdSiDmaWriter& w) { dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{}, t, DmaPoint{}, e); }, __LINE__);
  // The split copies need room for both packets.
  const DmaLinearSurface wide = linear_surface(0x100000, 4096, 4096 * 2, 0x100000);
  check_sizes(c, [&](AmdSiDmaWriter& w) {
    dma_copy_linear_subwindow(w, c, 4, wide, DmaPoint{0, 1, 0}, wide, DmaPoint{}, DmaExtent{4096, 1, 1});
  }, __LINE__);
  const DmaTiledSurface wide_a = hand_tiled(0x400000, 4096, 8, 1);
  const DmaTiledSurface wide_b = hand_tiled(0x800000, 4096, 8, 1);
  check_sizes(c, [&](AmdSiDmaWriter& w) { dma_copy_tiled_to_tiled(w, c, 4, wide_b, DmaPoint{}, wide_a, DmaPoint{}, DmaExtent{4096, 8, 1}); },
              __LINE__);
  // A failed writer writes nothing more.
  Buf failed(Generation::Gfx6);
  failed.w.refuse();
  dma_copy_linear_subwindow(failed.w, c, 4, b, DmaPoint{}, a, DmaPoint{}, e);
  CHECK_EQ(failed.w.position(), 0);
}

void test_gfx7_refusals() {
  const Chip c = Chip::Hawaii;
  const DmaLinearSurface a = linear_surface(0x10000, 64, 64 * 64, 0x10000);
  const DmaLinearSurface b = linear_surface(0x40000, 64, 64 * 64, 0x10000);
  const DmaTiledSurface t = hand_tiled(0x100000, 64, 64, 2);
  const DmaTiledSurface t2 = hand_tiled(0x200000, 64, 64, 2);
  const DmaExtent e{16, 8, 1};
  CHECK(!run(c, [&](AmdSiDmaWriter& w) { dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, a, DmaPoint{}, e); }).empty());
  CHECK(!run(c, [&](AmdSiDmaWriter& w) {
           dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, t, DmaPoint{}, a, DmaPoint{}, e);
         }).empty());
  CHECK(!run(c, [&](AmdSiDmaWriter& w) { dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{}, t, DmaPoint{}, e); }).empty());
  REFUSED(c, dma_copy_linear_subwindow(w, Chip::Pitcairn, 4, b, DmaPoint{}, a, DmaPoint{}, e));

  // Linear sub-window: pitch at most 16384, slice pitch at most 2^28, width / height below 16384, depth below 2048.
  const DmaLinearSurface p16384 = linear_surface(0x100000, 16384, 16384 * 2, 16384 * 2);
  const DmaLinearSurface p16385 = linear_surface(0x100000, 16385, 16385 * 2, 16385 * 2);
  CHECK(!run(c, [&](AmdSiDmaWriter& w) { dma_copy_linear_subwindow(w, c, 1, p16384, DmaPoint{0, 1, 0}, p16384, DmaPoint{}, DmaExtent{16383, 1, 1}); }).empty());
  REFUSED(c, dma_copy_linear_subwindow(w, c, 1, p16385, DmaPoint{0, 1, 0}, p16385, DmaPoint{}, DmaExtent{16, 1, 1}));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 1, p16384, DmaPoint{0, 1, 0}, p16384, DmaPoint{}, DmaExtent{16384, 1, 1}));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 1, linear_surface(0, 64, (1u << 28) + 1, 0x100000), DmaPoint{}, a, DmaPoint{}, e));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, linear_surface(0, 64, 64, 64 * 4 * 2048), DmaPoint{},
                                      linear_surface(0, 64, 64, 64 * 4 * 2048), DmaPoint{}, DmaExtent{16, 1, 2048}));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, linear_surface(0xFFFFFFFFF000ull, 64, 4096, 0x2000), DmaPoint{}, e));
  REFUSED(c, dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, linear_surface(0x10000, 64, 0, 0x10000), DmaPoint{}, e));
  // Bonaire and Kaveri: x + width and y + height must not equal 16384; Hawaii accepts it.
  const DmaLinearSurface edge_src = linear_surface(0x100000, 16384, 16384 * 2, 16384 * 2);
  const DmaLinearSurface edge_dst = linear_surface(0x200000, 16384, 16384 * 2, 16384 * 2);
  for (const Chip chip : {Chip::Bonaire, Chip::Kaveri}) {
    REFUSED(chip, dma_copy_linear_subwindow(w, chip, 1, edge_dst, DmaPoint{}, edge_src, DmaPoint{16000, 0, 0}, DmaExtent{384, 1, 1}));
    REFUSED(chip, dma_copy_linear_subwindow(w, chip, 1, edge_dst, DmaPoint{16000, 0, 0}, edge_src, DmaPoint{}, DmaExtent{384, 1, 1}));
    CHECK(!run(chip, [&](AmdSiDmaWriter& w) {
             dma_copy_linear_subwindow(w, chip, 1, edge_dst, DmaPoint{}, edge_src, DmaPoint{16000, 0, 0}, DmaExtent{383, 1, 1});
           }).empty());
  }
  CHECK(!run(Chip::Hawaii, [&](AmdSiDmaWriter& w) {
           dma_copy_linear_subwindow(w, Chip::Hawaii, 1, edge_dst, DmaPoint{}, edge_src, DmaPoint{16000, 0, 0}, DmaExtent{384, 1, 1});
         }).empty());
  CHECK(!run(Chip::Kabini, [&](AmdSiDmaWriter& w) {
           dma_copy_linear_subwindow(w, Chip::Kabini, 1, edge_dst, DmaPoint{}, edge_src, DmaPoint{16000, 0, 0}, DmaExtent{384, 1, 1});
         }).empty());

  // Tiled sub-window.
  DmaTiledSurface bad = t;
  bad.tile.micro = MicroTileType::Rotated;
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  bad = t;
  bad.tile.micro = MicroTileType::Thick;  // no granularity in 10.9
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  bad = t;
  bad.tile.tile_split_bytes = 8192;
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  bad = t;
  bad.address = 0x100010;
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  bad = t;
  bad.pitch = 16392;
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, bad, DmaPoint{}, a, DmaPoint{}, e));
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::LinearToTiled, t, DmaPoint{}, linear_surface(0x10002, 64, 4096, 0x10000),
                                     DmaPoint{}, e));
  // Multiples of max(1, 4 / bpe): linear pitch, linear x, tiled x, width.
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 1, DmaTiledDirection::LinearToTiled, t, DmaPoint{}, linear_surface(0x10000, 66, 66 * 64, 0x10000),
                                     DmaPoint{}, e));
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 1, DmaTiledDirection::LinearToTiled, t, DmaPoint{}, a, DmaPoint{8, 0, 0}, DmaExtent{6, 8, 1}));
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 2, DmaTiledDirection::LinearToTiled, t, DmaPoint{1, 0, 0}, a, DmaPoint{8, 0, 0}, DmaExtent{8, 8, 1}));
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 2, DmaTiledDirection::LinearToTiled, t, DmaPoint{}, a, DmaPoint{9, 0, 0}, DmaExtent{8, 8, 1}));
  // Bonaire and Kaveri: no linear pitch of 16384 at 16 bytes per element.
  const DmaLinearSurface p16k = linear_surface(0x1000000, 16384, 16384 * 8, 16384 * 16 * 8);
  const DmaTiledSurface wide_t = hand_tiled(0x100000, 64, 8, 1);
  for (const Chip chip : {Chip::Bonaire, Chip::Kaveri}) {
    REFUSED(chip, dma_copy_tiled_subwindow(w, chip, 16, DmaTiledDirection::LinearToTiled, wide_t, DmaPoint{}, p16k, DmaPoint{}, DmaExtent{8, 8, 1}));
  }
  CHECK(!run(Chip::Kabini, [&](AmdSiDmaWriter& w) {
           dma_copy_tiled_subwindow(w, Chip::Kabini, 16, DmaTiledDirection::LinearToTiled, wide_t, DmaPoint{}, p16k, DmaPoint{}, DmaExtent{8, 8, 1});
         }).empty());
  // Bonaire, Kaveri, Kabini (and Mullins): tiled x + width must not equal 16384.
  const DmaTiledSurface edge_t = hand_tiled(0x1000000, 16384, 8, 1);
  for (const Chip chip : {Chip::Bonaire, Chip::Kaveri, Chip::Kabini, Chip::Mullins}) {
    REFUSED(chip, dma_copy_tiled_subwindow(w, chip, 1, DmaTiledDirection::TiledToLinear, edge_t, DmaPoint{16000, 0, 0}, edge_src, DmaPoint{},
                                          DmaExtent{384, 1, 1}));
  }
  CHECK(!run(Chip::Hawaii, [&](AmdSiDmaWriter& w) {
           dma_copy_tiled_subwindow(w, Chip::Hawaii, 1, DmaTiledDirection::TiledToLinear, edge_t, DmaPoint{16000, 0, 0}, edge_src, DmaPoint{},
                                    DmaExtent{384, 1, 1});
         }).empty());
  // The granularity-widened range must be mapped: tiled x 2 (g 4 at 4 bytes) reads 2 elements before the linear start.
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::TiledToLinear, t, DmaPoint{2, 0, 0}, a, DmaPoint{}, DmaExtent{6, 1, 1}));
  CHECK(!run(c, [&](AmdSiDmaWriter& w) {
           dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::TiledToLinear, t, DmaPoint{2, 0, 0}, a, DmaPoint{2, 0, 0}, DmaExtent{6, 1, 1});
         }).empty());
  // Width 5 at x 0 rounds to 8: a mapping of exactly 5 elements is refused, 8 accepted.
  const DmaLinearSurface five = linear_surface(0x10000, 64, 64, 5 * 4);
  const DmaLinearSurface eight = linear_surface(0x10000, 64, 64, 8 * 4);
  REFUSED(c, dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::TiledToLinear, t, DmaPoint{}, five, DmaPoint{}, DmaExtent{5, 1, 1}));
  CHECK(!run(c, [&](AmdSiDmaWriter& w) {
           dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::TiledToLinear, t, DmaPoint{}, eight, DmaPoint{}, DmaExtent{5, 1, 1});
         }).empty());

  // Tile-to-tile.
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{4, 0, 0}, t, DmaPoint{}, e));
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{}, t, DmaPoint{0, 4, 0}, e));
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{}, t, DmaPoint{}, DmaExtent{12, 8, 1}));  // not at the destination's edge
  bad = t2;
  bad.tile.micro = MicroTileType::Depth;
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, bad, DmaPoint{}, t, DmaPoint{}, e));
  bad = t2;
  bad.tile.tile_split_bytes = 8192;
  REFUSED(c, dma_copy_tiled_to_tiled(w, c, 4, bad, DmaPoint{}, t, DmaPoint{}, e));
  // Different banks are carried per surface: accepted.
  bad = t2;
  bad.tile.banks = 16;
  CHECK(!run(c, [&](AmdSiDmaWriter& w) { dma_copy_tiled_to_tiled(w, c, 4, bad, DmaPoint{}, t, DmaPoint{}, e); }).empty());
  const DmaTiledSurface e1 = hand_tiled(0x1000000, 16384, 8, 1);
  const DmaTiledSurface e2 = hand_tiled(0x2000000, 16384, 8, 1);
  REFUSED(Chip::Kabini, dma_copy_tiled_to_tiled(w, Chip::Kabini, 1, e2, DmaPoint{}, e1, DmaPoint{16000, 0, 0}, DmaExtent{384, 8, 1}));
  CHECK(!run(Chip::Hawaii, [&](AmdSiDmaWriter& w) {
           dma_copy_tiled_to_tiled(w, Chip::Hawaii, 1, e2, DmaPoint{}, e1, DmaPoint{16000, 0, 0}, DmaExtent{384, 8, 1});
         }).empty());

  check_sizes(c, [&](AmdSiDmaWriter& w) { dma_copy_linear_subwindow(w, c, 4, b, DmaPoint{}, a, DmaPoint{}, e); }, __LINE__);
  check_sizes(c, [&](AmdSiDmaWriter& w) {
    dma_copy_tiled_subwindow(w, c, 4, DmaTiledDirection::TiledToLinear, t, DmaPoint{}, a, DmaPoint{}, e);
  }, __LINE__);
  check_sizes(c, [&](AmdSiDmaWriter& w) { dma_copy_tiled_to_tiled(w, c, 4, t2, DmaPoint{}, t, DmaPoint{}, e); }, __LINE__);
}

// --- copy-engine model ----------------------------------------------------------------------------------------------------------------

struct ModelSurface {
  uint64_t base = 0;
  LevelLayout level;
  uint32_t bpe = 0;
};

uint32_t log2_of(uint32_t v) {
  uint32_t n = 0;
  while ((1u << n) < v) ++n;
  return n;
}

struct Model {
  explicit Model(Generation g, size_t bytes) : gen(g), memory(bytes, 0) {}
  Generation gen;
  std::vector<uint8_t> memory;
  std::vector<ModelSurface> surfaces;
  int errors = 0;

  void error(const char* what) {
    printf("  model: %s\n", what);
    ++errors;
  }
  const ModelSurface* find(uint64_t base) const {
    for (const ModelSurface& s : surfaces) {
      if (s.base == base) return &s;
    }
    return nullptr;
  }
  bool in_range(uint64_t a, uint64_t n) const { return a <= memory.size() && n <= memory.size() - a; }
  uint8_t* at(uint64_t a, uint64_t n) {
    if (!in_range(a, n)) {
      error("access outside memory");
      return nullptr;
    }
    return memory.data() + a;
  }
  // The byte address of tiled element (x, y, z).
  uint64_t tiled(const ModelSurface& s, uint32_t x, uint32_t y, uint32_t z) {
    const Optional<uint64_t> bits = element_bit_address(s.level, s.bpe * 8, 1, ElementCoord{x, y, z, 0});
    if (!bits) {
      error("element outside the level");
      return 0;
    }
    return s.base + *bits / 8;
  }
  // The tiling fields (decoded at the positions of 10.8 / 10.9) must be those of the surface.
  void check_tiling(const ModelSurface& s, uint32_t array, uint32_t micro, uint32_t pipe, uint32_t split, uint32_t bw, uint32_t bh,
                    uint32_t aspect, uint32_t banks) {
    const TileInfo& t = s.level.tile;
    if (array != static_cast<uint32_t>(t.array_mode) || micro != static_cast<uint32_t>(t.micro) || pipe != t.pipe_config ||
        split != log2_of(t.tile_split_bytes / 64) || bw != log2_of(t.bank_width) || bh != log2_of(t.bank_height) ||
        aspect != log2_of(t.macro_aspect) || banks + 1 != log2_of(t.banks)) {
      error("tiling fields differ from the surface");
    }
  }
  void check_size(const ModelSurface& s, uint32_t pitch, uint32_t height, uint32_t slice_tiles) {
    if (pitch != s.level.pitch || (height != 0 && height != s.level.height) ||
        slice_tiles != uint64_t{s.level.pitch} * s.level.height / 64) {
      error("tiled size fields differ from the surface");
    }
  }
  void move(uint64_t to, uint64_t from, uint32_t bpe) {
    uint8_t* d = at(to, bpe);
    const uint8_t* s = at(from, bpe);
    if (d != nullptr && s != nullptr) memmove(d, s, bpe);
  }

  void run(const Words& words) {
    size_t i = 0;
    while (i < words.size()) {
      const uint32_t* w = words.data() + i;
      const size_t left = words.size() - i;
      size_t used = gen == Generation::Gfx6 ? gfx6(w, left) : gfx7(w, left);
      if (used == 0) {
        error("unknown packet");
        return;
      }
      i += used;
    }
  }

  size_t gfx6(const uint32_t* w, size_t left) {
    if (w[0] == 0xF0000000u) return 1;
    if (w[0] >> 28 != 3) return 0;
    const uint32_t sub = (w[0] >> 20) & 0xFF;
    if (sub == 0x41 && left >= 9) {
      const uint64_t src = w[1] | uint64_t{w[2] & 0xFF} << 32, dst = w[4] | uint64_t{w[5] & 0xFF} << 32;
      const uint32_t srow = w[2] >> 13, drow = w[5] >> 13, sslice = w[3], dslice = w[6];
      const uint32_t width = w[7] & 0x3FFF, height = (w[7] >> 16) & 0x3FFF, depth = w[8] & 0x7FF, bpe = 1u << (w[8] >> 29);
      for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x)
            move(dst + uint64_t{z} * dslice + uint64_t{y} * drow + uint64_t{x} * bpe, src + uint64_t{z} * sslice + uint64_t{y} * srow + uint64_t{x} * bpe, bpe);
      return 9;
    }
    if (sub == 0x49 && left >= 12) {
      const ModelSurface* s = find(uint64_t{w[1]} << 8);
      if (s == nullptr) { error("0x49: no surface at the tiled address"); return 12; }
      const uint32_t bpe = 1u << ((w[2] >> 24) & 7);
      if (bpe != s->bpe) error("0x49: element size");
      check_tiling(*s, (w[2] >> 27) & 0xF, (w[6] >> 27) & 3, (w[4] >> 26) & 0x1F, (w[6] >> 21) & 7, (w[2] >> 18) & 3, (w[2] >> 21) & 3,
                   (w[2] >> 16) & 3, (w[6] >> 25) & 3);
      check_size(*s, ((w[3] & 0x7FF) + 1) * 8, ((w[3] >> 16) & 0x3FFF) + 1, (w[4] & 0x3FFFFF) + 1);
      const bool to_linear = (w[2] >> 31) != 0;
      const uint32_t tx = w[5] & 0x3FFF, tz = (w[5] >> 18) & 0x7FF, ty = w[6] & 0x3FFF;
      const uint64_t lin = (w[7] & 0xFFFFFFFCu) | uint64_t{w[8] & 0xFF} << 32;
      const uint32_t row = w[8] >> 13, slice = w[9];
      const uint32_t width = w[10] & 0x3FFF, height = (w[10] >> 16) & 0x3FFF, depth = w[11] & 0x7FF;
      for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const uint64_t t = tiled(*s, tx + x, ty + y, tz + z);
            const uint64_t l = lin + uint64_t{z} * slice + uint64_t{y} * row + uint64_t{x} * bpe;
            if (to_linear) move(l, t, bpe); else move(t, l, bpe);
          }
      return 12;
    }
    if (sub == 0x4D && left >= 13) {
      const ModelSurface* s = find(uint64_t{w[1]} << 8);
      const ModelSurface* d = find(uint64_t{w[4]} << 8);
      if (s == nullptr || d == nullptr) { error("0x4D: no surface"); return 13; }
      const uint32_t bpe = 1u << ((w[7] >> 24) & 7);
      if (bpe != s->bpe || bpe != d->bpe) error("0x4D: element size");
      check_tiling(*s, (w[7] >> 27) & 0xF, (w[7] >> 9) & 3, (w[3] >> 26) & 0x1F, (w[7] >> 3) & 7, (w[7] >> 18) & 3, (w[7] >> 21) & 3,
                   (w[7] >> 16) & 3, (w[7] >> 7) & 3);
      check_tiling(*d, (w[7] >> 27) & 0xF, (w[7] >> 9) & 3, (w[6] >> 26) & 0x1F, (w[7] >> 3) & 7, (w[7] >> 18) & 3, (w[7] >> 21) & 3,
                   (w[7] >> 16) & 3, (w[7] >> 7) & 3);
      check_size(*s, ((w[2] & 0x7FF) + 1) * 8, ((w[2] >> 16) & 0x3FFF) + 1, (w[3] & 0x3FFFFF) + 1);
      check_size(*d, ((w[5] & 0x7FF) + 1) * 8, ((w[5] >> 16) & 0x3FFF) + 1, (w[6] & 0x3FFFFF) + 1);
      const uint32_t dx = ((w[8] >> 3) & 0x7FF) * 8, sx = ((w[8] >> 19) & 0x7FF) * 8;
      const uint32_t dy = ((w[9] >> 3) & 0x7FF) * 8, sy = ((w[9] >> 19) & 0x7FF) * 8;
      const uint32_t dz = w[10] & 0x7FF, sz = (w[10] >> 16) & 0x7FF;
      const uint32_t width = ((w[11] >> 3) & 0x7FF) * 8, height = ((w[11] >> 19) & 0x7FF) * 8, depth = w[12] & 0x7FF;
      for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) move(tiled(*d, dx + x, dy + y, dz + z), tiled(*s, sx + x, sy + y, sz + z), bpe);
      return 13;
    }
    return 0;
  }

  // GFX7 tiling word of 10.9: element size 2:0, array 6:3, micro 10:8, split 13:11, bank width 16:15, height 19:18, banks 22:21,
  // aspect 25:24, pipe 30:26.
  void check_tiling7(const ModelSurface& s, uint32_t word) {
    check_tiling(s, (word >> 3) & 0xF, (word >> 8) & 7, (word >> 26) & 0x1F, (word >> 11) & 7, (word >> 15) & 3, (word >> 18) & 3,
                 (word >> 24) & 3, (word >> 21) & 3);
  }

  size_t gfx7(const uint32_t* w, size_t left) {
    if (w[0] == 0) return 1;
    if ((w[0] & 0xFF) != 1) return 0;
    const uint32_t sub = (w[0] >> 8) & 0xFF;
    if (sub == 4 && left >= 13) {
      const uint32_t bpe = 1u << (w[0] >> 29);
      const uint64_t src = w[1] | uint64_t{w[2]} << 32, dst = w[6] | uint64_t{w[7]} << 32;
      const uint32_t sx = w[3] & 0x3FFF, sy = (w[3] >> 16) & 0x3FFF, sz = w[4] & 0xFFF, sp = ((w[4] >> 16) & 0x3FFF) + 1;
      const uint64_t ss = (w[5] & 0xFFFFFFF) + 1;
      const uint32_t dx = w[8] & 0x3FFF, dy = (w[8] >> 16) & 0x3FFF, dz = w[9] & 0xFFF, dp = ((w[9] >> 16) & 0x3FFF) + 1;
      const uint64_t ds = (w[10] & 0xFFFFFFF) + 1;
      const uint32_t width = w[11] & 0x3FFF, height = (w[11] >> 16) & 0x3FFF, depth = w[12] & 0xFFF;
      for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x)
            move(dst + ((dz + z) * ds + uint64_t{dy + y} * dp + dx + x) * bpe, src + ((sz + z) * ss + uint64_t{sy + y} * sp + sx + x) * bpe, bpe);
      return 13;
    }
    if (sub == 5 && left >= 14) {
      const ModelSurface* s = find(w[1] | uint64_t{w[2]} << 32);
      if (s == nullptr) { error("sub-window: no surface"); return 14; }
      const uint32_t bpe = 1u << (w[6] & 7);
      if (bpe != s->bpe) error("sub-window: element size");
      check_tiling7(*s, w[6]);
      check_size(*s, (((w[4] >> 16) & 0xFFF) + 1) * 8, 0, (w[5] & 0x3FFFFF) + 1);
      const bool to_linear = (w[0] >> 31) != 0;
      const uint32_t tx = w[3] & 0x3FFF, ty = (w[3] >> 16) & 0x3FFF, tz = w[4] & 0xFFF;
      const uint64_t lin = w[7] | uint64_t{w[8]} << 32;
      const uint32_t lx = w[9] & 0x3FFF, ly = (w[9] >> 16) & 0x3FFF, lz = w[10] & 0xFFF, lp = ((w[10] >> 16) & 0x3FFF) + 1;
      const uint64_t ls = (w[11] & 0xFFFFFFF) + 1;
      const uint32_t width = w[12] & 0x3FFF, height = (w[12] >> 16) & 0x3FFF, depth = w[13] & 0xFFF;
      for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const uint64_t t = tiled(*s, tx + x, ty + y, tz + z);
            const uint64_t l = lin + ((lz + z) * ls + uint64_t{ly + y} * lp + lx + x) * bpe;
            if (to_linear) move(l, t, bpe); else move(t, l, bpe);
          }
      return 14;
    }
    if (sub == 6 && left >= 15) {
      const ModelSurface* s = find(w[1] | uint64_t{w[2]} << 32);
      const ModelSurface* d = find(w[7] | uint64_t{w[8]} << 32);
      if (s == nullptr || d == nullptr) { error("tile-to-tile: no surface"); return 15; }
      const uint32_t bpe = 1u << (w[6] & 7);
      if (bpe != s->bpe || bpe != d->bpe || (w[12] & 7) != 0) error("tile-to-tile: element size");
      check_tiling7(*s, w[6]);
      check_tiling7(*d, w[12]);
      check_size(*s, (((w[4] >> 16) & 0xFFF) + 1) * 8, 0, (w[5] & 0x3FFFFF) + 1);
      check_size(*d, (((w[10] >> 16) & 0xFFF) + 1) * 8, 0, (w[11] & 0x3FFFFF) + 1);
      const uint32_t sx = w[3] & 0x3FFF, sy = (w[3] >> 16) & 0x3FFF, sz = w[4] & 0xFFF;
      const uint32_t dx = w[9] & 0x3FFF, dy = (w[9] >> 16) & 0x3FFF, dz = w[10] & 0xFFF;
      const uint32_t width = w[13] & 0x3FFF, height = (w[13] >> 16) & 0x3FFF, depth = w[14] & 0xFFF;
      for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) move(tiled(*d, dx + x, dy + y, dz + z), tiled(*s, sx + x, sy + y, sz + z), bpe);
      return 15;
    }
    return 0;
  }
};

constexpr uint32_t ramcfg(uint32_t columns) { return columns << 6; }

AmdSiSurfaceLayout chip_layout(Chip chip) {
  const ChipInfo& info = chip_info(chip);
  const TileModes tiles = resolve_tile_modes(tile_mode_table(chip), ramcfg(1));
  return AmdSiSurfaceLayout(info.generation, tiles, 64u << row_tile_split_code(ramcfg(1)), info.geometry.tile_pipes);
}

uint32_t pattern(uint64_t byte) { return static_cast<uint32_t>((byte * 2654435761u) >> 7) & 0xFF; }

// Round trips on one chip: a linear source box goes into a tiled level, back out into a second linear surface, and across into a
// second tiled level; every element is checked through the element addresses, and every element outside the rectangle keeps its value.
void round_trip(Chip chip, bool tiled_2d, uint32_t bpe, DmaExtent extent) {
  const Generation g = gen_of(chip);
  const AmdSiSurfaceLayout layouts = chip_layout(chip);
  SurfaceDesc desc;
  desc.width = 100;
  desc.height = 60;
  desc.array_layers = 2;
  desc.bits_per_element = bpe * 8;
  desc.tile_index = default_tile_index(g, tiled_2d, false, bpe * 8);
  const Optional<SurfaceLayout> layout = layouts.layout(desc);
  CHECK(layout.has_value());
  if (!layout) return;
  const LevelLayout& level = layout->levels[0];
  const uint64_t align = layout->base_alignment < 256 ? 256 : layout->base_alignment;
  const uint64_t t1 = (0x100000 + align - 1) / align * align;
  const uint64_t t2 = (t1 + layout->total_bytes + 0x10000 + align - 1) / align * align;
  const uint64_t memory = t2 + layout->total_bytes + 0x10000;

  Model model(g, memory);
  model.surfaces.push_back(ModelSurface{t1, level, bpe});
  model.surfaces.push_back(ModelSurface{t2, level, bpe});
  const DmaLinearSurface src = linear_surface(0x10000, 120, 120 * 70, 120 * 70 * 2 * bpe);
  const DmaLinearSurface back = linear_surface(0x80000, 120, 120 * 70, 120 * 70 * 2 * bpe);
  for (uint64_t i = 0; i < src.size; ++i) model.memory[src.address + i] = static_cast<uint8_t>(pattern(i));
  for (uint64_t i = 0; i < layout->total_bytes; ++i) {
    model.memory[t1 + i] = 0xEE;
    model.memory[t2 + i] = 0xDD;
  }
  const DmaTiledSurface tiled1 = dma_tiled_level(t1, level);
  const DmaTiledSurface tiled2 = dma_tiled_level(t2, level);
  const DmaPoint src_at{4, 3, 0};
  const DmaPoint tiled_at{8, 8, 0};
  const DmaPoint tiled2_at{16, 0, 0};

  std::vector<uint32_t> buffer(256, 0);
  AmdSiDmaWriter w(g, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  dma_copy_tiled_subwindow(w, chip, bpe, DmaTiledDirection::LinearToTiled, tiled1, tiled_at, src, src_at, extent);
  dma_copy_tiled_subwindow(w, chip, bpe, DmaTiledDirection::TiledToLinear, tiled1, tiled_at, back, src_at, extent);
  dma_copy_tiled_to_tiled(w, chip, bpe, tiled2, tiled2_at, tiled1, tiled_at, extent);
  CHECK(w.ok());
  if (!w.ok()) {
    printf("  chip %s, 2D %d, bpe %u\n", chip_info(chip).name, tiled_2d ? 1 : 0, bpe);
    return;
  }
  model.run(Words(buffer.begin(), buffer.begin() + w.position()));
  CHECK_EQ(model.errors, 0);

  int bad = 0;
  for (uint32_t z = 0; z < level.slices; ++z) {
    for (uint32_t y = 0; y < level.height; ++y) {
      for (uint32_t x = 0; x < level.pitch; ++x) {
        const bool in1 = z >= tiled_at.z && z < tiled_at.z + extent.depth && y >= tiled_at.y && y < tiled_at.y + extent.height &&
                         x >= tiled_at.x && x < tiled_at.x + extent.width;
        const bool in2 = z >= tiled2_at.z && z < tiled2_at.z + extent.depth && y >= tiled2_at.y && y < tiled2_at.y + extent.height &&
                         x >= tiled2_at.x && x < tiled2_at.x + extent.width;
        const uint64_t a1 = model.tiled(model.surfaces[0], x, y, z);
        const uint64_t a2 = model.tiled(model.surfaces[1], x, y, z);
        for (uint32_t b = 0; b < bpe; ++b) {
          uint8_t want1 = 0xEE;
          if (in1) {
            const uint64_t l = (uint64_t{src_at.z + z - tiled_at.z} * src.slice_pitch + uint64_t{src_at.y + y - tiled_at.y} * src.pitch +
                                src_at.x + x - tiled_at.x) * bpe + b;
            want1 = static_cast<uint8_t>(pattern(l));
          }
          uint8_t want2 = 0xDD;
          if (in2) {
            const uint64_t l = (uint64_t{src_at.z + z - tiled2_at.z} * src.slice_pitch + uint64_t{src_at.y + y - tiled2_at.y} * src.pitch +
                                src_at.x + x - tiled2_at.x) * bpe + b;
            want2 = static_cast<uint8_t>(pattern(l));
          }
          bad += model.memory[a1 + b] != want1;
          bad += model.memory[a2 + b] != want2;
        }
      }
    }
  }
  // The linear copy back holds the box and nothing else.
  for (uint64_t i = 0; i < back.size; ++i) {
    const uint64_t e = i / bpe;
    const uint32_t z = static_cast<uint32_t>(e / back.slice_pitch), y = static_cast<uint32_t>(e % back.slice_pitch / back.pitch),
                   x = static_cast<uint32_t>(e % back.pitch);
    const bool in = z >= src_at.z && z < src_at.z + extent.depth && y >= src_at.y && y < src_at.y + extent.height && x >= src_at.x &&
                    x < src_at.x + extent.width;
    bad += model.memory[back.address + i] != (in ? static_cast<uint8_t>(pattern(i)) : 0);
  }
  if (bad != 0) {
    printf("FAILED round trip: chip %s, 2D %d, bpe %u: %d bytes wrong\n", chip_info(chip).name, tiled_2d ? 1 : 0, bpe, bad);
    ++g_failed;
  }
}

void test_model_round_trips() {
  for (const Chip chip : {Chip::CapeVerde, Chip::Tahiti, Chip::Bonaire, Chip::Hawaii, Chip::Kabini}) {
    for (const bool tiled_2d : {false, true}) {
      for (const uint32_t bpe : {1u, 2u, 4u, 8u, 16u}) {
        round_trip(chip, tiled_2d, bpe, DmaExtent{40, 24, 2});
        round_trip(chip, tiled_2d, bpe, DmaExtent{64, 48, 1});
      }
    }
  }
}

// The width-defect split moves the same elements as one packet would: a 1024-wide copy at 16 bytes per element through the model.
void test_model_width_defect() {
  const Chip chip = Chip::Pitcairn;
  const AmdSiSurfaceLayout layouts = chip_layout(chip);
  SurfaceDesc desc;
  desc.width = 1024;
  desc.height = 8;
  desc.bits_per_element = 128;
  desc.tile_index = default_tile_index(Generation::Gfx6, true, false, 128);
  const Optional<SurfaceLayout> layout = layouts.layout(desc);
  CHECK(layout.has_value());
  if (!layout) return;
  const LevelLayout& level = layout->levels[0];
  const uint64_t align = layout->base_alignment < 256 ? 256 : layout->base_alignment;
  const uint64_t t1 = (0x400000 + align - 1) / align * align;
  Model model(Generation::Gfx6, t1 + layout->total_bytes);
  model.surfaces.push_back(ModelSurface{t1, level, 16});
  const DmaLinearSurface src = linear_surface(0x10000, 1024, 1024 * 8, 1024 * 8 * 16);
  for (uint64_t i = 0; i < src.size; ++i) model.memory[src.address + i] = static_cast<uint8_t>(pattern(i));
  std::vector<uint32_t> buffer(64, 0);
  AmdSiDmaWriter w(Generation::Gfx6, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  dma_copy_tiled_subwindow(w, chip, 16, DmaTiledDirection::LinearToTiled, dma_tiled_level(t1, level), DmaPoint{}, src, DmaPoint{},
                           DmaExtent{1024, 8, 1});
  CHECK(w.ok());
  CHECK_EQ(w.position(), 24);
  model.run(Words(buffer.begin(), buffer.begin() + w.position()));
  CHECK_EQ(model.errors, 0);
  int bad = 0;
  for (uint32_t y = 0; y < 8; ++y) {
    for (uint32_t x = 0; x < 1024; ++x) {
      const uint64_t a = model.tiled(model.surfaces[0], x, y, 0);
      for (uint32_t b = 0; b < 16; ++b) bad += model.memory[a + b] != static_cast<uint8_t>(pattern((uint64_t{y} * 1024 + x) * 16 + b));
    }
  }
  CHECK_EQ(bad, 0);
}

}  // namespace

int main() {
  test_codes_and_helpers();
  test_gfx6_words();
  test_gfx7_words();
  test_gfx6_refusals();
  test_gfx7_refusals();
  test_model_round_trips();
  test_model_width_defect();
  if (g_failed != 0) {
    printf("AmdSiDmaSubwindowTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiDmaSubwindowTest: all passed\n");
  return 0;
}
