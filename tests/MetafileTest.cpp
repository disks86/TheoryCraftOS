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

// The metafile players (src/Graphics/Metafile): EMF+ records, EMF and WMF files written here from MS-EMFPLUS, MS-EMF and MS-WMF, played
// onto small surfaces, and the pixels compared with what the definitions say they must be (rectangles by their pixel centres, coverage
// from the area, transforms and page units by arithmetic, clips and regions by set operations, gradients and images by their formulas).
// Then every record cut short at every length and every stream with bits flipped, under the sanitizers.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cmath>
#include <algorithm>
#include <string>
#include <vector>
#include "Font/FontSet.hpp"
#include "Graphics/Metafile/EmfPlusPlayer.hpp"
#include "Graphics/Metafile/Metafile.hpp"
#include "Graphics/Metafile/Text.hpp"

using namespace graphics::metafile;
using Bytes = std::vector<uint8_t>;

namespace {

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

int g_failed = 0;
#define CHECK(...)                                                 \
  do {                                                             \
    if (!(__VA_ARGS__)) {                                          \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);      \
      ++g_failed;                                                  \
    }                                                              \
  } while (0)

uint32_t g_seed = 0x13579BDF;
uint32_t rnd() {
  g_seed = g_seed * 1664525u + 1013904223u;
  return g_seed >> 8;
}

void u8(Bytes& v, uint32_t x) { v.push_back(uint8_t(x)); }
void le16(Bytes& v, uint32_t x) { v.push_back(uint8_t(x)), v.push_back(uint8_t(x >> 8)); }
void le32(Bytes& v, uint32_t x) { le16(v, x & 0xFFFF), le16(v, x >> 16); }
void f32(Bytes& v, float f) {
  uint32_t x;
  memcpy(&x, &f, 4);
  le32(v, x);
}
void add(Bytes& v, const Bytes& more) { v.insert(v.end(), more.begin(), more.end()); }
void rectf(Bytes& v, float x, float y, float w, float h) { f32(v, x), f32(v, y), f32(v, w), f32(v, h); }

constexpr uint32_t kVersion = 0xDBC01002;
constexpr uint32_t kBlack = 0xFF000000, kRed = 0xFFFF0000, kGreen = 0xFF00FF00, kBlue = 0xFF0000FF, kWhite = 0xFFFFFFFF;

struct Rec {
  uint16_t type, flags;
  Bytes data;
};
Bytes stream(const std::vector<Rec>& recs) {
  Bytes out;
  for (const Rec& r : recs) {
    Bytes d = r.data;
    while (d.size() % 4) d.push_back(0);
    le16(out, r.type), le16(out, r.flags), le32(out, uint32_t(d.size() + 12)), le32(out, uint32_t(d.size()));
    add(out, d);
  }
  return out;
}
Rec header(bool dual = false) {
  Bytes d;
  le32(d, kVersion), le32(d, 1), le32(d, 96), le32(d, 96);
  return Rec{0x4001, uint16_t(dual ? 1 : 0), d};
}
Rec half_offset() { return Rec{0x4022, 4, {}}; }
Rec fill_rect(uint32_t color, float x, float y, float w, float h) {
  Bytes d;
  le32(d, color), le32(d, 1), rectf(d, x, y, w, h);
  return Rec{0x400A, 0x8000, d};
}
Rec fill_rect_brush(uint32_t id, float x, float y, float w, float h) {
  Bytes d;
  le32(d, id), le32(d, 1), rectf(d, x, y, w, h);
  return Rec{0x400A, 0, d};
}
Bytes solid_brush(uint32_t color) {
  Bytes d;
  le32(d, kVersion), le32(d, 0), le32(d, color);
  return d;
}
Rec object(uint8_t type, uint8_t id, const Bytes& data) { return Rec{0x4008, uint16_t(type << 8 | id), data}; }
Bytes path_object(const std::vector<std::pair<float, float>>& pts, const std::vector<uint8_t>& types) {
  Bytes d;
  le32(d, kVersion), le32(d, uint32_t(pts.size())), le32(d, 0);
  for (auto& p : pts) f32(d, p.first), f32(d, p.second);
  for (uint8_t t : types) u8(d, t);
  while (d.size() % 4) d.push_back(0);
  return d;
}
Bytes pen_object(float width, uint32_t color) {
  Bytes d;
  le32(d, kVersion), le32(d, 0), le32(d, 0), le32(d, 0), f32(d, width);
  add(d, solid_brush(color));
  return d;
}

struct Surface64 {
  uint32_t w, h;
  std::vector<uint32_t> px;
  explicit Surface64(uint32_t width = 64, uint32_t height = 64, uint32_t fill = kBlack) : w(width), h(height), px(size_t(width) * height, fill) {}
  Surface surface() { return Surface{ArrayView<uint32_t>(px.data(), px.size()), w, h}; }
  uint32_t at(int x, int y) const { return px[size_t(y) * w + size_t(x)]; }
};

font::FontSet* g_fonts = nullptr;

PlayStatus play_plus(TestAllocator& a, Surface64& s, const Bytes& records) {
  Canvas canvas(a);
  canvas.set_target(s.surface());
  TextEngine text(a, g_fonts);
  EmfPlusPlayer player(a, canvas, &text);
  player.begin(Matrix{}, 96, 96);
  return player.records(ConstByteView(records.data(), records.size()));
}

// --- EMF+ ------------------------------------------------------------------------------------------------------------------------------

void test_fill_rects() {
  TestAllocator a;
  {
    Surface64 s;
    CHECK(play_plus(a, s, stream({header(), half_offset(), fill_rect(kRed, 10, 10, 10, 10)})) == PlayStatus::Ok);
    // Aliased: a pixel is in when its centre is inside [10, 20).
    int wrong = 0;
    for (int y = 0; y < 64; ++y)
      for (int x = 0; x < 64; ++x) wrong += s.at(x, y) != ((x >= 10 && x < 20 && y >= 10 && y < 20) ? kRed : kBlack);
    CHECK(wrong == 0);
  }
  {
    // PixelOffsetMode none (the default): pixel centres on integers; aliased rectangles cover the same pixels.
    Surface64 s;
    CHECK(play_plus(a, s, stream({header(), fill_rect(kRed, 10, 10, 10, 10)})) == PlayStatus::Ok);
    CHECK(s.at(10, 10) == kRed && s.at(19, 19) == kRed && s.at(20, 20) == kBlack && s.at(9, 9) == kBlack);
  }
  CHECK(a.live == 0);
}

