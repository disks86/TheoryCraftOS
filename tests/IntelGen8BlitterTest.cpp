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

// The Gen8 blitter commands of docs/Hardware/Intel/Gen8Broadwell.md 13.7, dword by dword against values typed from the document: the
// command table (opcode, DW0, Gen8 length), BR13, the SNA and igt layouts, the coordinate and pitch rules, BCS_SWCTRL around a Y-tiled
// batch, and every refusal writing nothing.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Blitter.hpp"

using namespace hardware::intel_gen8;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Buffer {
  explicit Buffer(uint32_t n) : dwords(n, 0xDEADBEEFu), w(ArrayView<uint32_t>(dwords.data(), dwords.size())) {}
  std::vector<uint32_t> dwords;
  IntelMemCommandWriter w;
  std::vector<uint32_t> written() const { return std::vector<uint32_t>(dwords.begin(), dwords.begin() + w.count()); }
  bool untouched() const {
    for (uint32_t d : dwords)
      if (d != 0xDEADBEEFu) return false;
    return true;
  }
};

bool equal(const std::vector<uint32_t>& got, std::initializer_list<uint32_t> want) {
  if (got.size() != want.size()) {
    printf("  size %zu, want %zu\n", got.size(), want.size());
    return false;
  }
  size_t i = 0;
  for (uint32_t v : want) {
    if (got[i] != v) {
      printf("  dword %zu: 0x%08x, want 0x%08x\n", i, got[i], v);
      return false;
    }
    ++i;
  }
  return true;
}

void test_table() {
  struct Row {
    Gen8BlitCommand c;
    uint32_t opcode, dw0, length;
  };
  // The 13.7 table.
  const Row rows[] = {
      {Gen8BlitCommand::SetupBlt, 0x01, 0x40400000, 10},
      {Gen8BlitCommand::SetupClipBlt, 0x03, 0x40c00000, 3},
      {Gen8BlitCommand::SetupMonoPatternSlBlt, 0x11, 0x44400000, 10},
      {Gen8BlitCommand::PixelBlt, 0x24, 0x49000000, 2},
      {Gen8BlitCommand::ScanlinesBlt, 0x25, 0x49400000, 3},
      {Gen8BlitCommand::TextImmediateBlt, 0x31, 0x4c400000, 3},
      {Gen8BlitCommand::ColorBlt, 0x50, 0x54000000, 7},
      {Gen8BlitCommand::PatBlt, 0x51, 0x54400000, 8},
      {Gen8BlitCommand::MonoPatBlt, 0x52, 0x54800000, 10},
      {Gen8BlitCommand::SrcCopyBlt, 0x53, 0x54c00000, 10},
      {Gen8BlitCommand::MonoSrcCopyBlt, 0x54, 0x55000000, 10},
      {Gen8BlitCommand::FullMonoPatternBlt, 0x57, 0x55c00000, 14},
      {Gen8BlitCommand::FullMonoPatternMonoSrcBlt, 0x58, 0x56000000, 14},
      {Gen8BlitCommand::MonoSrcCopyImmediateBlt, 0x71, 0x5c400000, 8},
      {Gen8BlitCommand::PatBltImmediate, 0x72, 0x5c800000, 6},
  };
  CHECK(sizeof(rows) / sizeof(rows[0]) == kGen8BlitCommandCount);
  for (const Row& r : rows) {
    const Gen8BlitCommandInfo& i = gen8_blit_command(r.c);
    CHECK(i.opcode == r.opcode && i.dw0 == r.dw0 && i.length == r.length);
  }
  CHECK(gen8_blit_command(Gen8BlitCommand::TextImmediateBlt).immediate && !gen8_blit_command(Gen8BlitCommand::ColorBlt).immediate);
}

void test_br13_and_pitch() {
  CHECK(gen8_br13(Gen8BlitDepth::Bpp32, kRopCopy, 4096) == 0x03cc1000);
  CHECK(gen8_br13(Gen8BlitDepth::Rgb565, kRopFill, 2048, kBr13SolidPattern) == 0x81f00800);
  uint32_t f = 0;
  CHECK(gen8_blit_pitch({0, 8192, Gen8BlitTiling::Linear}, &f) && f == 8192);
  CHECK(gen8_blit_pitch({0, 8192, Gen8BlitTiling::X}, &f) && f == 2048);       // tiled: dwords
  CHECK(gen8_blit_pitch({0, 131068, Gen8BlitTiling::Y}, &f) && f == 32767);
  CHECK(!gen8_blit_pitch({0, 131072, Gen8BlitTiling::Y}, &f));
  CHECK(!gen8_blit_pitch({0, 32768, Gen8BlitTiling::Linear}, &f));
  CHECK(!gen8_blit_pitch({0, 4098, Gen8BlitTiling::Linear}, &f));              // not a dword multiple
  CHECK(!gen8_blit_pitch({0, 0, Gen8BlitTiling::Linear}, &f));
}

