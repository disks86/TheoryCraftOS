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

// IntelGen7Blitter against section 13: the exact dwords of every encoder, BR13, rules 1 and 2 with each rejection, and fills and
// copies in linear, X- and Y-tiled surfaces of 1, 2, 4, 8 and 16 bytes per pixel executed by the blitter model
// (tests/FakeIntelGen7Blitter.hpp) and compared with a CPU copy, including pieces beyond 16384 pixels, BCS_SWCTRL with its flushes,
// overlapping copies inside one object, and NoSpace leaving the batch untouched.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelGen7Blitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Blitter.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kBase = 0x01000000;

struct Batch {
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  explicit Batch(uint32_t dwords) : space(dwords, 0xdeadbeef), w(ArrayView<uint32_t>(space.data(), dwords)) {}
  const uint32_t* data() const { return space.data(); }
  uint64_t count() const { return w.count(); }
};

int tiling_index(BlitTiling t) { return t == BlitTiling::Linear ? 0 : t == BlitTiling::X ? 1 : 2; }

BlitSurface surface(uint32_t address, uint32_t width, uint32_t height, uint32_t cpp, BlitTiling tiling, uint64_t object) {
  BlitSurface s;
  s.address = address;
  s.width = width;
  s.height = height;
  s.cpp = cpp;
  s.tiling = tiling;
  s.object = object;
  uint32_t pitch = width * cpp;
  if (tiling == BlitTiling::Linear) pitch = (pitch + 3) & ~3u;
  else pitch = (pitch + blit_tile_width(tiling) - 1) / blit_tile_width(tiling) * blit_tile_width(tiling);
  s.pitch = pitch;
  return s;
}

uint64_t surface_bytes(const BlitSurface& s) {
  if (s.tiling == BlitTiling::Linear) return uint64_t(s.pitch) * s.height;
  const uint32_t th = blit_tile_rows(s.tiling);
  return (uint64_t(s.height) + th - 1) / th * th * s.pitch;
}

uint8_t* byte_at(fake_gen7_blitter::Blitter& m, const BlitSurface& s, uint32_t x, uint32_t y, uint32_t b) {
  return m.at(uint32_t(s.address + fake_gen7_blitter::Blitter::offset(tiling_index(s.tiling), s.pitch, uint64_t(x) * s.cpp + b, y)));
}

uint32_t g_seed = 12345;
uint8_t next_byte() {
  g_seed = g_seed * 1103515245u + 12345u;
  return uint8_t(g_seed >> 16);
}

void randomize(fake_gen7_blitter::Blitter& m, const BlitSurface& s) {
  for (uint32_t y = 0; y < s.height; ++y)
    for (uint32_t x = 0; x < s.width; ++x)
      for (uint32_t b = 0; b < s.cpp; ++b) *byte_at(m, s, x, y, b) = next_byte();
}

// The pixels of a surface in a plain array (row-major, cpp bytes each).
std::vector<uint8_t> snapshot(fake_gen7_blitter::Blitter& m, const BlitSurface& s) {
  std::vector<uint8_t> out(uint64_t(s.width) * s.height * s.cpp);
  uint64_t i = 0;
  for (uint32_t y = 0; y < s.height; ++y)
    for (uint32_t x = 0; x < s.width; ++x)
      for (uint32_t b = 0; b < s.cpp; ++b) out[i++] = *byte_at(m, s, x, y, b);
  return out;
}

uint32_t run_and_finish(fake_gen7_blitter::Blitter& m, Batch& batch, IntelGen7BlitBatch& b) {
  CHECK(b.finish() == MemStatus::Ok);
  CHECK(b.swctrl() == 0 && !b.holds_blits());
  m.run(batch.data(), batch.count());
  CHECK(m.swctrl() == 0);
  CHECK(m.ended_with_flush());
  return m.errors();
}