void test_antialias() {
  TestAllocator a;
  {
    // Antialiased, Half: x from 10.5 to 20.5 covers half of pixel 10 and of pixel 20: red at half coverage over black.
    Surface64 s;
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x401E, 0x0001 | (4 << 1), {}}, fill_rect(kRed, 10.5f, 0, 10, 64)})) == PlayStatus::Ok);
    const uint32_t half = s.at(10, 30), full = s.at(11, 30), other = s.at(20, 30);
    CHECK(full == kRed && s.at(9, 30) == kBlack && s.at(21, 30) == kBlack);
    CHECK((half >> 24) == 0xFF && ((half >> 16) & 0xFF) >= 126 && ((half >> 16) & 0xFF) <= 129 && (half & 0xFFFF) == 0);
    CHECK(((other >> 16) & 0xFF) >= 126 && ((other >> 16) & 0xFF) <= 129);
    // A quarter: x 30.75 to 31 inside pixel 30 (a quarter of it).
    Surface64 q;
    CHECK(play_plus(a, q, stream({header(), half_offset(), Rec{0x401E, 1, {}}, fill_rect(kWhite, 30.75f, 0, 0.25f, 64)})) == PlayStatus::Ok);
    const uint32_t g = (q.at(30, 10) >> 8) & 0xFF;
    CHECK(g >= 62 && g <= 66);
  }
  CHECK(a.live == 0);
}

void test_transforms() {
  TestAllocator a;
  {
    Surface64 s;
    Bytes t;
    f32(t, 5), f32(t, 7);
    Bytes sc;
    f32(sc, 2), f32(sc, 3);
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x402D, 0, t}, Rec{0x402E, 0, sc}, fill_rect(kRed, 0, 0, 4, 4)})) == PlayStatus::Ok);
    // Scale prepended to the translation: points scale first, then move: x 5..13, y 7..19.
    CHECK(s.at(5, 7) == kRed && s.at(12, 18) == kRed && s.at(13, 18) == kBlack && s.at(12, 19) == kBlack && s.at(4, 7) == kBlack);
  }
  {
    // Appended (A flag): translate after the scale: the offset is not scaled.
    Surface64 s;
    Bytes t;
    f32(t, 5), f32(t, 7);
    Bytes sc;
    f32(sc, 2), f32(sc, 3);
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x402E, 0, sc}, Rec{0x402D, 0x2000, t}, fill_rect(kRed, 0, 0, 4, 4)})) == PlayStatus::Ok);
    CHECK(s.at(5, 7) == kRed && s.at(12, 18) == kRed && s.at(13, 7) == kBlack);
  }
  {
    // Rotation by 90 degrees about the origin then a translation: (x, y) -> (-y + 30, x).
    Surface64 s;
    Bytes r;
    f32(r, 90);
    Bytes t;
    f32(t, 30), f32(t, 0);
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x402F, 0, r}, Rec{0x402D, 0x2000, t}, fill_rect(kRed, 2, 3, 10, 4)})) == PlayStatus::Ok);
    // The rectangle x 2..12, y 3..7 lands on x 23..27, y 2..12.
    CHECK(s.at(23, 2) == kRed && s.at(26, 11) == kRed && s.at(27, 5) == kBlack && s.at(24, 12) == kBlack && s.at(22, 5) == kBlack);
  }
  {
    // Page units: inches at 96 dpi with a scale of 0.1: a unit is 9.6 pixels.
    Surface64 s;
    Bytes pg;
    f32(pg, 0.1f);
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x4030, 4, pg}, fill_rect(kRed, 0, 0, 1, 1)})) == PlayStatus::Ok);
    CHECK(s.at(9, 9) == kRed && s.at(10, 0) == kBlack && s.at(0, 10) == kBlack);
    // Millimetres: 10 mm = 37.8 pixels.
    Surface64 m;
    Bytes one;
    f32(one, 1);
    CHECK(play_plus(a, m, stream({header(), half_offset(), Rec{0x4030, 6, one}, fill_rect(kRed, 0, 0, 10, 10)})) == PlayStatus::Ok);
    CHECK(m.at(37, 37) == kRed && m.at(38, 0) == kBlack);
  }
  CHECK(a.live == 0);
}

void test_clip_and_state() {
  TestAllocator a;
  Surface64 s;
  Bytes clip_left;
  rectf(clip_left, 0, 0, 32, 64);
  Bytes clip_strip;
  rectf(clip_strip, 0, 0, 16, 64);
  Bytes save;
  le32(save, 7);
  CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x4032, 0 << 8, clip_left}, fill_rect(kRed, 0, 0, 64, 64), Rec{0x4025, 0, save},
                                Rec{0x4032, 4 << 8, clip_strip}, fill_rect(kGreen, 0, 0, 64, 64), Rec{0x4026, 0, save},
                                fill_rect(kBlue, 40, 0, 24, 64)})) == PlayStatus::Ok);
  CHECK(s.at(10, 5) == kRed);     // excluded from the green
  CHECK(s.at(20, 5) == kGreen);   // inside the left clip, outside the strip
  CHECK(s.at(40, 5) == kBlack);   // the restored clip (the left half) keeps the blue out
  // Union and xor.
  Surface64 u;
  Bytes r1, r2;
  rectf(r1, 0, 0, 10, 10);
  rectf(r2, 5, 5, 10, 10);
  CHECK(play_plus(a, u, stream({header(), half_offset(), Rec{0x4032, 0, r1}, Rec{0x4032, 3 << 8, r2}, fill_rect(kWhite, 0, 0, 64, 64)})) == PlayStatus::Ok);
  CHECK(u.at(2, 2) == kWhite && u.at(12, 12) == kWhite && u.at(7, 7) == kBlack && u.at(20, 20) == kBlack);
  // OffsetClip moves the clip by world units.
  Surface64 o;
  Bytes off;
  f32(off, 20), f32(off, 0);
  CHECK(play_plus(a, o, stream({header(), half_offset(), Rec{0x4032, 0, r1}, Rec{0x4035, 0, off}, fill_rect(kWhite, 0, 0, 64, 64)})) == PlayStatus::Ok);
  CHECK(o.at(2, 2) == kBlack && o.at(22, 2) == kWhite && o.at(30, 2) == kBlack);
  CHECK(a.live == 0);
}

void test_objects() {
  TestAllocator a;
  Surface64 s;
  const Bytes tri = path_object({{10, 10}, {50, 10}, {30, 50}}, {0, 1, 0x81});
  Bytes draw;
  le32(draw, 2);   // pen id
  Bytes fill;
  le32(fill, 1);   // brush id
  CHECK(play_plus(a, s, stream({header(), half_offset(), object(1, 1, solid_brush(kGreen)), object(2, 2, pen_object(4, kWhite)), object(3, 3, tri),
                                Rec{0x4014, 3, fill}, Rec{0x4015, 3, draw}})) == PlayStatus::Ok);
  CHECK(s.at(30, 25) == kGreen);    // inside
  CHECK(s.at(30, 10) == kWhite);    // on the top edge, under the 4-wide pen
  CHECK(s.at(30, 13) == kGreen);    // past the pen's half width (2)
  CHECK(s.at(5, 5) == kBlack && s.at(30, 55) == kBlack);
  // A missing object makes the record corrupt and draws nothing.
  Surface64 m;
  CHECK(play_plus(a, m, stream({header(), fill_rect_brush(9, 0, 0, 64, 64)})) == PlayStatus::Corrupt);
  CHECK(m.at(5, 5) == kBlack);
  CHECK(a.live == 0);
}

