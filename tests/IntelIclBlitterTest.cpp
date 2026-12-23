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

// The Gen11 blitter (docs/Hardware/Intel/Gen11IceLake.md 11.8 and the Blitter companion): the exact dwords of every encoder, their
// argument checks (nothing written on a refusal, a full writer), the generic header builder for all 25 XY_* commands, and the copy and
// fill rules: fast copy against XY_SRC_COPY_BLT, Wa_1209644611, Tile-X, BCS_SWCTRL with MI_FLUSH_DW around it, 16384-pixel chunks
// with their re-based addresses, the flushes between fast copies, overlap, and wide pixels.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclBlitter.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

static uint32_t g_space[4096];

static IntelMemCommandWriter writer(uint32_t size = 4096) {
  for (uint32_t& d : g_space) d = 0xDEADBEEF;
  return IntelMemCommandWriter{ArrayView<uint32_t>(g_space, size)};
}

static BltSurface linear(uint64_t address, int32_t pitch) { return BltSurface{address, pitch, BltTiling::Linear}; }

static void test_color_blt() {
  IntelIclBlitter b;
  IntelMemCommandWriter w = writer();
  Br13 br;
  br.depth = BltDepth::Bpp32;
  br.rop = 0xF0;
  CHECK(b.xy_color_blt(w, BltSurface{0x100000, 4096, BltTiling::TileX}, BltRect{1, 2, 33, 18}, br, 0x11223344) == MemStatus::Ok);
  CHECK(w.count() == 7);
  // header | write mask | destination tiled | length 5 (11.8 table).
  CHECK(g_space[0] == (0x54000000u | 0x300000u | (1u << 11) | 5u));
  CHECK(g_space[1] == ((3u << 24) | (0xF0u << 16) | 1024u));   // tiled pitch in dwords
  CHECK(g_space[2] == ((2u << 16) | 1u) && g_space[3] == ((18u << 16) | 33u));
  CHECK(g_space[4] == 0x100000 && g_space[5] == 0 && g_space[6] == 0x11223344);
  // 16 bpp: no write mask; negative destination coordinates are allowed (clipped by the engine).
  IntelMemCommandWriter w2 = writer();
  br.depth = BltDepth::Rgb565;
  CHECK(b.xy_color_blt(w2, linear(0x2000, 256), BltRect{-4, -1, 8, 8}, br, 0x1234) == MemStatus::Ok);
  CHECK(g_space[0] == (0x54000000u | 5u) && g_space[1] == ((1u << 24) | (0xF0u << 16) | 256u));
  CHECK(g_space[2] == ((0xFFFFu << 16) | 0xFFFCu));
  // Refusals: empty rectangle, coordinate beyond 16 bits, misaligned linear and tiled bases, pitch 32768, odd pitch, tiled pitch not a
  // whole tile, Yf (fast copy only), a full writer.
  IntelMemCommandWriter w3 = writer();
  CHECK(b.xy_color_blt(w3, linear(0x2000, 256), BltRect{4, 4, 4, 8}, br, 0) == MemStatus::BadArgument);
  CHECK(b.xy_color_blt(w3, linear(0x2000, 256), BltRect{0, 0, 32768, 8}, br, 0) == MemStatus::BadArgument);
  CHECK(b.xy_color_blt(w3, linear(0x2020, 256), BltRect{0, 0, 8, 8}, br, 0) == MemStatus::BadArgument);
  CHECK(b.xy_color_blt(w3, BltSurface{0x2040, 512, BltTiling::TileX}, BltRect{0, 0, 8, 8}, br, 0) == MemStatus::BadArgument);
  CHECK(b.xy_color_blt(w3, linear(0x2000, 32768), BltRect{0, 0, 8, 8}, br, 0) == MemStatus::BadArgument);
  CHECK(b.xy_color_blt(w3, linear(0x2000, 258), BltRect{0, 0, 8, 8}, br, 0) == MemStatus::BadArgument);
  CHECK(b.xy_color_blt(w3, BltSurface{0x2000, 640, BltTiling::TileX}, BltRect{0, 0, 8, 8}, br, 0) == MemStatus::BadArgument);
  CHECK(b.xy_color_blt(w3, BltSurface{0x2000, 512, BltTiling::TileYf}, BltRect{0, 0, 8, 8}, br, 0) == MemStatus::Unsupported);
  CHECK(w3.count() == 0 && w3.ok());
  IntelMemCommandWriter full = writer(6);
  CHECK(b.xy_color_blt(full, linear(0x2000, 256), BltRect{0, 0, 8, 8}, br, 0) == MemStatus::NoSpace);
  CHECK(full.count() == 0 && !full.ok() && g_space[0] == 0xDEADBEEF);
  // A negative linear pitch is encoded as a signed 16-bit value.
  IntelMemCommandWriter w4 = writer();
  CHECK(b.xy_color_blt(w4, linear(0x2000, -256), BltRect{0, 0, 8, 8}, br, 0) == MemStatus::Ok);
  CHECK((g_space[1] & 0xFFFFu) == 0xFF00u);
  // Addresses beyond the platform's PPGTT (36 bits on Elkhart/Jasper Lake).
  IntelIclBlitter ehl(36);
  CHECK(ehl.xy_color_blt(w4, linear(1ull << 36, 256), BltRect{0, 0, 8, 8}, br, 0) == MemStatus::BadArgument);
}