void test_table() {
  CHECK(doc::kBlitCommandCount == 17);
  CHECK(blit_command_dwords(doc::blit_opcode::kXySrcCopyBlt) == 8);
  CHECK(blit_command_dwords(doc::blit_opcode::kXyColorBlt) == 6);
  CHECK(blit_command_dwords(doc::blit_opcode::kXySetupBlt) == 8);
  CHECK(blit_command_dwords(doc::blit_opcode::kXySetupClipBlt) == 3);
  CHECK(blit_command_dwords(doc::blit_opcode::kXyTextImmediateBlt) == 3);
  CHECK(blit_command_dwords(doc::blit_opcode::kXyFullMonoPatternBlt) == 0);
  CHECK(blit_command_dwords(0x7f) == 0);
  CHECK(blit_dw0(0x53, 0, 8) == 0x54c00006u);
  CHECK(blit_dw0(0x50, 0, 6) == 0x54000004u);
}

void test_encoders() {
  // XY_COLOR_BLT, 32-bit linear: write bits 21 and 20, BR13 = pitch | 0xf0 << 16 | 3 << 24.
  {
    Batch b(16);
    const BlitSurface d = surface(0x00100000, 100, 50, 4, BlitTiling::Linear, 1);
    CHECK(xy_color_blt(b.w, d, 2, 3, 10, 20, 0x11223344) == MemStatus::Ok);
    const uint32_t want[] = {0x54300004u, 0x03f00190u, 0x00030002u, 0x0014000au, 0x00100000u, 0x11223344u};
    CHECK(b.count() == 6 && memcmp(b.data(), want, sizeof want) == 0);
  }
  // 16-bit X-tiled, ARGB1555: no write bits, destination tiled bit, pitch in dwords, depth 2.
  {
    Batch b(16);
    BlitSurface d = surface(0x00200000, 300, 16, 2, BlitTiling::X, 1);
    d.argb1555 = true;
    CHECK(d.pitch == 1024);
    CHECK(xy_color_blt(b.w, d, 0, 0, 1, 1, 0xffff, blt::kRopClear) == MemStatus::Ok);
    CHECK(b.space[0] == (0x54000004u | (1u << 11)) && b.space[1] == ((2u << 24) | (0x00u << 16) | 256u));
  }
  // XY_SRC_COPY_BLT 8-bit, source Y-tiled, destination linear.
  {
    Batch b(16);
    const BlitSurface s = surface(0x00300000, 256, 64, 1, BlitTiling::Y, 1);
    const BlitSurface d = surface(0x00400001, 64, 64, 1, BlitTiling::Linear, 2);
    CHECK(xy_src_copy_blt(b.w, s, 5, 6, d, 1, 2, 9, 12) == MemStatus::Ok);
    const uint32_t want[] = {0x54c00006u | (1u << 15), 0x00cc0040u, 0x00020001u, 0x000c0009u, 0x00400001u, 0x00060005u, 64u, 0x00300000u};
    CHECK(b.count() == 8 && memcmp(b.data(), want, sizeof want) == 0);
  }
  // XY_SETUP_CLIP_BLT dummy and XY_SETUP_BLT with the text bit.
  {
    Batch b(32);
    CHECK(xy_setup_clip_blt(b.w, 0, 0, 0, 0) == MemStatus::Ok);
    CHECK(b.count() == 3 && b.space[0] == 0x40c00001u && b.space[1] == 0 && b.space[2] == 0);
    BlitSetup setup;
    setup.clip = {4, 5, 10, 20};
    setup.background = 0x00000000;
    setup.foreground = 0x00ffffff;
    setup.pattern_base = 0x1000;
    setup.rop = blt::kRopSourceCopy;
    setup.for_text = true;
    const BlitSurface d = surface(0x00500000, 640, 480, 4, BlitTiling::Linear, 3);
    CHECK(xy_setup_blt(b.w, d, setup) == MemStatus::Ok);
    const uint32_t want[] = {0x40000000u | (0x01u << 22) | 0x300000u | 6u, (1u << 29) | (3u << 24) | (0xccu << 16) | 2560u,
                             0x00050004u, 0x0019000eu, 0x00500000u, 0, 0x00ffffffu, 0x1000u};
    CHECK(b.count() == 11 && memcmp(b.data() + 3, want, sizeof want) == 0);
    // XY_TEXT_IMMEDIATE_BLT: an 8 x 8 glyph byte packed is 64 bits = 2 dwords; DW0 length 3 + 2 - 2.
    const uint32_t glyph[2] = {0x18183c3c, 0x7e7e6666};
    CHECK(xy_text_immediate_blt(b.w, 8, 16, 16, 24, ArrayView<const uint32_t>(glyph, 2), true) == MemStatus::Ok);
    CHECK(b.space[11] == (0x40000000u | (0x31u << 22) | (1u << 16) | 3u) && b.space[12] == 0x00100008u && b.space[13] == 0x00180010u &&
          b.space[14] == glyph[0] && b.space[15] == glyph[1] && b.count() == 16);
    // Too little data for the rectangle (not byte packed: 8 rows of one dword each), empty data, over the length field.
    CHECK(xy_text_immediate_blt(b.w, 8, 16, 16, 24, ArrayView<const uint32_t>(glyph, 2), false) == MemStatus::BadArgument);
    CHECK(xy_text_immediate_blt(b.w, 8, 16, 16, 24, ArrayView<const uint32_t>(), true) == MemStatus::BadArgument);
    std::vector<uint32_t> big(255, 0);
    CHECK(xy_text_immediate_blt(b.w, 0, 0, 8, 8, ArrayView<const uint32_t>(big.data(), 255), true) == MemStatus::BadArgument);
    CHECK(b.count() == 16);
  }
  // The flush is the 4-dword MI_FLUSH_DW.
  {
    Batch b(4);
    CHECK(blit_flush(b.w) == MemStatus::Ok && b.space[0] == 0x13000002u && b.space[1] == 0 && b.space[3] == 0);
    CHECK(blit_flush(b.w) == MemStatus::NoSpace && b.count() == 4);
  }
}