void test_continued_object() {
  TestAllocator a;
  Surface64 s;
  const Bytes brush = solid_brush(kBlue);
  Bytes first, second;
  le32(first, uint32_t(brush.size()));
  first.insert(first.end(), brush.begin(), brush.begin() + 5);
  second.assign(brush.begin() + 5, brush.end());
  // The stream writer pads data to four bytes: build the records by hand to keep the pieces exact.
  Bytes rec;
  const auto put = [&](uint16_t flags, const Bytes& d) {
    Bytes p = d;
    le16(rec, 0x4008), le16(rec, flags), le32(rec, uint32_t(12 + p.size())), le32(rec, uint32_t(p.size()));
    add(rec, p);
    while (rec.size() % 4) rec.push_back(0);
  };
  Bytes all = stream({header(), half_offset()});
  put(0x8000 | (1 << 8) | 4, first);
  rec.resize(rec.size());
  // (The first piece is 9 bytes: its record is padded, and DataSize says 9.)
  Bytes fixed;
  {
    Bytes d1 = first;
    le16(fixed, 0x4008), le16(fixed, 0x8000 | (1 << 8) | 4), le32(fixed, 12 + 12), le32(fixed, uint32_t(d1.size()));
    add(fixed, d1);
    while (fixed.size() % 4) fixed.push_back(0);
    Bytes d2 = second;
    le16(fixed, 0x4008), le16(fixed, (1 << 8) | 4), le32(fixed, 12 + 8), le32(fixed, uint32_t(d2.size()));
    add(fixed, d2);
    while (fixed.size() % 4) fixed.push_back(0);
  }
  add(all, fixed);
  add(all, stream({fill_rect_brush(4, 0, 0, 8, 8)}));
  CHECK(play_plus(a, s, all) == PlayStatus::Ok);
  CHECK(s.at(3, 3) == kBlue && s.at(9, 9) == kBlack);
  CHECK(a.live == 0);
}

void test_region() {
  TestAllocator a;
  Surface64 s;
  // Exclude(Or(Rect A, Rect B), Rect C): A = 0..20 x 0..20, B = 30..50 x 0..20, C = 10..40 x 5..10.
  Bytes reg;
  le32(reg, kVersion), le32(reg, 4);
  le32(reg, 4);   // Exclude
  le32(reg, 2);   // Or
  le32(reg, 0x10000000), rectf(reg, 0, 0, 20, 20);
  le32(reg, 0x10000000), rectf(reg, 30, 0, 20, 20);
  le32(reg, 0x10000000), rectf(reg, 10, 5, 30, 5);
  Bytes fill;
  le32(fill, kRed);
  CHECK(play_plus(a, s, stream({header(), half_offset(), object(4, 5, reg), Rec{0x4013, 0x8000 | 5, fill}})) == PlayStatus::Ok);
  CHECK(s.at(2, 2) == kRed && s.at(32, 15) == kRed);
  CHECK(s.at(12, 7) == kBlack && s.at(35, 7) == kBlack);   // excluded
  CHECK(s.at(25, 2) == kBlack && s.at(2, 25) == kBlack);   // in neither
  CHECK(s.at(5, 7) == kRed);
  CHECK(a.live == 0);
}

void test_gradient_and_hatch() {
  TestAllocator a;
  {
    Surface64 s;
    Bytes lin;
    le32(lin, kVersion), le32(lin, 4), le32(lin, 0), le32(lin, 0);   // linear, no data flags, tile
    rectf(lin, 0, 0, 64, 1);
    le32(lin, kBlack), le32(lin, kWhite), le32(lin, 0), le32(lin, 0);
    CHECK(play_plus(a, s, stream({header(), half_offset(), object(1, 1, lin), fill_rect_brush(1, 0, 0, 64, 4)})) == PlayStatus::Ok);
    // The colour at a pixel centre x + 0.5 is (x + 0.5) / 64 of the way to white.
    int worst = 0;
    for (int x = 0; x < 64; ++x) {
      const int expect = int(std::lround((x + 0.5) / 64 * 255));
      const int got = int((s.at(x, 1) >> 8) & 0xFF);
      worst = std::max(worst, std::abs(expect - got));
    }
    CHECK(worst <= 3);
  }
  {
    // HatchStyleHorizontal: one row in every eight in the foreground, the others the background.
    Surface64 s;
    Bytes h;
    le32(h, kVersion), le32(h, 1), le32(h, 0), le32(h, kWhite), le32(h, kBlue);
    CHECK(play_plus(a, s, stream({header(), half_offset(), object(1, 1, h), fill_rect_brush(1, 0, 0, 16, 16)})) == PlayStatus::Ok);
    int fore_rows = 0, mixed = 0;
    for (int y = 0; y < 8; ++y) {
      int fore = 0;
      for (int x = 0; x < 16; ++x) fore += s.at(x, y) == kWhite;
      fore_rows += fore == 16;
      mixed += fore != 0 && fore != 16;
      CHECK(s.at(3, y) == s.at(3, y + 8));
    }
    CHECK(fore_rows == 1 && mixed == 0);
  }
  CHECK(a.live == 0);
}

Bytes bitmap_object_argb(uint32_t w, uint32_t h, const std::vector<uint32_t>& px) {
  Bytes d;
  le32(d, kVersion), le32(d, 1);
  le32(d, w), le32(d, h), le32(d, w * 4), le32(d, 0x0026200A), le32(d, 0);
  for (uint32_t p : px) le32(d, p);
  return d;
}

Rec draw_image(uint8_t id, float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh) {
  Bytes d;
  le32(d, 0xFFFFFFFF), le32(d, 2);
  rectf(d, sx, sy, sw, sh);
  rectf(d, dx, dy, dw, dh);
  return Rec{0x401A, id, d};
}