static void test_src_copy_blt() {
  IntelIclBlitter b;
  IntelMemCommandWriter w = writer();
  Br13 br;
  CHECK(b.xy_src_copy_blt(w, BltSurface{0x10000, 512, BltTiling::TileY}, BltRect{0, 0, 64, 32}, linear(0x123456789040ull, 1024),
                          BltPoint{3, 5}, br) == MemStatus::Ok);
  CHECK(w.count() == 10);
  CHECK(g_space[0] == (0x54C00000u | 0x300000u | (1u << 11) | 8u));   // destination tiled only
  CHECK(g_space[1] == ((3u << 24) | (0xCCu << 16) | 128u));
  CHECK(g_space[3] == ((32u << 16) | 64u) && g_space[4] == 0x10000 && g_space[5] == 0);
  CHECK(g_space[6] == ((5u << 16) | 3u) && g_space[7] == 1024u && g_space[8] == 0x56789040u && g_space[9] == 0x1234u);
  // Source tiled bit.
  IntelMemCommandWriter w2 = writer();
  CHECK(b.xy_src_copy_blt(w2, linear(0x1000, 64), BltRect{0, 0, 4, 4}, BltSurface{0x4000, 512, BltTiling::TileX}, BltPoint{}, br) ==
        MemStatus::Ok);
  CHECK(g_space[0] == (0x54C00000u | 0x300000u | (1u << 15) | 8u) && g_space[7] == 128u);
  // A ROP that uses the pattern, a solid pattern, a negative source coordinate.
  IntelMemCommandWriter w3 = writer();
  br.rop = 0xF0;
  CHECK(b.xy_src_copy_blt(w3, linear(0x1000, 64), BltRect{0, 0, 4, 4}, linear(0x2000, 64), BltPoint{}, br) == MemStatus::BadArgument);
  br.rop = 0xCC;
  br.solid_pattern = true;
  CHECK(b.xy_src_copy_blt(w3, linear(0x1000, 64), BltRect{0, 0, 4, 4}, linear(0x2000, 64), BltPoint{}, br) == MemStatus::BadArgument);
  br.solid_pattern = false;
  CHECK(b.xy_src_copy_blt(w3, linear(0x1000, 64), BltRect{0, 0, 4, 4}, linear(0x2000, 64), BltPoint{-1, 0}, br) == MemStatus::BadArgument);
  CHECK(w3.count() == 0);
  // Chroma: 12 dwords, the range mode in bits 19:17, BR18/BR19; a reserved mode and transparency bits refused.
  IntelMemCommandWriter w4 = writer();
  CHECK(b.xy_src_copy_chroma_blt(w4, linear(0x1000, 64), BltRect{0, 0, 4, 4}, linear(0x2000, 64), BltPoint{1, 1}, br,
                                 ChromaRange::DestinationRgbInside, 0x101010, 0x202020) == MemStatus::Ok);
  CHECK(w4.count() == 12 && g_space[0] == (0x5CC00000u | 0x300000u | (7u << 17) | 10u));
  CHECK(g_space[10] == 0x101010 && g_space[11] == 0x202020);
  CHECK(b.xy_src_copy_chroma_blt(w4, linear(0x1000, 64), BltRect{0, 0, 4, 4}, linear(0x2000, 64), BltPoint{}, br,
                                 static_cast<ChromaRange>(2), 0, 0) == MemStatus::BadArgument);
  br.mono_source_transparent = true;
  CHECK(b.xy_src_copy_chroma_blt(w4, linear(0x1000, 64), BltRect{0, 0, 4, 4}, linear(0x2000, 64), BltPoint{}, br, ChromaRange::Off, 0,
                                 0) == MemStatus::BadArgument);
  CHECK(w4.count() == 12);
}