void test_rules() {
  uint32_t br13 = 0;
  BlitSurface s = surface(0x1000, 8191, 2, 4, BlitTiling::Linear, 1);
  CHECK(s.pitch == 32764 && check_blit_surface(s) == MemStatus::Ok);   // rule 1: below 32 KiB
  CHECK(blit_br13(s, 0xcc, &br13) == MemStatus::Ok && br13 == ((3u << 24) | (0xccu << 16) | 32764u));
  s.pitch = 32768;
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);
  s = surface(0x1000, 10, 2, 4, BlitTiling::Linear, 1);
  s.pitch = 42;
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);   // not dword aligned
  s.pitch = 36;
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);   // narrower than the width
  // Tiled: below 128 KiB and a multiple of the tile width; base 4 KiB aligned.
  s = surface(0x10000, 255 * 128, 8, 4, BlitTiling::X, 1);
  CHECK(s.pitch == 130560 && check_blit_surface(s) == MemStatus::Ok);
  CHECK(blit_br13(s, 0xf0, &br13) == MemStatus::Ok && (br13 & 0xffff) == 130560 / 4);
  s.pitch = 131072;
  s.width = 100;
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);
  s.pitch = 512 + 128;
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);   // X needs a multiple of 512
  s.tiling = BlitTiling::Y;
  CHECK(check_blit_surface(s) == MemStatus::Ok);            // Y a multiple of 128
  s.address = 0x10040;
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);   // tiled base not 4 KiB aligned
  // Rule 2: the address aligned to the pixel.
  s = surface(0x1002, 4, 4, 4, BlitTiling::Linear, 1);
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);
  s = surface(0x1002, 4, 4, 2, BlitTiling::Linear, 1);
  CHECK(check_blit_surface(s) == MemStatus::Ok);
  // 8 and 16 bytes per pixel are 32-bit pixels for the blitter: aligned to 4 is enough; 3 bytes is not a blitter pixel.
  s = surface(0x1004, 4, 4, 16, BlitTiling::Linear, 1);
  CHECK(check_blit_surface(s) == MemStatus::Ok);
  s.cpp = 3;
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);
  // The surface must end below 4 GiB; an empty surface is refused.
  s = surface(0xfffff000u, 1024, 1, 4, BlitTiling::Linear, 1);
  CHECK(check_blit_surface(s) == MemStatus::Ok);
  s.height = 2;
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);
  s = surface(0xffffe000u, 128, 32, 4, BlitTiling::Y, 1);   // 128 x 4 = 512 bytes = 4 Y tiles in one tile row: 16 KiB
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);
  s = surface(0xffffc000u, 128, 32, 4, BlitTiling::Y, 1);
  CHECK(check_blit_surface(s) == MemStatus::Ok);
  s.width = 0;
  CHECK(check_blit_surface(s) == MemStatus::BadArgument);

  // Encoders: coordinates inside the surface and the 16-bit signed range; a colour of the pixel size; no fill of wide pixels.
  Batch b(64);
  const BlitSurface d = surface(0x100000, 40000, 2, 1, BlitTiling::Linear, 1);
  CHECK(check_blit_surface(d) == MemStatus::BadArgument);   // 40000 bytes is above the pitch limit
  const BlitSurface d2 = surface(0x100000, 100, 100, 2, BlitTiling::Linear, 1);
  CHECK(xy_color_blt(b.w, d2, 0, 0, 101, 1, 0) == MemStatus::BadArgument);
  CHECK(xy_color_blt(b.w, d2, 5, 0, 5, 1, 0) == MemStatus::BadArgument);
  CHECK(xy_color_blt(b.w, d2, 0, 0, 1, 1, 0x10000) == MemStatus::BadArgument);
  const BlitSurface wide = surface(0x100000, 10, 10, 8, BlitTiling::Linear, 1);
  CHECK(xy_color_blt(b.w, wide, 0, 0, 1, 1, 0) == MemStatus::Unsupported);
  const BlitSurface tall = surface(0x100000, 1, 40000, 4, BlitTiling::Linear, 1);
  CHECK(xy_color_blt(b.w, tall, 0, 32760, 1, 32768, 0) == MemStatus::BadArgument);
  const BlitSurface s8 = surface(0x200000, 10, 10, 1, BlitTiling::Linear, 2);
  CHECK(xy_src_copy_blt(b.w, s8, 0, 0, d2, 0, 0, 2, 2) == MemStatus::BadArgument);   // pixel sizes differ
  CHECK(xy_src_copy_blt(b.w, s8, 9, 0, s8, 0, 0, 2, 2) == MemStatus::BadArgument);   // source rectangle leaves the surface
  CHECK(xy_setup_clip_blt(b.w, 2, 0, 1, 0) == MemStatus::BadArgument);
  CHECK(b.count() == 0);
  // NoSpace writes nothing.
  Batch small(5);
  CHECK(xy_color_blt(small.w, d2, 0, 0, 1, 1, 0) == MemStatus::NoSpace && small.count() == 0 && small.w.ok());
}