void test_color_and_copy() {
  const Gen8BlitSurface dst{0x123400001000ull, 7680, Gen8BlitTiling::X};
  const Gen8BlitSurface src{0x2000, 1024, Gen8BlitTiling::Linear};
  Buffer b(7);
  CHECK(IntelGen8Blitter::color_blt(b.w, dst, Gen8BlitDepth::Bpp32, kRopFill, {-4, 2, 100, 50}, 0xff00ff00) == MemStatus::Ok);
  // DW0: 0x54000000 | alpha | RGB | dst tiled | 5. BR13: 32-bit, 0xf0, 7680 / 4 = 1920 dwords. X1 -4 as 16 bits.
  CHECK(equal(b.written(), {0x54300805, 0x03f00780, 0x0002fffc, 0x00320064, 0x00001000, 0x1234, 0xff00ff00}));

  Buffer c(10);
  CHECK(IntelGen8Blitter::src_copy_blt(c.w, dst, src, Gen8BlitDepth::Rgb565, kRopCopy, {0, 0, 64, 32}, 16, 8) == MemStatus::Ok);
  CHECK(equal(c.written(), {0x54c00808, 0x01cc0780, 0, 0x00200040, 0x00001000, 0x1234, 0x00080010, 1024, 0x2000, 0}));
  const Gen8BlitSurface ysrc{0x3000, 4096, Gen8BlitTiling::Y};
  Buffer y(10);
  CHECK(IntelGen8Blitter::src_copy_blt(y.w, src, ysrc, Gen8BlitDepth::Bpp8, kRopCopy, {0, 0, 1, 1}, 0, 0) == MemStatus::Ok);
  CHECK(y.written()[0] == 0x54c08008 && y.written()[7] == 1024);   // source tiled bit 15, pitch in dwords

  auto refused = [](MemStatus s, const Buffer& x) { return s == MemStatus::BadArgument && x.untouched(); };
  Buffer r(10);
  CHECK(refused(IntelGen8Blitter::color_blt(r.w, dst, Gen8BlitDepth::Bpp32, kRopFill, {10, 0, 10, 5}, 0), r));     // empty: x2 exclusive
  CHECK(refused(IntelGen8Blitter::color_blt(r.w, dst, Gen8BlitDepth::Bpp32, kRopFill, {0, 0, 40000, 5}, 0), r));   // beyond 16 bits
  CHECK(refused(IntelGen8Blitter::src_copy_blt(r.w, dst, src, Gen8BlitDepth::Bpp32, kRopCopy, {0, 0, 4, 4}, -1, 0), r));   // source < 0
  CHECK(refused(IntelGen8Blitter::src_copy_blt(r.w, dst, src, Gen8BlitDepth::Bpp32, kRopCopy, {0, 0, 4, 4}, 32766, 0), r));
  CHECK(refused(IntelGen8Blitter::src_copy_blt(r.w, dst, {0x2000, 1022, Gen8BlitTiling::Linear}, Gen8BlitDepth::Bpp32, kRopCopy, {0, 0, 4, 4},
                                              0, 0),
                r));
  CHECK(refused(IntelGen8Blitter::color_blt(r.w, {1ull << 48, 64, Gen8BlitTiling::Linear}, Gen8BlitDepth::Bpp32, kRopFill, {0, 0, 1, 1}, 0), r));
  Buffer small(9);
  CHECK(IntelGen8Blitter::src_copy_blt(small.w, dst, src, Gen8BlitDepth::Bpp32, kRopCopy, {0, 0, 4, 4}, 0, 0) == MemStatus::NoSpace &&
        small.untouched());
}