static void test_setup_and_text() {
  IntelIclBlitter b;
  IntelMemCommandWriter w = writer();
  Br13 br;
  br.depth = BltDepth::Bpp8;
  br.rop = 0xF0;
  br.clip = true;
  br.solid_pattern = true;
  CHECK(b.xy_setup_blt(w, linear(0x3000, 128), BltRect{0, 0, 100, 50}, br, 0xAA, 0x55, 0x9000) == MemStatus::Ok);
  CHECK(w.count() == 10 && g_space[0] == (0x40400000u | 8u));
  CHECK(g_space[1] == ((1u << 31) | (1u << 30) | (0xF0u << 16) | 128u));
  CHECK(g_space[6] == 0xAA && g_space[7] == 0x55 && g_space[8] == 0x9000 && g_space[9] == 0);
  // The colour pattern alignment follows the depth (64/128/256 bytes); clip coordinates are positive.
  br.depth = BltDepth::Bpp32;
  CHECK(b.xy_setup_blt(w, linear(0x3000, 128), BltRect{0, 0, 100, 50}, br, 0, 0, 0x9080) == MemStatus::BadArgument);
  CHECK(b.xy_setup_blt(w, linear(0x3000, 128), BltRect{-1, 0, 100, 50}, br, 0, 0, 0x9000) == MemStatus::BadArgument);
  CHECK(b.xy_setup_mono_pattern_sl_blt(w, linear(0x3000, 128), BltRect{0, 0, 8, 8}, br, 1, 2, 0x0123456789ABCDEFull) == MemStatus::Ok);
  CHECK(g_space[10] == (0x44400000u | 0x300000u | 8u) && g_space[18] == 0x89ABCDEFu && g_space[19] == 0x01234567u);
  CHECK(b.xy_setup_clip_blt(w, BltRect{1, 2, 3, 4}) == MemStatus::Ok);
  CHECK(g_space[20] == (0x40C00000u | 1u) && g_space[21] == ((2u << 16) | 1u) && g_space[22] == ((4u << 16) | 3u));
  CHECK(b.xy_text_blt(w, BltRect{0, 0, 8, 16}, 0x4000, true) == MemStatus::Ok);
  CHECK(g_space[23] == (0x49800000u | (1u << 16) | 3u) && g_space[26] == 0x4000);
  CHECK(b.xy_text_blt(w, BltRect{0, 0, 8, 16}, 0x4010, false) == MemStatus::BadArgument);
  // Immediate text: an odd count padded to even with a zero dword.
  const uint32_t bits[3] = {0x11, 0x22, 0x33};
  const uint64_t before = w.count();
  CHECK(b.xy_text_immediate_blt(w, BltRect{0, 0, 8, 8}, ArrayView<const uint32_t>(bits)) == MemStatus::Ok);
  CHECK(w.count() - before == 3 + 4);
  CHECK(g_space[before] == (0x4C400000u | (1u + 4u)) && g_space[before + 5] == 0x33 && g_space[before + 6] == 0);
  uint32_t many[33] = {};
  CHECK(b.xy_text_immediate_blt(w, BltRect{0, 0, 8, 8}, ArrayView<const uint32_t>(many)) == MemStatus::BadArgument);
}