void test_images() {
  TestAllocator a;
  {
    Surface64 s;
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x4021, 5, {}}, object(5, 1, bitmap_object_argb(2, 2, {kRed, kGreen, kBlue, kWhite})),
                                  draw_image(1, 0, 0, 2, 2, 0, 0, 20, 20)})) == PlayStatus::Ok);
    CHECK(s.at(5, 5) == kRed && s.at(15, 5) == kGreen && s.at(5, 15) == kBlue && s.at(15, 15) == kWhite && s.at(25, 5) == kBlack);
  }
  {
    // A compressed bitmap: a BMP file (24 bits, 2 x 1: red then blue) through the decoders.
    Bytes bmp = {'B', 'M'};
    le32(bmp, 14 + 40 + 8), le32(bmp, 0), le32(bmp, 54);
    le32(bmp, 40), le32(bmp, 2), le32(bmp, 1), le16(bmp, 1), le16(bmp, 24), le32(bmp, 0), le32(bmp, 8), le32(bmp, 2835), le32(bmp, 2835), le32(bmp, 0),
        le32(bmp, 0);
    u8(bmp, 0), u8(bmp, 0), u8(bmp, 255), u8(bmp, 255), u8(bmp, 0), u8(bmp, 0), u8(bmp, 0), u8(bmp, 0);
    Bytes img;
    le32(img, kVersion), le32(img, 1), le32(img, 2), le32(img, 1), le32(img, 0), le32(img, 0x00021808), le32(img, 1);
    add(img, bmp);
    Surface64 s;
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x4021, 5, {}}, object(5, 2, img), draw_image(2, 0, 0, 2, 1, 0, 0, 20, 10)})) ==
          PlayStatus::Ok);
    CHECK(s.at(5, 5) == kRed && s.at(15, 5) == kBlue);
  }
  {
    // An image effect: a colour matrix that swaps red and blue, on DrawImagePoints with the E flag.
    Bytes eff;
    const uint8_t guid[16] = {0x15, 0x26, 0x8F, 0x71, 0x33, 0x79, 0xE3, 0x40, 0xA5, 0x11, 0x5F, 0x68, 0xFE, 0x14, 0xDD, 0x74};
    eff.insert(eff.end(), guid, guid + 16);
    le32(eff, 100);
    const float m[25] = {0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1};
    for (float v : m) f32(eff, v);
    Bytes pts;
    le32(pts, 0xFFFFFFFF), le32(pts, 2);
    rectf(pts, 0, 0, 2, 2);
    le32(pts, 3);
    f32(pts, 0), f32(pts, 0), f32(pts, 20), f32(pts, 0), f32(pts, 0), f32(pts, 20);
    Surface64 s;
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x4021, 5, {}}, object(5, 1, bitmap_object_argb(2, 2, {kRed, kGreen, kBlue, kWhite})),
                                  Rec{0x4038, 0, eff}, Rec{0x401B, 0x2000 | 1, pts}})) == PlayStatus::Ok);
    CHECK(s.at(5, 5) == kBlue && s.at(15, 5) == kGreen && s.at(5, 15) == kRed);
  }
  CHECK(a.live == 0);
}

void test_shapes() {
  TestAllocator a;
  {
    // A filled ellipse of radius 10 at (32, 32): pixel centres within the circle are in, those clearly outside are out.
    Surface64 s;
    Bytes e;
    le32(e, kWhite);
    rectf(e, 22, 22, 20, 20);
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x400E, 0x8000, e}})) == PlayStatus::Ok);
    int wrong = 0;
    for (int y = 0; y < 64; ++y)
      for (int x = 0; x < 64; ++x) {
        const double d = std::hypot(x + 0.5 - 32, y + 0.5 - 32);
        if (d < 9.8) wrong += s.at(x, y) != kWhite;
        if (d > 10.2) wrong += s.at(x, y) != kBlack;
      }
    CHECK(wrong == 0);
  }
  {
    // A pie from 0 sweeping 90 degrees: the lower right quarter (y down).
    Surface64 s;
    Bytes p;
    le32(p, kWhite);
    f32(p, 0), f32(p, 90);
    rectf(p, 12, 12, 40, 40);
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x4010, 0x8000, p}})) == PlayStatus::Ok);
    CHECK(s.at(40, 40) == kWhite && s.at(20, 20) == kBlack && s.at(40, 20) == kBlack && s.at(20, 40) == kBlack);
  }
  {
    // DrawLines with a 3-wide pen from (10, 30) to (50, 30): rows 29..30 (centres 29.5 and 30.5 within 28.5..31.5) and 31.
    Surface64 s;
    Bytes l;
    le32(l, 2);
    f32(l, 10), f32(l, 30), f32(l, 50), f32(l, 30);
    CHECK(play_plus(a, s, stream({header(), half_offset(), object(2, 1, pen_object(3, kWhite)), Rec{0x400D, 1, l}})) == PlayStatus::Ok);
    CHECK(s.at(30, 28) == kWhite && s.at(30, 30) == kWhite && s.at(30, 27) == kBlack && s.at(30, 31) == kBlack && s.at(9, 29) == kBlack && s.at(50, 29) == kBlack);
  }
  {
    // A cardinal spline with tension 0 is the polyline.
    Surface64 s;
    Bytes c;
    f32(c, 0), le32(c, 0), le32(c, 1), le32(c, 2);
    f32(c, 5), f32(c, 40), f32(c, 60), f32(c, 40);
    CHECK(play_plus(a, s, stream({header(), half_offset(), object(2, 1, pen_object(2, kWhite)), Rec{0x4018, 1, c}})) == PlayStatus::Ok);
    CHECK(s.at(30, 39) == kWhite && s.at(30, 40) == kWhite && s.at(30, 42) == kBlack && s.at(30, 37) == kBlack);
  }
  CHECK(a.live == 0);
}

void test_containers() {
  TestAllocator a;
  Surface64 s;
  Bytes c;
  rectf(c, 10, 10, 20, 20);   // DestRect
  rectf(c, 0, 0, 10, 10);     // SrcRect
  le32(c, 3);
  Bytes e;
  le32(e, 3);
  CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x4027, 2 << 8, c}, fill_rect(kRed, 0, 0, 10, 10), Rec{0x4029, 0, e},
                                fill_rect(kGreen, 0, 0, 2, 2)})) == PlayStatus::Ok);
  CHECK(s.at(10, 10) == kRed && s.at(29, 29) == kRed && s.at(30, 30) == kBlack && s.at(1, 1) == kGreen && s.at(5, 5) == kBlack);
  // Restore of a state that was never saved is corrupt.
  Surface64 t;
  CHECK(play_plus(a, t, stream({header(), Rec{0x4026, 0, e}})) == PlayStatus::Corrupt);
  CHECK(a.live == 0);
}