// Fill and copy in every tiling and pixel size, compared with a CPU copy.
void test_model_compare() {
  const BlitTiling tilings[3] = {BlitTiling::Linear, BlitTiling::X, BlitTiling::Y};
  const uint32_t cpps[5] = {1, 2, 4, 8, 16};
  for (BlitTiling st : tilings)
    for (BlitTiling dt : tilings)
      for (uint32_t cpp : cpps) {
        fake_gen7_blitter::Blitter m(kBase, 4u << 20);
        const uint32_t w = 1000 / cpp + 37, h = 70;
        const BlitSurface src = surface(kBase, w, h, cpp, st, 1);
        const BlitSurface dst = surface(kBase + 0x200000, w + 13, h + 9, cpp, dt, 2);
        CHECK(surface_bytes(src) <= 0x200000 && surface_bytes(dst) <= 0x200000);
        m.set_object(0, 0);
        randomize(m, src);
        randomize(m, dst);
        std::vector<uint8_t> want = snapshot(m, dst);
        const std::vector<uint8_t> src_pixels = snapshot(m, src);
        Batch batch(4096);
        IntelGen7BlitBatch b(batch.w);
        const BlitRect r{11, 7, w - 20, h - 9};
        CHECK(b.copy(src, 3, 2, dst, r) == MemStatus::Ok);
        for (uint32_t y = 0; y < r.height; ++y)
          memcpy(&want[(uint64_t(r.y + y) * dst.width + r.x) * cpp], &src_pixels[(uint64_t(2 + y) * src.width + 3) * cpp], uint64_t(r.width) * cpp);
        if (cpp <= 4) {
          const uint32_t color = cpp == 1 ? 0x5a : cpp == 2 ? 0xa55a : 0x12345678;
          const BlitRect f{1, 1, 9, 5};
          CHECK(b.fill(dst, f, color) == MemStatus::Ok);
          for (uint32_t y = 0; y < f.height; ++y)
            for (uint32_t x = 0; x < f.width; ++x)
              for (uint32_t k = 0; k < cpp; ++k) want[(uint64_t(f.y + y) * dst.width + f.x + x) * cpp + k] = uint8_t(color >> (8 * k));
        } else {
          CHECK(b.fill(dst, BlitRect{0, 0, 1, 1}, 0) == MemStatus::Unsupported);
        }
        const uint32_t want_swctrl = (st == BlitTiling::Y ? kBcsSwctrlSrcY : 0u) | (dt == BlitTiling::Y ? kBcsSwctrlDstY : 0u);
        CHECK(b.swctrl() == want_swctrl);
        CHECK(run_and_finish(m, batch, b) == 0);
        if (snapshot(m, dst) != want) {
          printf("FAILED compare: src tiling %d, dst tiling %d, cpp %u\n", tiling_index(st), tiling_index(dt), cpp);
          ++g_failed;
        }
        // Without Y tiling the batch never loads BCS_SWCTRL.
        bool loads = false;
        for (uint64_t i = 0; i < batch.count(); ++i) loads |= batch.space[i] == 0x11000001u;
        CHECK(loads == (want_swctrl != 0));
      }
}