static void test_fast_copy() {
  IntelIclBlitter b;
  IntelMemCommandWriter w = writer();
  CHECK(b.xy_fast_copy_blt(w, BltSurface{0x100000, 512, BltTiling::TileY}, BltRect{16, 0, 80, 64}, linear(0x200000, 1024), BltPoint{4, 2},
                           FastDepth::Bpp32) == MemStatus::Ok);
  CHECK(w.count() == 10);
  CHECK(g_space[0] == (0x50800000u | (0u << 20) | (2u << 13) | 8u));
  CHECK(g_space[1] == ((3u << 24) | 128u));   // tiled pitch in dwords, no ROP
  CHECK(g_space[2] == 16u && g_space[3] == ((64u << 16) | 80u) && g_space[6] == ((2u << 16) | 4u) && g_space[7] == 1024u);
  // Yf: tiling value 2 with the DW1 type bits; 64 KiB tiling value 3; 64/128 bpp only with 64 KiB tiling.
  IntelMemCommandWriter w2 = writer();
  CHECK(b.xy_fast_copy_blt(w2, BltSurface{0x100000, 512, BltTiling::TileYf}, BltRect{0, 0, 16, 16}, BltSurface{0x300000, 1024, BltTiling::Tile64},
                           BltPoint{}, FastDepth::Bpp64) == MemStatus::Ok);
  CHECK(g_space[0] == (0x50800000u | (3u << 20) | (2u << 13) | 8u) && g_space[1] == ((1u << 30) | (4u << 24) | 128u));
  CHECK(b.xy_fast_copy_blt(w2, linear(0x100000, 512), BltRect{0, 0, 16, 16}, linear(0x300000, 512), BltPoint{}, FastDepth::Bpp128) ==
        MemStatus::Unsupported);
  // Rows on 16 bytes, linear pitch multiple of 16 (64 with a tiled side), 64-byte aligned addresses, positive pitch, reserved depth 2,
  // negative destination (no clipping).
  CHECK(b.xy_fast_copy_blt(w2, linear(0x100000, 512), BltRect{1, 0, 16, 16}, linear(0x300000, 512), BltPoint{}, FastDepth::Bpp32) ==
        MemStatus::BadArgument);
  CHECK(b.xy_fast_copy_blt(w2, linear(0x100000, 520), BltRect{0, 0, 16, 16}, linear(0x300000, 512), BltPoint{}, FastDepth::Bpp32) ==
        MemStatus::BadArgument);
  CHECK(b.xy_fast_copy_blt(w2, linear(0x100000, 528), BltRect{0, 0, 16, 16}, linear(0x300000, 512), BltPoint{}, FastDepth::Bpp32) ==
        MemStatus::Ok);
  CHECK(b.xy_fast_copy_blt(w2, linear(0x100000, 528), BltRect{0, 0, 16, 16}, BltSurface{0x300000, 512, BltTiling::TileY}, BltPoint{},
                           FastDepth::Bpp32) == MemStatus::BadArgument);
  CHECK(b.xy_fast_copy_blt(w2, linear(0x100020, 512), BltRect{0, 0, 16, 16}, linear(0x300000, 512), BltPoint{}, FastDepth::Bpp32) ==
        MemStatus::BadArgument);
  CHECK(b.xy_fast_copy_blt(w2, linear(0x100000, -512), BltRect{0, 0, 16, 16}, linear(0x300000, 512), BltPoint{}, FastDepth::Bpp32) ==
        MemStatus::BadArgument);
  CHECK(b.xy_fast_copy_blt(w2, linear(0x100000, 512), BltRect{0, 0, 16, 16}, linear(0x300000, 512), BltPoint{}, static_cast<FastDepth>(2)) ==
        MemStatus::BadArgument);
  CHECK(b.xy_fast_copy_blt(w2, linear(0x100000, 512), BltRect{-4, 0, 16, 16}, linear(0x300000, 512), BltPoint{}, FastDepth::Bpp32) ==
        MemStatus::BadArgument);
  CHECK(w2.count() == 20);
}