void test_terminal_server() {
  TestAllocator a;
  {
    // SetTSGraphics: the world-to-device transform a translation by (5, 5), Half pixel offset; SetTSClip: device 0..10 x 0..10.
    Bytes g;
    u8(g, 0), u8(g, 0), u8(g, 0), u8(g, 1), le16(g, 0), le16(g, 0), le16(g, 4), u8(g, 3), u8(g, 4);
    f32(g, 1), f32(g, 0), f32(g, 0), f32(g, 1), f32(g, 5), f32(g, 5);
    Bytes clip;
    le16(clip, 0), le16(clip, 0), le16(clip, 10), le16(clip, 10);
    Surface64 s;
    CHECK(play_plus(a, s, stream({header(), Rec{0x4039, 0, g}, Rec{0x403A, 1, clip}, fill_rect(kRed, 0, 0, 20, 20)})) == PlayStatus::Ok);
    CHECK(s.at(4, 4) == kBlack && s.at(5, 5) == kRed && s.at(9, 9) == kRed && s.at(10, 10) == kBlack);
    // The same with the 4 bytes RDP servers put first.
    Bytes g40 = {0, 0, 0, 0};
    add(g40, g);
    Surface64 t;
    CHECK(play_plus(a, t, stream({header(), Rec{0x4039, 0, g40}, fill_rect(kRed, 0, 0, 2, 2)})) == PlayStatus::Ok);
    CHECK(t.at(5, 5) == kRed && t.at(6, 6) == kRed && t.at(7, 7) == kBlack);
  }
  {
    // Compressed SetTSClip: (2, 2, 6, 6) then (20, 2, 30, 8), deltas from the previous rectangle, the bottom from the top.
    Bytes clip;
    u8(clip, 0x82), u8(clip, 0x82), u8(clip, 0x86), u8(clip, 0x84);   // 2, 2, 6; bottom = 2 + 4
    u8(clip, 0x80 | 18), u8(clip, 0x80), u8(clip, 0x80 | 24), u8(clip, 0x86);   // +18, +0, +24; bottom = 2 + 6
    Surface64 s;
    CHECK(play_plus(a, s, stream({header(), half_offset(), Rec{0x403A, 0x8000 | 2, clip}, fill_rect(kWhite, 0, 0, 64, 64)})) == PlayStatus::Ok);
    CHECK(s.at(2, 2) == kWhite && s.at(5, 5) == kWhite && s.at(6, 6) == kBlack && s.at(20, 2) == kWhite && s.at(29, 7) == kWhite && s.at(30, 7) == kBlack &&
          s.at(10, 3) == kBlack);
  }
  CHECK(a.live == 0);
}

void test_text() {
  TestAllocator a;
  if (!g_fonts) return;
  Surface64 s(128, 64);
  Bytes font;
  le32(font, kVersion), f32(font, 24), le32(font, 2), le32(font, 0), le32(font, 0), le32(font, 5);
  for (char c : std::string("Arial")) le16(font, uint8_t(c));
  Bytes str;
  le32(str, kWhite), le32(str, 0xFFFFFFFF), le32(str, 2);
  rectf(str, 10, 10, 100, 40);
  le16(str, 'H'), le16(str, 'i');
  CHECK(play_plus(a, s, stream({header(), object(6, 1, font), Rec{0x401C, 0x8000 | 1, str}})) == PlayStatus::Ok);
  int inside = 0, outside = 0;
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 128; ++x) {
      const bool lit = s.at(x, y) != kBlack;
      const bool in_rect = x >= 10 && x < 110 && y >= 10 && y < 50;
      inside += lit && in_rect;
      outside += lit && !in_rect;
    }
  CHECK(inside > 40 && outside == 0);
  // The letters start a sixth of the em (4 pixels) in and the "H" has its stems' tops near 10 + the ascent less the cap height.
  int first_x = 1000;
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 128; ++x)
      if (s.at(x, y) != kBlack) first_x = std::min(first_x, x);
  CHECK(first_x >= 13 && first_x <= 18);
  CHECK(a.live == 0);
}

// --- EMF and WMF -----------------------------------------------------------------------------------------------------------------------

struct Emf {
  Bytes body;
  uint32_t records = 0;
  std::vector<std::pair<uint32_t, Bytes>> list;
  void rec(uint32_t type, const Bytes& data) {
    list.push_back({type, data});
    Bytes d = data;
    while (d.size() % 4) d.push_back(0);
    le32(body, type), le32(body, uint32_t(d.size() + 8));
    add(body, d);
    ++records;
  }
  // A reference device of 64 x 64 pixels in 16 x 16 mm; the frame the whole device.
  Bytes file(uint32_t handles = 8) {
    Bytes h;
    le32(h, 1), le32(h, 88);
    le32(h, 0), le32(h, 0), le32(h, 63), le32(h, 63);   // Bounds
    le32(h, 0), le32(h, 0), le32(h, 1600), le32(h, 1600);   // Frame (0.01 mm): the 64 pixels of a device of 16 mm
    le32(h, 0x464D4520), le32(h, 0x10000), le32(h, 0), le32(h, records + 2), le16(h, handles), le16(h, 0), le32(h, 0), le32(h, 0), le32(h, 0);
    le32(h, 64), le32(h, 64);
    le32(h, 16), le32(h, 16);   // szlMillimeters
    Bytes out = h;
    add(out, body);
    le32(out, 0x0E), le32(out, 20), le32(out, 0), le32(out, 16), le32(out, 20);
    const uint32_t size = uint32_t(out.size());
    out[48] = uint8_t(size), out[49] = uint8_t(size >> 8), out[50] = uint8_t(size >> 16), out[51] = uint8_t(size >> 24);
    return out;
  }
};

Bytes ints(std::initializer_list<int32_t> v) {
  Bytes b;
  for (int32_t x : v) le32(b, uint32_t(x));
  return b;
}

PlayStatus play_file(TestAllocator& a, Surface64& s, const Bytes& file) {
  Canvas canvas(a);
  canvas.set_target(s.surface());
  TextEngine text(a, g_fonts);
  MetafileFrame f;
  if (!metafile_size(ConstByteView(file.data(), file.size()), &f)) return PlayStatus::Corrupt;
  // The frame onto the surface.
  const Matrix to{s.w / f.width, 0, 0, s.h / f.height, 0, 0};
  return play_metafile(a, ConstByteView(file.data(), file.size()), canvas, &text, to);
}