// Rule 3: pieces of at most 16384 pixels, with each piece's address moved so the coordinates fit.
void test_split() {
  // 20000 x 3 bytes linear, 20000 x 1 copy -> two pieces; the fill of the full width too.
  {
    fake_gen7_blitter::Blitter m(kBase, 1u << 20);
    const BlitSurface src = surface(kBase, 20000, 3, 1, BlitTiling::Linear, 1);
    const BlitSurface dst = surface(kBase + 0x10000, 20000, 3, 1, BlitTiling::Linear, 2);
    randomize(m, src);
    Batch batch(256);
    IntelGen7BlitBatch b(batch.w);
    CHECK(IntelGen7BlitBatch::copy_dwords(src, dst, BlitRect{0, 0, 20000, 3}) == 16);
    CHECK(b.copy(src, 0, 0, dst, BlitRect{0, 0, 20000, 3}) == MemStatus::Ok);
    CHECK(batch.count() == 16);
    CHECK(batch.space[3] == ((3u << 16) | 16384u) && batch.space[8 + 4] == kBase + 0x10000 + 16384);
    CHECK(run_and_finish(m, batch, b) == 0 && m.blits() == 2);
    CHECK(snapshot(m, src) == snapshot(m, dst));
  }
  // 4 x 20000 32-bit, a tall fill of two pieces.
  {
    fake_gen7_blitter::Blitter m(kBase, 1u << 20);
    const BlitSurface dst = surface(kBase, 4, 20000, 4, BlitTiling::Linear, 1);
    Batch batch(256);
    IntelGen7BlitBatch b(batch.w);
    CHECK(IntelGen7BlitBatch::fill_dwords(dst, BlitRect{0, 0, 4, 20000}) == 12);
    CHECK(b.fill(dst, BlitRect{1, 0, 3, 20000}, 0xcafef00d) == MemStatus::Ok);
    CHECK(run_and_finish(m, batch, b) == 0 && m.blits() == 2);
    bool ok = true;
    for (uint32_t y = 0; y < 20000; ++y)
      for (uint32_t x = 0; x < 4; ++x) {
        uint32_t v = 0;
        memcpy(&v, byte_at(m, dst, x, y, 0), 4);
        ok &= v == (x >= 1 ? 0xcafef00du : 0u);
      }
    CHECK(ok);
  }
  // X-tiled, 17000 bytes wide: the second piece starts inside a tile column (16384 = 32 tiles of 512), local x stays small.
  {
    fake_gen7_blitter::Blitter m(kBase, 2u << 20);
    const BlitSurface src = surface(kBase, 17000, 9, 1, BlitTiling::X, 1);
    const BlitSurface dst = surface(kBase + 0x100000, 17000, 9, 1, BlitTiling::Y, 2);
    CHECK(src.pitch == 17408 && dst.pitch == 17024);
    randomize(m, src);
    Batch batch(256);
    IntelGen7BlitBatch b(batch.w);
    CHECK(b.copy(src, 100, 1, dst, BlitRect{50, 0, 16900, 8}) == MemStatus::Ok);
    CHECK(run_and_finish(m, batch, b) == 0 && m.blits() == 2);
    bool ok = true;
    for (uint32_t y = 0; y < 8; ++y)
      for (uint32_t x = 0; x < 16900; ++x) ok &= *byte_at(m, dst, 50 + x, y, 0) == *byte_at(m, src, 100 + x, 1 + y, 0);
    CHECK(ok);
  }
  // Y-tiled 32-bit with a pitch above 32 KiB (40960 bytes: legal tiled, as dwords 10240).
  {
    fake_gen7_blitter::Blitter m(kBase, 8u << 20);
    const BlitSurface src = surface(kBase, 10240, 40, 4, BlitTiling::Y, 1);
    const BlitSurface dst = surface(kBase + 0x400000, 10240, 40, 4, BlitTiling::Linear, 2);
    CHECK(check_blit_surface(dst) == MemStatus::BadArgument);   // the same pitch linear is too wide
    const BlitSurface dst2 = surface(kBase + 0x400000, 10240, 40, 4, BlitTiling::X, 2);
    CHECK(surface_bytes(src) <= 0x400000 && surface_bytes(dst2) <= 0x400000);
    randomize(m, src);
    Batch batch(256);
    IntelGen7BlitBatch b(batch.w);
    CHECK(b.copy(src, 0, 0, dst2, BlitRect{0, 0, 10240, 40}) == MemStatus::Ok);
    CHECK(run_and_finish(m, batch, b) == 0);
    CHECK(snapshot(m, src) == snapshot(m, dst2));
  }
}