static void test_full_mono_pattern_and_fixed() {
  IntelIclBlitter b;
  IntelMemCommandWriter w = writer();
  Br13 br;
  br.rop = 0xF0;
  br.mono_pattern_transparent = true;
  CHECK(b.xy_full_mono_pattern_blt(w, linear(0x1000, 256), BltRect{0, 0, 8, 8}, BltSurface{0x4000, 512, BltTiling::TileX}, BltPoint{2, 3}, br,
                                   BltPoint{5, 6}, 0x10, 0x20, 0x1122334455667788ull) == MemStatus::Ok);
  CHECK(w.count() == 14);
  CHECK(g_space[0] == (0x55C00000u | 0x300000u | (1u << 15) | (5u << 12) | (6u << 8) | 0x0Cu));
  CHECK(g_space[1] == ((1u << 28) | (3u << 24) | (0xF0u << 16) | 256u));
  CHECK(g_space[6] == 128u && g_space[7] == ((3u << 16) | 2u));   // pitch before the coordinates
  CHECK(g_space[10] == 0x10 && g_space[11] == 0x20 && g_space[12] == 0x55667788u && g_space[13] == 0x11223344u);
  CHECK(b.xy_full_mono_pattern_blt(w, linear(0x1000, 256), BltRect{0, 0, 8, 8}, linear(0x4000, 256), BltPoint{}, br, BltPoint{8, 0}, 0, 0, 0) ==
        MemStatus::BadArgument);
  CHECK(b.xy_mono_pat_fixed_blt(w, BltSurface{0x8000, 512, BltTiling::TileX}, BltRect{0, 0, 8, 8}, br, FixedPattern::WalkingZero,
                                BltPoint{1, 2}, 3, 4) == MemStatus::Ok);
  CHECK(g_space[14] == (0x56400000u | 0x300000u | (11u << 15) | (1u << 12) | (1u << 11) | (2u << 8) | 6u));
  CHECK(g_space[20] == 3 && g_space[21] == 4 && w.count() == 22);
  CHECK(b.xy_mono_pat_fixed_blt(w, linear(0x8000, 256), BltRect{0, 0, 8, 8}, br, static_cast<FixedPattern>(6), BltPoint{}, 0, 0) ==
        MemStatus::BadArgument);
  CHECK(b.xy_mono_pat_fixed_blt(w, linear(0x8000, 256), BltRect{0, 0, 8, 8}, br, static_cast<FixedPattern>(12), BltPoint{}, 0, 0) ==
        MemStatus::BadArgument);
}

static void test_generic_command() {
  IntelIclBlitter b;
  // Every command of section 3 builds with its own length.
  for (const blt::BltInfo& c : blt::kCommands) {
    IntelMemCommandWriter w = writer();
    uint32_t body[16] = {};
    const uint32_t n = c.length - 1 + (c.immediate ? 2 : 0);
    CHECK(b.xy_command(w, c.opcode, 0, ArrayView<const uint32_t>(body, n)) == MemStatus::Ok);
    CHECK(w.count() == n + 1);
    CHECK((g_space[0] >> 29) == 2 && ((g_space[0] >> 22) & 0x7F) == c.opcode);
    CHECK((g_space[0] & 0xFF) == c.dword_length + (c.immediate ? 2u : 0u));
    // A body of the wrong size.
    IntelMemCommandWriter w2 = writer();
    if (!c.immediate) {
      CHECK(b.xy_command(w2, c.opcode, 0, ArrayView<const uint32_t>(body, c.length)) == MemStatus::BadArgument);
    }
    CHECK(b.xy_command(w2, c.opcode, 0, ArrayView<const uint32_t>(body, c.length - 2)) == MemStatus::BadArgument);
    CHECK(w2.count() == 0);
  }
  IntelMemCommandWriter w = writer();
  uint32_t body[4] = {};
  CHECK(b.xy_command(w, 0x7F, 0, ArrayView<const uint32_t>(body, 1)) == MemStatus::BadArgument);   // unknown opcode
  CHECK(b.xy_command(w, blt::xy_pixel_blt::kOpcode, 0xFF, ArrayView<const uint32_t>(body, 1)) == MemStatus::BadArgument);   // length bits
  CHECK(b.xy_command(w, blt::xy_text_immediate_blt::kOpcode, 0, ArrayView<const uint32_t>(body, 3)) == MemStatus::BadArgument);   // odd n
  CHECK(b.xy_command(w, blt::xy_pixel_blt::kOpcode, 1u << 11, ArrayView<const uint32_t>(body, 1)) == MemStatus::Ok);
  CHECK(g_space[0] == (0x49000000u | (1u << 11)));
}