void test_setup_family() {
  const Gen8BlitSurface dst{0x10000, 4096, Gen8BlitTiling::Linear};
  Buffer b(10);
  CHECK(IntelGen8Blitter::setup_mono_pattern_sl_blt(b.w, dst, Gen8BlitDepth::Bpp32, kRopFill, true, nullptr, 0x11, 0x22, 0x8877665544332211ull) ==
        MemStatus::Ok);
  CHECK(equal(b.written(), {0x44700008, 0x83f01000, 0, 0, 0x10000, 0, 0x11, 0x22, 0x44332211, 0x88776655}));
  const Gen8BlitRect clip{1, 2, 300, 400};
  Buffer c(10);
  CHECK(IntelGen8Blitter::setup_blt(c.w, dst, Gen8BlitDepth::Bpp8, kRopCopy, &clip, true, 0, 0xff, 0x40000) == MemStatus::Ok);
  CHECK(equal(c.written(), {0x40400008, 0x60cc1000, 0x00020001, 0x0190012c, 0x10000, 0, 0, 0xff, 0x40000, 0}));
  Buffer s(3);
  CHECK(IntelGen8Blitter::scanlines_blt(s.w, true, {5, 6, 7, 8}) == MemStatus::Ok);
  CHECK(equal(s.written(), {0x49400801, 0x00060005, 0x00080007}));
  Buffer cl(3);
  CHECK(IntelGen8Blitter::setup_clip_blt(cl.w, clip) == MemStatus::Ok);
  CHECK(equal(cl.written(), {0x40c00001, 0x00020001, 0x0190012c}));
  Buffer p(2);
  CHECK(IntelGen8Blitter::pixel_blt(p.w, false, -1, 3) == MemStatus::Ok);
  CHECK(equal(p.written(), {0x49000000, 0x0003ffff}));
  Buffer bad(10);
  CHECK(IntelGen8Blitter::pixel_blt(bad.w, false, 40000, 0) == MemStatus::BadArgument && bad.untouched());
  const Gen8BlitRect empty{3, 3, 3, 9};
  CHECK(IntelGen8Blitter::setup_blt(bad.w, dst, Gen8BlitDepth::Bpp8, kRopCopy, &empty, false, 0, 0, 0) == MemStatus::BadArgument && bad.untouched());
  CHECK(IntelGen8Blitter::scanlines_blt(bad.w, false, empty) == MemStatus::BadArgument && bad.untouched());
}

void test_immediates() {
  const uint32_t glyph[4] = {0x11111111, 0x22222222, 0x33333333, 0x44444444};
  Buffer t(7);
  CHECK(IntelGen8Blitter::text_immediate_blt(t.w, false, true, {0, 0, 8, 16}, ArrayView<const uint32_t>(glyph, 4)) == MemStatus::Ok);
  // Length: 3 + 4 data dwords - 2 = 5; byte packed bit 16.
  CHECK(equal(t.written(), {0x4c410005, 0, 0x00100008, 0x11111111, 0x22222222, 0x33333333, 0x44444444}));
  Buffer ts(6);
  CHECK(IntelGen8Blitter::text_immediate_blt(ts.w, false, true, {0, 0, 8, 16}, ArrayView<const uint32_t>(glyph, 4)) == MemStatus::NoSpace &&
        ts.untouched());
  CHECK(IntelGen8Blitter::text_immediate_blt(ts.w, false, true, {0, 0, 8, 16}, ArrayView<const uint32_t>()) == MemStatus::BadArgument);

  std::vector<uint32_t> pattern(64);
  for (uint32_t i = 0; i < 64; ++i) pattern[i] = i * 3;
  const Gen8BlitSurface dst{0x500000, 256, Gen8BlitTiling::Y};
  Buffer p(70);
  CHECK(IntelGen8Blitter::pat_blt_immediate(p.w, dst, kRopFill, {0, 0, 32, 32}, ArrayView<const uint32_t>(pattern.data(), 64)) == MemStatus::Ok);
  const std::vector<uint32_t> g = p.written();
  // igt: length 4 + 64 = 68 (total 70 - 2); 32-bit BR13; Y-tiled pitch in dwords.
  CHECK(g.size() == 70 && g[0] == (0x5c800000u | 0x00300000u | 0x800u | 68u) && g[1] == 0x03f00040 && g[2] == 0 && g[3] == 0x00200020 &&
        g[4] == 0x500000 && g[5] == 0 && g[6] == 0 && g[69] == 63 * 3);
  Buffer pb(70);
  CHECK(IntelGen8Blitter::pat_blt_immediate(pb.w, dst, kRopFill, {0, 0, 32, 32}, ArrayView<const uint32_t>(pattern.data(), 63)) ==
            MemStatus::BadArgument &&
        pb.untouched());
}