// Rule 4: BCS_SWCTRL set before the Y-tiled blits, with a flush before each change once blits were issued, reset at the end.
void test_swctrl() {
  fake_gen7_blitter::Blitter m(kBase, 2u << 20);
  const BlitSurface lin = surface(kBase, 64, 32, 4, BlitTiling::Linear, 1);
  const BlitSurface ytile = surface(kBase + 0x10000, 64, 32, 4, BlitTiling::Y, 2);
  const BlitSurface xtile = surface(kBase + 0x20000, 64, 32, 4, BlitTiling::X, 3);
  randomize(m, lin);
  Batch batch(256);
  IntelGen7BlitBatch b(batch.w);
  CHECK(b.copy(lin, 0, 0, ytile, BlitRect{0, 0, 64, 32}) == MemStatus::Ok);
  // No blit yet: no flush before the first load.
  CHECK(batch.space[0] == 0x11000001u && batch.space[1] == kBcsSwctrl && batch.space[2] == 0x00030002u);
  CHECK(batch.space[3] == (0x54c00006u | 0x300000u | (1u << 11)));
  CHECK(b.copy(ytile, 0, 0, xtile, BlitRect{0, 0, 64, 32}) == MemStatus::Ok);
  // Flush, then the source bit instead of the destination bit.
  CHECK(batch.space[11] == 0x13000002u && batch.space[15] == 0x11000001u && batch.space[17] == 0x00030001u);
  // A fill of the linear surface keeps the source bit (no change, no flush).
  const uint64_t before = batch.count();
  CHECK(b.fill(lin, BlitRect{0, 0, 2, 2}, 7) == MemStatus::Ok && batch.count() == before + 6 && b.swctrl() == kBcsSwctrlSrcY);
  CHECK(b.finish() == MemStatus::Ok);
  // finish: flush, BCS_SWCTRL = 0 (masked), closing flush.
  const uint64_t n = batch.count();
  CHECK(batch.space[n - 11] == 0x13000002u && batch.space[n - 7] == 0x11000001u && batch.space[n - 5] == 0x00030000u &&
        batch.space[n - 4] == 0x13000002u);
  m.run(batch.data(), batch.count());
  CHECK(m.errors() == 0 && m.swctrl() == 0 && m.ended_with_flush());
  CHECK(snapshot(m, lin).size() == snapshot(m, xtile).size());
  bool ok = true;
  const std::vector<uint8_t> a = snapshot(m, xtile), c = snapshot(m, ytile);
  ok = a == c;
  CHECK(ok);
  // finish with nothing written does nothing; finish without Y tiling is only the closing flush.
  Batch e(16);
  IntelGen7BlitBatch eb(e.w);
  CHECK(eb.finish() == MemStatus::Ok && e.count() == 0);
  CHECK(eb.fill(lin, BlitRect{0, 0, 1, 1}, 0) == MemStatus::Ok && eb.finish() == MemStatus::Ok && e.count() == 10 && e.space[6] == 0x13000002u);
}