// Walks a stream and counts commands by kind; checks every header's length.
struct Counts {
  uint32_t fast = 0, src = 0, color = 0, flush = 0, lri = 0, other = 0;
  uint32_t swctrl = 0xFFFFFFFF;
  bool lengths_ok = true;
};
static Counts walk(uint64_t count) {
  Counts c;
  uint64_t i = 0;
  while (i < count) {
    const uint32_t h = g_space[i];
    uint32_t len = 1;
    if ((h >> 29) == 2) {
      len = (h & 0xFF) + 2;
      const uint32_t op = (h >> 22) & 0x7F;
      if (op == 0x42) ++c.fast;
      else if (op == 0x53) ++c.src;
      else if (op == 0x50) ++c.color;
      else ++c.other;
    } else if ((h >> 23) == (0x13000000u >> 23)) {
      len = (h & 0x3F) + 2;
      ++c.flush;
    } else if ((h >> 23) == (0x11000000u >> 23)) {
      len = (h & 0xFF) + 2;
      ++c.lri;
      if (g_space[i + 1] == 0x22200) c.swctrl = g_space[i + 2];
    } else {
      c.lengths_ok = false;
      return c;
    }
    i += len;
  }
  c.lengths_ok = i == count;
  return c;
}

static void test_copy_rules() {
  IntelIclBlitter b;
  // Linear to linear, aligned: one fast copy, no BCS_SWCTRL.
  {
    IntelMemCommandWriter w = writer();
    BltPlan plan;
    BltCopy r{linear(0x100000, 4096), linear(0x800000, 4096), 4, 0, 0, 0, 0, 256, 64};
    CHECK(b.copy(w, r, &plan) == MemStatus::Ok);
    const Counts c = walk(w.count());
    CHECK(c.lengths_ok && c.fast == 1 && c.src == 0 && c.lri == 0 && plan.fast_copies == 1 && !plan.swctrl_written);
  }
  // Wa_1209644611: 3 and 7 rows avoid fast copy; 4 and 11 rows do not.
  for (uint32_t h : {3u, 7u}) {
    b.reset_stream();
    IntelMemCommandWriter w = writer();
    BltCopy r{linear(0x100000, 4096), linear(0x800000, 4096), 4, 0, 0, 0, 0, 16, h};
    CHECK(b.copy(w, r) == MemStatus::Ok);
    const Counts c = walk(w.count());
    CHECK(c.fast == 0 && c.src == 1);
  }
  for (uint32_t h : {4u, 11u}) {
    b.reset_stream();
    IntelMemCommandWriter w = writer();
    BltCopy r{linear(0x100000, 4096), linear(0x800000, 4096), 4, 0, 0, 0, 0, 16, h};
    CHECK(b.copy(w, r) == MemStatus::Ok);
    CHECK(walk(w.count()).fast == 1);
  }
  // Yf destination with 3 rows: fast copy only, split into 2 + 1 with a flush between (same destination).
  {
    b.reset_stream();
    IntelMemCommandWriter w = writer();
    BltPlan plan;
    BltCopy r{BltSurface{0x100000, 512, BltTiling::TileYf}, linear(0x800000, 512), 4, 0, 0, 0, 0, 16, 3};
    CHECK(b.copy(w, r, &plan) == MemStatus::Ok);
    const Counts c = walk(w.count());
    CHECK(c.fast == 2 && c.flush == 1 && plan.flushes == 1);
    CHECK(((g_space[3] >> 16) & 0xFFFF) == 2);   // first command rows 0..2
  }
  // Tile-X goes through XY_SRC_COPY_BLT with BCS_SWCTRL cleared, flushed before and after the register write.
  {
    b.reset_stream();
    IntelMemCommandWriter w = writer();
    BltPlan plan;
    BltCopy r{BltSurface{0x100000, 4096, BltTiling::TileX}, linear(0x800000, 4096), 4, 0, 0, 0, 0, 64, 64};
    CHECK(b.copy(w, r, &plan) == MemStatus::Ok);
    const Counts c = walk(w.count());
    CHECK(c.lengths_ok && c.fast == 0 && c.src == 1 && c.flush == 2 && c.lri == 1 && c.swctrl == 0x00030000u && plan.swctrl_written);
    CHECK((g_space[0] >> 23) == (0x13000000u >> 23) && (g_space[4] >> 23) == (0x11000000u >> 23) && (g_space[7] >> 23) == (0x13000000u >> 23));
  }
  // Tile-Y destination with Wa_1209644611: XY_SRC_COPY_BLT with the destination Y bit.
  {
    b.reset_stream();
    IntelMemCommandWriter w = writer();
    BltCopy r{BltSurface{0x100000, 512, BltTiling::TileY}, BltSurface{0x200000, 512, BltTiling::TileY}, 4, 0, 0, 0, 0, 32, 3};
    CHECK(b.copy(w, r) == MemStatus::Ok);
    const Counts c = walk(w.count());
    CHECK(c.src == 1 && c.swctrl == (0x00030000u | 3u));
  }
  // Large copy: 16384-pixel chunks; each chunk's address re-based so coordinates stay small.
  {
    b.reset_stream();
    IntelMemCommandWriter w = writer();
    BltCopy r{linear(0x10000000, 20480), linear(0x40000000, 20480), 1, 0, 0, 0, 0, 20000, 20000};
    BltPlan plan;
    CHECK(b.copy(w, r, &plan) == MemStatus::Ok);
    const Counts c = walk(w.count());
    CHECK(c.lengths_ok && c.fast == 4 && plan.fast_copies == 4);
    // Fast copies to the same destination get a flush between them (5.6).
    CHECK(c.flush == 3);
    // The second command (after the first fast copy and a flush): x 16384 re-based into the address, coordinates 0.
    const uint64_t i = 10 + 4;
    CHECK((g_space[i] >> 22 & 0x7F) == 0x42 && g_space[i + 2] == 0 && g_space[i + 4] == 0x10000000u + 16384u);
  }
  // 8 bytes per pixel through XY_SRC_COPY_BLT as twice the 32-bpp pixels (Tile-X source).
  {
    b.reset_stream();
    IntelMemCommandWriter w = writer();
    BltCopy r{linear(0x100000, 4096), BltSurface{0x200000, 4096, BltTiling::TileX}, 8, 2, 0, 0, 0, 10, 4};
    CHECK(b.copy(w, r) == MemStatus::Ok);
    const uint64_t at = 4 + 3 + 4;
    CHECK((g_space[at] >> 22 & 0x7F) == 0x53 && g_space[at + 2] == 4u && (g_space[at + 3] & 0xFFFF) == 24u);
  }
  // 16 bytes per pixel with 64 KiB tiling: fast copy depth 5.
  {
    b.reset_stream();
    IntelMemCommandWriter w = writer();
    BltCopy r{BltSurface{0x100000, 1024, BltTiling::Tile64}, linear(0x200000, 1024), 16, 0, 0, 0, 0, 16, 16};
    CHECK(b.copy(w, r) == MemStatus::Ok);
    CHECK(((g_space[1] >> 24) & 7) == 5);
  }
  // Overlap within one surface: one XY_SRC_COPY_BLT on the original base; through two bases: refused.
  {
    b.reset_stream();
    IntelMemCommandWriter w = writer();
    BltCopy r{linear(0x100000, 4096), linear(0x100000, 4096), 4, 8, 8, 0, 0, 64, 64};
    CHECK(b.copy(w, r) == MemStatus::Ok);
    const Counts c = walk(w.count());
    CHECK(c.src == 1 && c.fast == 0 && g_space[4] == 0x100000 && g_space[8] == 0x100000);
    IntelMemCommandWriter w2 = writer();
    BltCopy r2{linear(0x100000, 4096), linear(0x100000 + 4096 * 8, 4096), 4, 0, 0, 0, 0, 64, 64};
    CHECK(b.copy(w2, r2) == MemStatus::BadArgument && w2.count() == 0);
  }
  // Refusals: Yf with Tile-X (no command can), bad pixel size, row beyond the pitch, empty, misaligned fast and too wide.
  {
    IntelMemCommandWriter w = writer();
    CHECK(b.copy(w, BltCopy{BltSurface{0x100000, 512, BltTiling::TileYf}, BltSurface{0x200000, 512, BltTiling::TileX}, 4, 0, 0, 0, 0, 16, 16}) ==
          MemStatus::Unsupported);
    CHECK(b.copy(w, BltCopy{linear(0x100000, 4096), linear(0x200000, 4096), 3, 0, 0, 0, 0, 16, 16}) == MemStatus::BadArgument);
    CHECK(b.copy(w, BltCopy{linear(0x100000, 64), linear(0x200000, 4096), 4, 0, 0, 0, 0, 17, 16}) == MemStatus::BadArgument);
    CHECK(b.copy(w, BltCopy{linear(0x100000, 4096), linear(0x200000, 4096), 4, 0, 0, 0, 0, 0, 16}) == MemStatus::BadArgument);
    CHECK(b.copy(w, BltCopy{linear(0x100000, 4096), linear(0x200000, 4096), 4, 0xFFFFFFF0u, 0, 0, 0, 32, 16}) == MemStatus::BadArgument);
    CHECK(w.count() == 0);
    // A full writer: NoSpace.
    IntelMemCommandWriter small = writer(5);
    CHECK(b.copy(small, BltCopy{linear(0x100000, 4096), linear(0x200000, 4096), 4, 0, 0, 0, 0, 16, 16}) == MemStatus::NoSpace);
  }
}