void test_raw() {
  uint32_t body[13] = {};
  for (uint32_t i = 0; i < 13; ++i) body[i] = 0x100 + i;
  Buffer b(14);
  CHECK(IntelGen8Blitter::emit_raw(b.w, Gen8BlitCommand::FullMonoPatternBlt, kBltWriteAlpha | kBltWriteRgb, ArrayView<const uint32_t>(body, 13)) ==
        MemStatus::Ok);
  CHECK(b.written().size() == 14 && b.written()[0] == 0x55f0000c && b.written()[13] == 0x10c);
  Buffer c(14);
  CHECK(IntelGen8Blitter::emit_raw(c.w, Gen8BlitCommand::PatBlt, 0, ArrayView<const uint32_t>(body, 6)) == MemStatus::BadArgument && c.untouched());
  CHECK(IntelGen8Blitter::emit_raw(c.w, Gen8BlitCommand::PatBlt, 0x7f, ArrayView<const uint32_t>(body, 7)) == MemStatus::BadArgument);   // length bits
  CHECK(IntelGen8Blitter::emit_raw(c.w, Gen8BlitCommand::PatBlt, 1u << 29, ArrayView<const uint32_t>(body, 7)) == MemStatus::BadArgument);
  Buffer d(9);
  CHECK(IntelGen8Blitter::emit_raw(d.w, Gen8BlitCommand::MonoSrcCopyImmediateBlt, 0, ArrayView<const uint32_t>(body, 8)) == MemStatus::Ok);
  CHECK(d.written()[0] == 0x5c400007);
  Buffer e(9);
  CHECK(IntelGen8Blitter::emit_raw(e.w, Gen8BlitCommand::MonoSrcCopyImmediateBlt, 0, ArrayView<const uint32_t>(body, 7)) == MemStatus::BadArgument);
  Buffer f(9);
  CHECK(IntelGen8Blitter::emit_raw(f.w, Gen8BlitCommand::PatBlt, 0, ArrayView<const uint32_t>(body, 7)) == MemStatus::Ok && f.written()[0] == 0x54400006);
  Buffer g(7);
  CHECK(IntelGen8Blitter::emit_raw(g.w, Gen8BlitCommand::PatBlt, 0, ArrayView<const uint32_t>(body, 7)) == MemStatus::NoSpace && g.untouched());
}

void test_swctrl() {
  Buffer first(10);
  CHECK(IntelGen8Blitter::begin_y_tiling(first.w, true, false, true) == MemStatus::Ok);
  CHECK(equal(first.written(), {0x11000001, 0x22200, 0x00030002}));
  Buffer later(10);
  CHECK(IntelGen8Blitter::begin_y_tiling(later.w, false, true, true) == MemStatus::Ok);
  // MI_FLUSH_DW (4 dwords on Gen8, no post-sync) first.
  CHECK(equal(later.written(), {0x13000002, 0, 0, 0, 0x11000001, 0x22200, 0x00030003}));
  Buffer end(10);
  CHECK(IntelGen8Blitter::end_y_tiling(end.w) == MemStatus::Ok);
  CHECK(equal(end.written(), {0x13000002, 0, 0, 0, 0x11000001, 0x22200, 0x00030000}));
  Buffer small(6);
  CHECK(IntelGen8Blitter::end_y_tiling(small.w) == MemStatus::NoSpace && small.untouched());
  Buffer small2(6);
  CHECK(IntelGen8Blitter::begin_y_tiling(small2.w, false, true, false) == MemStatus::NoSpace && small2.untouched());
  const Gen8BlitSurface x{0, 64, Gen8BlitTiling::X}, y{0, 64, Gen8BlitTiling::Y};
  CHECK(!IntelGen8Blitter::needs_swctrl(x, &x) && IntelGen8Blitter::needs_swctrl(x, &y) && IntelGen8Blitter::needs_swctrl(y, nullptr));
}

}  // namespace

int main() {
  test_table();
  test_br13_and_pitch();
  test_color_and_copy();
  test_setup_family();
  test_immediates();
  test_raw();
  test_swctrl();
  if (g_failed) {
    printf("IntelGen8BlitterTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8BlitterTest: all passed\n");
  return 0;
}