void test_emf() {
  TestAllocator a;
  {
    // A null pen: GDI's Rectangle fills to one pixel short of right and bottom.
    Emf e;
    e.rec(0x27, ints({1, 0, 0x0000FF, 0}));   // CREATEBRUSHINDIRECT 1: solid red (COLORREF 0x00BBGGRR)
    e.rec(0x25, ints({1}));
    e.rec(0x25, ints({int32_t(0x80000008)}));   // NULL_PEN
    e.rec(0x2B, ints({10, 10, 20, 20}));
    Surface64 s;
    CHECK(play_file(a, s, e.file()) == PlayStatus::Ok);
    CHECK(s.at(10, 10) == kRed && s.at(18, 18) == kRed && s.at(19, 19) == kBlack && s.at(9, 10) == kBlack);
  }
  {
    // With the default black pen on white: the outline on 10 and 19, the inside 11..18 red.
    Emf e;
    e.rec(0x27, ints({1, 0, 0x0000FF, 0}));
    e.rec(0x25, ints({1}));
    e.rec(0x25, ints({int32_t(0x80000007)}));   // BLACK_PEN
    e.rec(0x2B, ints({10, 10, 20, 20}));
    Surface64 s(64, 64, kWhite);
    CHECK(play_file(a, s, e.file()) == PlayStatus::Ok);
    CHECK(s.at(10, 15) == kBlack && s.at(19, 15) == kBlack && s.at(15, 10) == kBlack && s.at(15, 19) == kBlack);
    CHECK(s.at(11, 11) == kRed && s.at(18, 18) == kRed && s.at(20, 15) == kWhite && s.at(15, 20) == kWhite);
  }
  {
    // A mapping mode: MM_ANISOTROPIC with the window 0..10 onto the viewport 0..40: a logical unit is 4 pixels.
    Emf e;
    e.rec(0x11, ints({8}));
    e.rec(0x09, ints({10, 10}));
    e.rec(0x0B, ints({40, 40}));
    e.rec(0x27, ints({1, 0, 0x00FF00, 0}));
    e.rec(0x25, ints({1}));
    e.rec(0x25, ints({int32_t(0x80000008)}));
    e.rec(0x2B, ints({1, 1, 3, 3}));   // device 4..12, less one: 4..10
    Surface64 s;
    CHECK(play_file(a, s, e.file()) == PlayStatus::Ok);
    CHECK(s.at(4, 4) == kGreen && s.at(10, 10) == kGreen && s.at(11, 11) == kBlack && s.at(3, 3) == kBlack);
  }
  {
    // StretchDIBits of a 2 x 2 bottom-up 24-bit DIB (rows: blue white / red green from the bottom) to 20 x 20.
    Emf e;
    Bytes rec = ints({0, 0, 1, 1, 0, 0, 0, 0, 2, 2});   // Bounds, xDest, yDest, xSrc, ySrc, cxSrc, cySrc
    const uint32_t off_bmi = 8 + 72, cb_bmi = 40, off_bits = off_bmi + cb_bmi, cb_bits = 16;
    add(rec, ints({int32_t(off_bmi), int32_t(cb_bmi), int32_t(off_bits), int32_t(cb_bits), 0, 0x00CC0020, 20, 20}));
    add(rec, ints({40, 2, 2}));
    le16(rec, 1), le16(rec, 24);
    add(rec, ints({0, 16, 0, 0, 0, 0}));
    // Bottom row first: red, green; then the top row: blue, white (BGR, rows padded to 4 bytes).
    for (uint8_t b : {0, 0, 255, 0, 255, 0, 0, 0}) u8(rec, b);
    for (uint8_t b : {255, 0, 0, 255, 255, 255, 0, 0}) u8(rec, b);
    e.rec(0x51, rec);
    Surface64 s;
    CHECK(play_file(a, s, e.file()) == PlayStatus::Ok);
    CHECK(s.at(5, 5) == kBlue && s.at(15, 5) == kWhite && s.at(5, 15) == kRed && s.at(15, 15) == kGreen);
  }
  {
    // A dual file: the EMF+ records draw, the EMF records are skipped; after GetDC the EMF records draw.
    Emf e;
    Bytes plus = {'E', 'M', 'F', '+'};
    add(plus, stream({header(true), half_offset(), fill_rect(kGreen, 0, 0, 8, 8)}));
    Bytes c;
    le32(c, uint32_t(plus.size()));
    add(c, plus);
    e.rec(0x46, c);
    e.rec(0x27, ints({1, 0, 0x0000FF, 0}));
    e.rec(0x25, ints({1}));
    e.rec(0x2B, ints({20, 20, 30, 30}));   // skipped
    Bytes plus2 = {'E', 'M', 'F', '+'};
    add(plus2, stream({Rec{0x4004, 0, {}}}));
    Bytes c2;
    le32(c2, uint32_t(plus2.size()));
    add(c2, plus2);
    e.rec(0x46, c2);
    e.rec(0x27, ints({2, 0, 0xFF0000, 0}));
    e.rec(0x25, ints({2}));
    e.rec(0x25, ints({int32_t(0x80000008)}));
    e.rec(0x2B, ints({40, 40, 50, 50}));   // drawn (after GetDC)
    Surface64 s;
    CHECK(play_file(a, s, e.file()) == PlayStatus::Ok);
    CHECK(s.at(4, 4) == kGreen && s.at(25, 25) == kBlack && s.at(45, 45) == kBlue);
  }
  {
    // Clip: IntersectClipRect, then a whole-device rectangle.
    Emf e;
    e.rec(0x1E, ints({0, 0, 16, 64}));
    e.rec(0x27, ints({1, 0, 0xFFFFFF, 0}));
    e.rec(0x25, ints({1}));
    e.rec(0x25, ints({int32_t(0x80000008)}));
    e.rec(0x2B, ints({0, 0, 65, 65}));
    Surface64 s;
    CHECK(play_file(a, s, e.file()) == PlayStatus::Ok);
    CHECK(s.at(15, 5) == kWhite && s.at(16, 5) == kBlack);
  }
  {
    // Paths: BeginPath, a triangle, EndPath, FillPath.
    Emf e;
    e.rec(0x27, ints({1, 0, 0xFFFFFF, 0}));
    e.rec(0x25, ints({1}));
    e.rec(0x3B, {});
    e.rec(0x03, ints({0, 0, 0, 0, 3, 10, 10, 50, 10, 30, 50}));
    e.rec(0x3C, {});
    e.rec(0x3E, ints({0, 0, 0, 0}));
    Surface64 s;
    CHECK(play_file(a, s, e.file()) == PlayStatus::Ok);
    CHECK(s.at(30, 25) == kWhite && s.at(5, 5) == kBlack && s.at(30, 55) == kBlack);
  }
  CHECK(a.live == 0);
}

void test_wmf() {
  TestAllocator a;
  // A placeable WMF: the box 0..640 x 0..640 at 640 units to the inch (96 pixels to the inch: 96 x 96 pixels; drawn onto 64 x 64).
  Bytes w;
  le32(w, 0x9AC6CDD7), le16(w, 0), le16(w, 0), le16(w, 0), le16(w, 640), le16(w, 640), le16(w, 640), le32(w, 0), le16(w, 0);
  Bytes recs;
  const auto rec = [&](uint16_t fn, std::initializer_list<int> params) {
    le32(recs, uint32_t(3 + params.size())), le16(recs, fn);
    for (int p : params) le16(recs, uint32_t(p));
  };
  rec(0x02FC, {0, 0x00FF, 0x0000, 0});   // CREATEBRUSHINDIRECT: solid red (COLORREF as two words)
  rec(0x012D, {0});                      // SELECTOBJECT 0
  rec(0x02FA, {5, 0, 0, 0, 0});          // CREATEPENINDIRECT: PS_NULL
  rec(0x012D, {1});
  rec(0x041B, {320, 320, 0, 0});         // RECTANGLE: bottom, right, top, left
  rec(0, {});
  le16(w, 1), le16(w, 9), le16(w, 0x300), le32(w, uint32_t(9 + recs.size() / 2)), le16(w, 2), le32(w, 8), le16(w, 0);
  add(w, recs);
  Surface64 s;
  CHECK(play_file(a, s, w) == PlayStatus::Ok);
  // 320 units = 48 pixels of the frame = 32 pixels of the surface (less GDI's excluded edge, a reference pixel: 2/3 of a surface pixel).
  CHECK(s.at(2, 2) == kRed && s.at(30, 30) == kRed && s.at(33, 33) == kBlack);
  CHECK(a.live == 0);
}