static void test_fill_rules() {
  IntelIclBlitter b;
  IntelMemCommandWriter w = writer();
  BltPlan plan;
  CHECK(b.fill(w, BltFill{BltSurface{0x100000, 512, BltTiling::TileY}, 4, 0, 40, 32, 8, 0xFF00FF00}, &plan) == MemStatus::Ok);
  const Counts c = walk(w.count());
  CHECK(c.lengths_ok && c.color == 1 && c.swctrl == (0x00030000u | 2u) && plan.color_fills == 1);
  // y 40 of a Tile-Y surface: one tile row (32 rows x 512 bytes) into the base, y 8 left.
  const uint64_t at = 4 + 3 + 4;
  CHECK(g_space[at + 4] == 0x100000u + 32u * 512u && g_space[at + 2] == (8u << 16) && g_space[at + 1] == ((3u << 24) | (0xF0u << 16) | 128u));
  IntelMemCommandWriter w2 = writer();
  CHECK(b.fill(w2, BltFill{linear(0x100000, 64), 2, 0, 0, 16, 4, 0x10000}) == MemStatus::BadArgument);   // colour wider than 16 bits
  CHECK(b.fill(w2, BltFill{linear(0x100000, 64), 8, 0, 0, 4, 4, 0}) == MemStatus::BadArgument);
  CHECK(b.fill(w2, BltFill{BltSurface{0x100000, 512, BltTiling::Tile64}, 4, 0, 0, 4, 4, 0}) == MemStatus::Unsupported);
  CHECK(w2.count() == 0);
  // Flush with a post-sync store for completion.
  IntelMemCommandWriter w3 = writer();
  CHECK(b.flush(w3, true, 0x5000, 7) == MemStatus::Ok);
  CHECK(w3.count() == 4 && g_space[0] == (0x13000000u | (1u << 14) | 2u) && g_space[1] == (0x5000u | 4u) && g_space[3] == 7);
}

int main() {
  test_color_blt();
  test_src_copy_blt();
  test_setup_and_text();
  test_fast_copy();
  test_full_mono_pattern_and_fixed();
  test_generic_command();
  test_copy_rules();
  test_fill_rules();
  if (g_failed) {
    printf("IntelIclBlitterTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclBlitterTest: all passed\n");
  return 0;
}