// Rule 5 and overlapping copies inside one object: the dummy clip after each copy, pieces no larger than the move, in an order that
// reads every source pixel before it is overwritten. The model refuses a command that overlaps its own source.
void test_overlap() {
  struct Move { int dx, dy; };
  const Move moves[] = {{0, -3}, {0, 5}, {7, 0}, {-9, 0}, {4, 6}, {-5, 2}, {3, -4}, {0, 40}, {0, 0}};
  const BlitTiling tilings[3] = {BlitTiling::Linear, BlitTiling::X, BlitTiling::Y};
  for (BlitTiling t : tilings)
    for (const Move& mv : moves) {
      fake_gen7_blitter::Blitter m(kBase, 1u << 20);
      const BlitSurface s = surface(kBase, 100, 64, 4, t, 9);
      m.set_object(kBase, uint32_t(kBase + surface_bytes(s)));
      randomize(m, s);
      const std::vector<uint8_t> before = snapshot(m, s);
      const uint32_t sx = 20, sy = 12;
      const BlitRect r{uint32_t(int(sx) + mv.dx), uint32_t(int(sy) + mv.dy), 50, 10};
      std::vector<uint8_t> want = before;
      for (uint32_t y = 0; y < r.height; ++y)
        memcpy(&want[(uint64_t(r.y + y) * s.width + r.x) * 4], &before[(uint64_t(sy + y) * s.width + sx) * 4], uint64_t(r.width) * 4);
      Batch batch(4096);
      IntelGen7BlitBatch b(batch.w);
      CHECK(b.copy(s, sx, sy, s, r) == MemStatus::Ok);
      CHECK(run_and_finish(m, batch, b) == 0);
      if (snapshot(m, s) != want) {
        printf("FAILED overlap: tiling %d move %d,%d\n", tiling_index(t), mv.dx, mv.dy);
        ++g_failed;
      }
      // Strips: one per row moved vertically (or column band moved horizontally); 11 dwords each (copy and clip).
      uint32_t strips = 1;
      if (mv.dy != 0 && uint32_t(mv.dy < 0 ? -mv.dy : mv.dy) < r.height) strips = (r.height + uint32_t(mv.dy < 0 ? -mv.dy : mv.dy) - 1) / uint32_t(mv.dy < 0 ? -mv.dy : mv.dy);
      else if (mv.dy == 0 && mv.dx != 0) strips = (r.width + uint32_t(mv.dx < 0 ? -mv.dx : mv.dx) - 1) / uint32_t(mv.dx < 0 ? -mv.dx : mv.dx);
      CHECK(m.blits() == strips);
    }
  // Two views of one object whose memory meets with different layouts are refused; apart they are fine.
  const BlitSurface a = surface(kBase, 64, 16, 4, BlitTiling::Linear, 5);
  BlitSurface v = a;
  v.pitch = 512;
  v.width = 128;
  v.height = 8;
  Batch batch(64);
  IntelGen7BlitBatch b(batch.w);
  CHECK(b.copy(a, 0, 0, v, BlitRect{0, 0, 4, 4}) == MemStatus::BadArgument && batch.count() == 0);
  v.address = kBase + 0x10000;
  CHECK(b.copy(a, 0, 0, v, BlitRect{0, 0, 4, 4}) == MemStatus::Ok && batch.count() == 11);
  // Object 0 is "unknown": never treated as the same object.
  BlitSurface u = a;
  u.object = 0;
  CHECK(b.copy(u, 0, 0, u, BlitRect{10, 0, 4, 4}) == MemStatus::Ok && batch.count() == 19);
}