// --- robustness ------------------------------------------------------------------------------------------------------------------------

void fuzz_plus(const Bytes& records) {
  TestAllocator a;
  {
    // Every record's data cut short at every length (the header made to agree).
    ByteReader r(ConstByteView(records.data(), records.size()));
    uint64_t at = 0;
    while (at + 12 <= records.size()) {
      const uint32_t size = uint32_t(records[at + 4]) | uint32_t(records[at + 5]) << 8 | uint32_t(records[at + 6]) << 16 | uint32_t(records[at + 7]) << 24;
      if (size < 12 || at + size > records.size()) break;
      for (uint32_t cut = 0; cut < size - 12; ++cut) {
        Bytes t(records.begin(), records.begin() + long(at));
        Bytes one(records.begin() + long(at), records.begin() + long(at + 12 + cut));
        one[4] = uint8_t(12 + cut), one[5] = 0, one[6] = 0, one[7] = 0;
        one[8] = uint8_t(cut), one[9] = 0, one[10] = 0, one[11] = 0;
        add(t, one);
        Surface64 s(32, 32);
        (void)play_plus(a, s, t);
      }
      at += size;
    }
  }
  for (int i = 0; i < 400; ++i) {
    Bytes t = records;
    const int flips = 1 + int(rnd() % 6);
    for (int k = 0; k < flips; ++k) t[rnd() % t.size()] ^= uint8_t(1u << (rnd() % 8));
    Surface64 s(32, 32);
    (void)play_plus(a, s, t);
  }
  CHECK(a.live == 0);
}

void fuzz_file(const Bytes& file) {
  TestAllocator a;
  for (uint64_t cut = 0; cut < file.size(); cut += 3) {
    Bytes t(file.begin(), file.begin() + long(cut));
    Surface64 s(32, 32);
    Canvas canvas(a);
    canvas.set_target(s.surface());
    (void)play_metafile(a, ConstByteView(t.data(), t.size()), canvas, nullptr, Matrix{});
  }
  for (int i = 0; i < 600; ++i) {
    Bytes t = file;
    const int flips = 1 + int(rnd() % 6);
    for (int k = 0; k < flips; ++k) t[rnd() % t.size()] ^= uint8_t(1u << (rnd() % 8));
    Surface64 s(32, 32);
    Canvas canvas(a);
    canvas.set_target(s.surface());
    TextEngine text(a, g_fonts);
    (void)play_metafile(a, ConstByteView(t.data(), t.size()), canvas, &text, Matrix{0.5, 0, 0, 0.5, 0, 0});
  }
  CHECK(a.live == 0);
}

void test_robustness() {
  // A stream with every kind of object and most drawing records.
  Bytes reg;
  le32(reg, kVersion), le32(reg, 2), le32(reg, 3), le32(reg, 0x10000000), rectf(reg, 0, 0, 20, 20), le32(reg, 0x10000001);
  const Bytes tri = path_object({{1, 1}, {20, 1}, {10, 20}}, {0, 1, 0x81});
  le32(reg, uint32_t(tri.size()));
  add(reg, tri);
  Bytes lin;
  le32(lin, kVersion), le32(lin, 4), le32(lin, 0x0A), le32(lin, 0);
  rectf(lin, 0, 0, 10, 1);
  le32(lin, kBlack), le32(lin, kWhite), le32(lin, 0), le32(lin, 0);
  f32(lin, 1), f32(lin, 0), f32(lin, 0), f32(lin, 1), f32(lin, 0), f32(lin, 0);
  le32(lin, 3), f32(lin, 0), f32(lin, 0.5f), f32(lin, 1), f32(lin, 0), f32(lin, 1), f32(lin, 0);
  Bytes pg;   // a path gradient with a boundary of points
  le32(pg, kVersion), le32(pg, 3), le32(pg, 0x40), le32(pg, 0), le32(pg, kWhite), f32(pg, 10), f32(pg, 10), le32(pg, 1), le32(pg, kBlue);
  le32(pg, 3), f32(pg, 0), f32(pg, 0), f32(pg, 20), f32(pg, 0), f32(pg, 10), f32(pg, 20);
  le32(pg, 2), f32(pg, 0.5f), f32(pg, 0.5f);
  Bytes fmt;
  le32(fmt, kVersion);
  for (int i = 0; i < 6; ++i) le32(fmt, 0);
  f32(fmt, 0), le32(fmt, 1), f32(fmt, 0), f32(fmt, 0), f32(fmt, 1), le32(fmt, 3), le32(fmt, 1), le32(fmt, 1), f32(fmt, 8), le32(fmt, 0), le32(fmt, 1);
  Bytes font;
  le32(font, kVersion), f32(font, 12), le32(font, 2), le32(font, 1), le32(font, 0), le32(font, 4);
  for (char c : std::string("Sans")) le16(font, uint8_t(c));
  Bytes str;
  le32(str, kWhite), le32(str, 7), le32(str, 4);
  rectf(str, 0, 0, 30, 20);
  for (char c : std::string("A&b\t")) le16(str, uint8_t(c));
  Bytes drv;
  le32(drv, kWhite), le32(drv, 1), le32(drv, 0), le32(drv, 2), le16(drv, 'x'), le16(drv, 'y'), f32(drv, 2), f32(drv, 20), f32(drv, 10), f32(drv, 20);
  Bytes attr;
  le32(attr, kVersion), le32(attr, 0), le32(attr, 1), le32(attr, kRed), le32(attr, 0), le32(attr, 0);
  Bytes pen;   // every optional field
  le32(pen, kVersion), le32(pen, 0), le32(pen, 0x7FF), le32(pen, 0), f32(pen, 2);
  f32(pen, 1), f32(pen, 0), f32(pen, 0), f32(pen, 1), f32(pen, 0), f32(pen, 0);
  le32(pen, 2), le32(pen, 0x14), le32(pen, 2), f32(pen, 4), le32(pen, 5), le32(pen, 2), f32(pen, 1), le32(pen, 2), f32(pen, 2), f32(pen, 1), le32(pen, 1),
      le32(pen, 4), f32(pen, 0), f32(pen, 0.3f), f32(pen, 0.6f), f32(pen, 1);
  add(pen, solid_brush(kGreen));
  Bytes curve;
  le32(curve, kWhite), f32(curve, 0.5f), le32(curve, 4), f32(curve, 1), f32(curve, 1), f32(curve, 20), f32(curve, 5), f32(curve, 25), f32(curve, 25), f32(curve, 3),
      f32(curve, 20);
  Bytes bez;
  le32(bez, 4), f32(bez, 0), f32(bez, 0), f32(bez, 10), f32(bez, 30), f32(bez, 20), f32(bez, -10), f32(bez, 30), f32(bez, 20);
  Bytes ell;
  le32(ell, 2);
  rectf(ell, 2, 2, 20, 10);
  Bytes img_pts;
  le32(img_pts, 8), le32(img_pts, 2);
  rectf(img_pts, 0, 0, 2, 2);
  le32(img_pts, 3), f32(img_pts, 0), f32(img_pts, 0), f32(img_pts, 30), f32(img_pts, 5), f32(img_pts, 3), f32(img_pts, 25);
  Bytes fp, dp;
  le32(fp, 1);
  le32(dp, 2);
  const Bytes all = stream({header(), object(4, 1, reg), object(1, 2, lin), object(1, 3, pg), object(7, 7, fmt), object(6, 6, font), object(8, 8, attr),
                           object(2, 4, pen), object(3, 5, tri), object(5, 9, bitmap_object_argb(2, 2, {kRed, kGreen, kBlue, kWhite})),
                           Rec{0x401E, 1, {}}, Rec{0x4013, 0x8000 | 1, Bytes{0xFF, 0, 0, 0xFF}}, fill_rect_brush(2, 0, 0, 32, 10),
                           fill_rect_brush(3, 0, 10, 32, 22), Rec{0x4015, 5, Bytes{4, 0, 0, 0}}, Rec{0x401C, 0x8000 | 6, str},
                           Rec{0x4036, 0x8000 | 6, drv}, Rec{0x4016, 0x8000 | 0x2000, curve}, Rec{0x4019, 4, bez}, Rec{0x400F, 4, ell},
                           Rec{0x401B, 9, img_pts}, Rec{0x4037, 5, {}}, Rec{0x4033, (1 << 8) | 5, {}}, Rec{0x4009, 0, Bytes{0, 0, 0, 0x80}}});
  {
    TestAllocator a;
    Surface64 s(32, 32);
    CHECK(play_plus(a, s, all) == PlayStatus::Ok);
    CHECK(a.live == 0);
  }
  fuzz_plus(all);
  // An EMF with most record kinds.
  Emf e;
  e.rec(0x11, ints({8}));
  e.rec(0x09, ints({64, 64}));
  e.rec(0x0B, ints({64, 64}));
  e.rec(0x27, ints({1, 2, 0x00FF00, 3}));
  e.rec(0x25, ints({1}));
  e.rec(0x5F, ints({2, 0, 0, 0, 0, 0, 0x00012200, 3, 0, 0x0000FF, 0, 2, 4, 2}));
  e.rec(0x25, ints({2}));
  e.rec(0x2A, ints({5, 5, 30, 20}));
  e.rec(0x2C, ints({20, 20, 50, 40, 8, 8}));
  e.rec(0x2F, ints({10, 30, 40, 60, 40, 45, 10, 30}));
  e.rec(0x29, ints({32, 32, 10, 0, 0x42B40000}));   // AngleArc: centre, radius, 0 and 90 degrees
  e.rec(0x36, ints({60, 2}));
  e.rec(0x12, ints({1}));
  e.rec(0x14, ints({7}));
  e.rec(0x03, ints({0, 0, 0, 0, 3, 1, 1, 60, 1, 30, 60}));
  Bytes rgn = ints({32, 1, 2, 32, 0, 0, 20, 20, 0, 0, 10, 10, 10, 10, 20, 20});
  Bytes fr = ints({0, 0, 0, 0, int32_t(rgn.size()), 1, 2, 2});
  add(fr, rgn);
  e.rec(0x48, fr);
  Bytes sel = ints({int32_t(rgn.size()), 1});
  add(sel, rgn);
  e.rec(0x4B, sel);
  Bytes lf = ints({1, -12, 0, 300, 0, 700});
  lf.push_back(1), lf.push_back(1), lf.push_back(1), lf.push_back(0), lf.push_back(0), lf.push_back(0), lf.push_back(4), lf.push_back(0);
  for (int i = 0; i < 32; ++i) le16(lf, i < 5 ? uint8_t("Arial"[i]) : 0);
  e.rec(0x52, lf);
  e.rec(0x25, ints({1}));
  Bytes text = ints({0, 0, 0, 0, 1, 0, 0, 5, 5, 3, 76, 0x2006, 0, 0, 30, 20, 84});
  le16(text, 'a'), le16(text, 'b'), le16(text, 'c'), le16(text, 0);
  add(text, ints({5, 0, 6, 0, 7, 0}));
  e.rec(0x54, text);
  Bytes grad = ints({0, 0, 0, 0, 3, 1, 2});
  add(grad, ints({0, 0}));
  le16(grad, 0xFF00), le16(grad, 0), le16(grad, 0), le16(grad, 0xFF00);
  add(grad, ints({30, 0}));
  le16(grad, 0), le16(grad, 0xFF00), le16(grad, 0), le16(grad, 0xFF00);
  add(grad, ints({0, 30}));
  le16(grad, 0), le16(grad, 0), le16(grad, 0xFF00), le16(grad, 0xFF00);
  add(grad, ints({0, 1, 2}));
  e.rec(0x76, grad);
  e.rec(0x35, ints({50, 50, 0, 0}));
  e.rec(0x21, {});
  e.rec(0x24, ints({0x3F800000, 0, 0, 0x3F800000, 0x40A00000, 0, 4}));
  e.rec(0x22, ints({-1}));
  const Bytes file = e.file();
  {
    TestAllocator a;
    Surface64 s;
    const PlayStatus st = play_file(a, s, file);
    CHECK(st == PlayStatus::Ok);
    if (st != PlayStatus::Ok)   // which record: the first prefix that does not play
      for (size_t k = 1; k <= e.list.size(); ++k) {
        Emf p;
        for (size_t i = 0; i < k; ++i) p.rec(e.list[i].first, e.list[i].second);
        Surface64 t;
        if (play_file(a, t, p.file()) != PlayStatus::Ok) {
          printf("  the EMF record %zu (type %u) does not play\n", k - 1, e.list[k - 1].first);
          break;
        }
      }
    CHECK(a.live == 0);
  }
  fuzz_file(file);
}

}  // namespace

int main() {
  TestAllocator fonts_allocator;
  {
    font::FontSet fonts(fonts_allocator);
    if (fonts.add_bundled_fonts()) g_fonts = &fonts;
    test_fill_rects();
    test_antialias();
    test_transforms();
    test_clip_and_state();
    test_objects();
    test_continued_object();
    test_region();
    test_gradient_and_hatch();
    test_images();
    test_shapes();
    test_containers();
    test_terminal_server();
    test_text();
    test_emf();
    test_wmf();
    test_robustness();
    g_fonts = nullptr;
  }
  if (g_failed) {
    printf("MetafileTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("MetafileTest: all tests passed\n");
  return 0;
}