// Failures leave the writer and the batch state as they were.
void test_failures() {
  const BlitSurface lin = surface(kBase, 64, 32, 4, BlitTiling::Linear, 1);
  const BlitSurface ytile = surface(kBase + 0x10000, 64, 32, 4, BlitTiling::Y, 2);
  Batch batch(12);
  IntelGen7BlitBatch b(batch.w);
  CHECK(b.copy(lin, 0, 0, ytile, BlitRect{0, 0, 8, 8}) == MemStatus::Ok && batch.count() == 11 && b.swctrl() == kBcsSwctrlDstY);
  // A second copy back needs a flush + load + copy: no room; nothing written, state kept.
  CHECK(b.copy(ytile, 0, 0, lin, BlitRect{0, 0, 8, 8}) == MemStatus::NoSpace);
  CHECK(batch.count() == 11 && batch.w.ok() && b.swctrl() == kBcsSwctrlDstY && b.holds_blits());
  CHECK(b.finish() == MemStatus::NoSpace && batch.count() == 11 && b.swctrl() == kBcsSwctrlDstY);
  // Bad arguments.
  CHECK(b.fill(lin, BlitRect{60, 0, 5, 1}, 0) == MemStatus::BadArgument);
  CHECK(b.fill(lin, BlitRect{0xffffffffu, 0, 2, 1}, 0) == MemStatus::BadArgument);
  CHECK(b.copy(lin, 0xfffffff0u, 0, ytile, BlitRect{0, 0, 32, 1}) == MemStatus::BadArgument);
  CHECK(b.copy(lin, 0, 30, ytile, BlitRect{0, 0, 1, 3}) == MemStatus::BadArgument);
  const BlitSurface s2 = surface(kBase + 0x40000, 64, 32, 2, BlitTiling::Linear, 3);
  CHECK(b.copy(lin, 0, 0, s2, BlitRect{0, 0, 1, 1}) == MemStatus::BadArgument);
  CHECK(b.fill(s2, BlitRect{0, 0, 1, 1}, 0x12345) == MemStatus::BadArgument);
  // Empty rectangles are no-ops.
  CHECK(b.fill(lin, BlitRect{3, 3, 0, 5}, 0) == MemStatus::Ok && b.copy(lin, 0, 0, ytile, BlitRect{0, 0, 4, 0}) == MemStatus::Ok);
  CHECK(batch.count() == 11);
}

}  // namespace

int main() {
  test_table();
  test_encoders();
  test_rules();
  test_model_compare();
  test_split();
  test_swctrl();
  test_overlap();
  test_failures();
  if (g_failed != 0) {
    printf("IntelGen7BlitterTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7BlitterTest: all passed\n");
  return 0;
}
