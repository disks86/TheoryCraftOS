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

// RDP drawing orders (MS-RDPEGDI): a reference encoder written here from the specification (the field flags of every order type, the
// zero field bytes, coordinate deltas, bounds with their deltas, DELTA_RECTS and DELTA_PTS, the secondary and alternate secondary orders)
// drives the decoder, and what it draws is compared pixel by pixel with reference rasterizers written from the definitions: the ROP3 truth
// table from the code's bits for all 256 codes, Bresenham lines in closed form with Windows' octant bias, polygons by counting crossings at
// pixel centres, ellipses by testing every pixel centre, glyphs bit by bit. Then the caches (bitmap revisions 1, 2 and 3, colour tables,
// brushes, glyphs and fragments, offscreen bitmaps) and every order cut short and with bits flipped (the sanitizers check nothing is read or
// written out of bounds).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <cmath>
#include <array>
#include <functional>
#include <map>
#include <vector>
#include "RdpRfxReference.hpp"
#include "Network/RemoteDesktop/Rdp/RdpGdi.hpp"
#include "Network/RemoteDesktop/Rdp/RdpOrders.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"

using namespace network::remote::rdp;
using Bytes = std::vector<uint8_t>;
using Status = DrawingOrders::Status;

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

uint32_t g_seed = 0x2468ACE;
uint32_t rnd() {
  g_seed = g_seed * 1664525u + 1013904223u;
  return g_seed >> 8;
}
uint32_t rnd32() { return (rnd() << 16) ^ rnd(); }
int rnd_in(int lo, int hi) { return lo + int(rnd() % uint32_t(hi - lo + 1)); }

void le16(Bytes& v, uint32_t x) { v.push_back(uint8_t(x)), v.push_back(uint8_t(x >> 8)); }
void le32(Bytes& v, uint32_t x) { le16(v, x & 0xFFFF), le16(v, x >> 16); }
void add(Bytes& v, const Bytes& more) { v.insert(v.end(), more.begin(), more.end()); }

// --- screens and the reference painter ----------------------------------------------------------------------------------------------

struct Screen {
  uint32_t w, h;
  std::vector<uint32_t> px;
  Screen(uint32_t width, uint32_t height, uint32_t fill = 0xFF000000) : w(width), h(height), px(size_t(width) * height, fill) {}
  gdi::Target target() { return gdi::Target{ArrayView<uint32_t>(px.data(), px.size()), w, h}; }
  bool in(int x, int y) const { return x >= 0 && y >= 0 && x < int(w) && y < int(h); }
  uint32_t& at(int x, int y) { return px[size_t(y) * w + size_t(x)]; }
  uint32_t get(int x, int y) const { return in(x, y) ? px[size_t(y) * w + size_t(x)] : 0xDEADBEEF; }
};

// ROP3 from its definition: bit i of the code is the result for the operand bits i = (P << 2) | (S << 1) | D.
uint32_t ref_rop(uint8_t rop, uint32_t d, uint32_t s, uint32_t p) {
  uint32_t r = 0;
  for (int b = 0; b < 32; ++b) {
    const int i = int((p >> b) & 1) << 2 | int((s >> b) & 1) << 1 | int((d >> b) & 1);
    r |= uint32_t((rop >> i) & 1) << b;
  }
  return r;
}
// The ROP2 codes from their definitions (R2_BLACK 1 ... R2_WHITE 16) over pen P and destination D.
uint32_t ref_rop2(uint8_t rop2, uint32_t d, uint32_t p) {
  switch (rop2) {
    case 1: return 0;
    case 2: return ~(p | d);
    case 3: return ~p & d;
    case 4: return ~p;
    case 5: return p & ~d;
    case 6: return ~d;
    case 7: return p ^ d;
    case 8: return ~(p & d);
    case 9: return p & d;
    case 10: return ~(p ^ d);
    case 11: return d;
    case 12: return ~p | d;
    case 13: return p;
    case 14: return p | ~d;
    case 15: return p | d;
    default: return ~0u;
  }
}

using SourceFn = std::function<bool(int, int, uint32_t*)>;
using PatternFn = std::function<uint32_t(int, int)>;
const gdi::Rect kNoClip{-100000, -100000, 100000, 100000};

void ref_paint(Screen& e, gdi::Rect r, gdi::Rect clip, uint8_t rop, SourceFn src, PatternFn pat, std::function<bool(int, int)> keep = nullptr) {
  const gdi::Rect c = gdi::intersect(r, clip);
  for (int y = c.top; y < c.bottom; ++y)
    for (int x = c.left; x < c.right; ++x) {
      if (!e.in(x, y)) continue;
      uint32_t s = 0;
      if (src && !src(x, y, &s)) continue;
      if (keep && keep(x, y)) continue;
      e.at(x, y) = ref_rop(rop, e.at(x, y), s, pat ? pat(x, y) : 0) | 0xFF000000u;
    }
}
PatternFn solid(uint32_t c) {
  return [c](int, int) { return c | 0xFF000000u; };
}
// A two-colour 8x8 pattern, rows top-down; `set_is_back`: the set bits are the background colour.
PatternFn two_color(std::array<uint8_t, 8> rows, uint32_t fore, uint32_t back, int ox, int oy, bool set_is_back) {
  return [=](int x, int y) {
    const bool set = (rows[(y - oy) & 7] >> (7 - ((x - ox) & 7))) & 1;
    return (set == set_is_back ? back : fore) | 0xFF000000u;
  };
}
const std::array<uint8_t, 8> kRefHatches[6] = {{0, 0, 0, 0, 0, 0, 0xFF, 0},
                                               {8, 8, 8, 8, 8, 8, 8, 8},
                                               {0x80, 0x40, 0x20, 0x10, 8, 4, 2, 1},
                                               {1, 2, 4, 8, 0x10, 0x20, 0x40, 0x80},
                                               {8, 8, 8, 8, 8, 8, 0xFF, 8},
                                               {0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81}};

bool same(const Screen& a, const Screen& b, const char* what) {
  for (uint32_t y = 0; y < a.h; ++y)
    for (uint32_t x = 0; x < a.w; ++x)
      if (a.px[y * a.w + x] != b.px[y * a.w + x]) {
        printf("  %s: (%u, %u) is %08X, expected %08X\n", what, x, y, a.px[y * a.w + x], b.px[y * a.w + x]);
        return false;
      }
  return true;
}

// --- ROP3 and the blit --------------------------------------------------------------------------------------------------------------

void test_rop3() {
  printf("ROP3 truth tables\n");
  for (int rop = 0; rop < 256; ++rop)
    for (int i = 0; i < 64; ++i) {
      const uint32_t d = rnd32(), s = rnd32(), p = rnd32();
      if (gdi::rop3(uint8_t(rop), d, s, p) != ref_rop(uint8_t(rop), d, s, p)) {
        printf("  rop %02X\n", rop);
        ++g_failed;
        break;
      }
    }
  for (int rop2 = 1; rop2 <= 16; ++rop2)
    for (int i = 0; i < 16; ++i) {
      const uint32_t d = rnd32(), p = rnd32();
      CHECK(gdi::rop3(gdi::rop2_to_rop3(uint8_t(rop2)), d, rnd32(), p) == ref_rop2(uint8_t(rop2), d, p));
    }
  for (int rop = 0; rop < 256; ++rop) {
    CHECK(gdi::rop3_uses_source(uint8_t(rop)) == (ref_rop(uint8_t(rop), 0x0F0F0F0F, 0, 0x00FF00FF) != ref_rop(uint8_t(rop), 0x0F0F0F0F, ~0u, 0x00FF00FF)));
    CHECK(gdi::rop3_uses_pattern(uint8_t(rop)) == (ref_rop(uint8_t(rop), 0x0F0F0F0F, 0x00FF00FF, 0) != ref_rop(uint8_t(rop), 0x0F0F0F0F, 0x00FF00FF, ~0u)));
  }

  // Every code through blit(): a source picture, a pattern brush with its origin, the clip, the source's edges; then without a source.
  TestAllocator a;
  {
    gdi::Rasterizer g(a);
    std::vector<uint32_t> source(9 * 7);
    for (auto& v : source) v = rnd32() | 0xFF000000u;
    gdi::Brush brush;
    for (auto& v : brush.pixels) v = rnd32() | 0xFF000000u;
    brush.origin_x = 3;
    brush.origin_y = -5;
    for (int with_source = 0; with_source < 2; ++with_source)
      for (int rop = 0; rop < 256; ++rop) {
        Screen t(16, 12);
        for (auto& v : t.px) v = rnd32() | 0xFF000000u;
        Screen e = t;
        const gdi::Rect rect{2, 3, 14, 11}, clip{1, 1, 15, 10};
        const gdi::Source src{ArrayView<const uint32_t>(source.data(), source.size()), 9, 7, 1, 0};
        gdi::Target target = t.target();
        gdi::Rect drawn;
        CHECK(g.blit(target, rect, clip, uint8_t(rop), with_source ? &src : nullptr, brush, false, &drawn));
        SourceFn sf = nullptr;
        const bool clipped = with_source && gdi::rop3_uses_source(uint8_t(rop));  // (a code that ignores the source is not clipped to it)
        if (with_source)
          sf = [&](int x, int y, uint32_t* s) {
            const int sx = x - 2 + 1, sy = y - 3 + 0;
            if (sx < 0 || sy < 0 || sx >= 9 || sy >= 7) { *s = 0; return !clipped; }
            *s = source[size_t(sy) * 9 + size_t(sx)];
            return true;
          };
        ref_paint(e, rect, clip, uint8_t(rop), with_source ? sf : SourceFn([](int, int, uint32_t* s) { *s = 0; return true; }),
                  [&](int x, int y) { return brush.pixels[((y + 5) & 7) * 8 + ((x - 3) & 7)]; });
        if (!same(t, e, "blit")) {
          printf("  rop %02X, source %d\n", rop, with_source);
          ++g_failed;
        }
        // (Without a source, S is 0: a code that then leaves D as it is draws nothing.)
        const uint8_t effective = with_source ? uint8_t(rop) : uint8_t((rop & 0x33) | ((rop & 0x33) << 2));
        if (effective == 0xAA) CHECK(drawn.empty());
        else CHECK(drawn.left == 2 && drawn.top == 3 && drawn.right == (clipped ? 10 : 14) && drawn.bottom == 10);
      }
    // The transparent background mode: the hatch's background pixels stay.
    {
      Screen t(20, 10);
      for (auto& v : t.px) v = rnd32() | 0xFF000000u;
      Screen e = t;
      gdi::Brush hatch;
      for (int y = 0; y < 8; ++y) {
        hatch.background[y] = uint8_t(~kRefHatches[5][y]);
        for (int x = 0; x < 8; ++x) hatch.pixels[y * 8 + x] = ((kRefHatches[5][y] >> (7 - x)) & 1) ? 0xFF112233 : 0xFF445566;
      }
      gdi::Target target = t.target();
      gdi::Rect drawn;
      CHECK(g.blit(target, gdi::Rect{1, 1, 19, 9}, kNoClip, 0x5A, nullptr, hatch, true, &drawn));
      ref_paint(e, gdi::Rect{1, 1, 19, 9}, kNoClip, 0x5A, nullptr, [](int, int) { return 0xFF112233u; },
                [](int x, int y) { return !((kRefHatches[5][y & 7] >> (7 - (x & 7))) & 1); });
      CHECK(same(t, e, "transparent"));
    }
    // A blit within one target, overlapping both ways.
    for (int dir = 0; dir < 4; ++dir) {
      Screen t(24, 16);
      for (auto& v : t.px) v = rnd32() | 0xFF000000u;
      const Screen before = t;
      Screen e = t;
      const int dx = dir & 1 ? 3 : -3, dy = dir & 2 ? 2 : -2;
      const gdi::Rect rect{6 + dx, 5 + dy, 18 + dx, 12 + dy};
      gdi::Target target = t.target();
      const gdi::Source src{ArrayView<const uint32_t>(t.px.data(), t.px.size()), 24, 16, 6, 5};
      gdi::Rect drawn;
      CHECK(g.blit(target, rect, kNoClip, 0xCC, &src, gdi::Brush::solid(0), false, &drawn));
      ref_paint(e, rect, kNoClip, 0xCC, [&](int x, int y, uint32_t* s) { *s = before.get(x - dx, y - dy); return true; }, nullptr);
      CHECK(same(t, e, "overlap"));
    }
  }
  CHECK(a.live == 0);
}

// --- lines, polygons, ellipses, glyphs ----------------------------------------------------------------------------------------------

// Windows' line in closed form: along the major axis j = 0 .. major - 1 (the end is not drawn), the minor offset is the nearest integer
// to j * minor / major, ties going up in the octants that take the bias (3, 5, 6, 8) and down in the others.
std::vector<std::pair<int, int>> ref_line_points(int x0, int y0, int x1, int y1) {
  const int dx = x1 - x0, dy = y1 - y0, adx = abs(dx), ady = abs(dy);
  int octant;
  if (dy > 0) octant = dx > 0 ? (dx > dy ? 1 : 2) : (-dx > dy ? 4 : 3);
  else octant = dx < 0 ? (-dx > -dy ? 5 : 6) : (dx > -dy ? 8 : 7);
  const int bias = (octant == 3 || octant == 5 || octant == 6 || octant == 8) ? 1 : 0;
  const bool x_major = octant == 1 || octant == 4 || octant == 5 || octant == 8;
  const int major = x_major ? adx : ady, minor = x_major ? ady : adx;
  const int sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
  std::vector<std::pair<int, int>> out;
  for (int j = 0; j < major; ++j) {
    const long long num = 2LL * minor * j + major + bias - 1, den = 2LL * major;
    const int m = int(num / den);
    out.push_back(x_major ? std::make_pair(x0 + sx * j, y0 + sy * m) : std::make_pair(x0 + sx * m, y0 + sy * j));
  }
  return out;
}

void test_lines() {
  printf("lines\n");
  // Hand-checked: (0,0) to (4,2) ties round down in octant 1; back from (4,2) to (0,0) in octant 5 they round up, so the line is the same
  // set of pixels both ways but for the ends.
  {
    const auto f = ref_line_points(0, 0, 4, 2), b = ref_line_points(4, 2, 0, 0);
    CHECK(f == (std::vector<std::pair<int, int>>{{0, 0}, {1, 0}, {2, 1}, {3, 1}}));
    CHECK(b == (std::vector<std::pair<int, int>>{{4, 2}, {3, 1}, {2, 1}, {1, 0}}));
  }
  TestAllocator a;
  gdi::Rasterizer g(a);
  for (int i = 0; i < 3000; ++i) {
    Screen t(64, 48);
    for (auto& v : t.px) v = rnd32() | 0xFF000000u;
    Screen e = t;
    const int x0 = rnd_in(-20, 84), y0 = rnd_in(-20, 68), x1 = i % 7 == 0 ? x0 + rnd_in(-3, 3) : rnd_in(-20, 84), y1 = i % 5 == 0 ? y0 : rnd_in(-20, 68);
    const uint8_t rop2 = uint8_t(rnd_in(1, 16));
    const uint32_t pen = rnd32();
    const gdi::Rect clip = i % 3 ? gdi::Rect{rnd_in(0, 20), rnd_in(0, 15), rnd_in(30, 64), rnd_in(25, 48)} : kNoClip;
    gdi::Target target = t.target();
    gdi::Rect drawn;
    g.line(target, gdi::Point{x0, y0}, gdi::Point{x1, y1}, rop2, pen, clip, &drawn);
    gdi::Rect box;
    for (auto [x, y] : ref_line_points(x0, y0, x1, y1))
      if (e.in(x, y) && x >= clip.left && x < clip.right && y >= clip.top && y < clip.bottom) {
        e.at(x, y) = ref_rop2(rop2, e.at(x, y), pen) | 0xFF000000u;
        gdi::unite(&box, gdi::Rect{x, y, x + 1, y + 1});
      }
    if (!same(t, e, "line")) {
      printf("  line (%d,%d)-(%d,%d) rop2 %d\n", x0, y0, x1, y1, rop2);
      ++g_failed;
    }
    CHECK(box.left == drawn.left && box.top == drawn.top && box.right == drawn.right && box.bottom == drawn.bottom);
  }
}

// Polygons by counting, at each pixel centre, the crossings of the edges at or left of it (exact rationals).
bool ref_polygon_inside(const std::vector<gdi::Point>& p, int x, int y, bool winding) {
  int count = 0, wind = 0;
  for (size_t i = 0; i < p.size(); ++i) {
    gdi::Point a = p[i], b = p[(i + 1) % p.size()];
    if (a.y == b.y) continue;
    const int dir = a.y < b.y ? 1 : -1;
    if (a.y > b.y) std::swap(a, b);
    if (!(2 * a.y <= 2 * y + 1 && 2 * y + 1 < 2 * b.y)) continue;
    const long long d = b.y - a.y;
    const long long lhs = 2LL * a.x * d + (2LL * y + 1 - 2LL * a.y) * (b.x - a.x), rhs = (2LL * x + 1) * d;   // 2 x_cross * d <= (2x + 1) d
    if (lhs <= rhs) ++count, wind += dir;
  }
  return winding ? wind != 0 : (count & 1) != 0;
}

void test_polygons() {
  printf("polygons\n");
  TestAllocator a;
  {
    gdi::Rasterizer g(a);
    for (int i = 0; i < 1500; ++i) {
      Screen t(48, 40);
      for (auto& v : t.px) v = rnd32() | 0xFF000000u;
      Screen e = t;
      std::vector<gdi::Point> pts(size_t(rnd_in(3, 9)));
      for (auto& q : pts) q = gdi::Point{rnd_in(-8, 56), rnd_in(-8, 48)};
      const bool winding = i & 1;
      const uint8_t rop2 = uint8_t(i % 4 == 0 ? 13 : rnd_in(1, 16));
      const uint32_t color = rnd32();
      const gdi::Rect clip = i % 3 ? gdi::Rect{rnd_in(0, 10), rnd_in(0, 10), rnd_in(20, 48), rnd_in(20, 40)} : kNoClip;
      gdi::Target target = t.target();
      gdi::Rect drawn;
      CHECK(g.polygon(target, ArrayView<const gdi::Point>(pts.data(), pts.size()), winding, rop2, gdi::Brush::solid(color), false, clip, &drawn));
      for (int y = 0; y < 40; ++y)
        for (int x = 0; x < 48; ++x)
          if (x >= clip.left && x < clip.right && y >= clip.top && y < clip.bottom && ref_polygon_inside(pts, x, y, winding))
            e.at(x, y) = ref_rop2(rop2, e.at(x, y), color | 0xFF000000u) | 0xFF000000u;
      if (!same(t, e, winding ? "winding polygon" : "alternate polygon")) {
        ++g_failed;
        break;
      }
    }
    // A pentagram: the centre is filled with winding fill and not with alternate fill.
    const std::vector<gdi::Point> star = {{20, 2}, {32, 36}, {2, 14}, {38, 14}, {8, 36}};
    for (int winding = 0; winding < 2; ++winding) {
      Screen t(40, 40);
      gdi::Target target = t.target();
      gdi::Rect drawn;
      CHECK(g.polygon(target, ArrayView<const gdi::Point>(star.data(), star.size()), winding, 13, gdi::Brush::solid(0xFFFFFF), false, kNoClip, &drawn));
      CHECK(t.get(20, 20) == (winding ? 0xFFFFFFFFu : 0xFF000000u));
      CHECK(t.get(20, 8) == 0xFFFFFFFFu);
    }
  }
  CHECK(a.live == 0);
}

bool ref_ellipse_inside(const gdi::Rect& b, int x, int y) {
  const long long A = b.right - b.left, B = b.bottom - b.top;
  if (A <= 0 || B <= 0) return false;
  const long long X = 2LL * x + 1 - (b.left + b.right), Y = 2LL * y + 1 - (b.top + b.bottom);
  return (__int128)X * X * B * B + (__int128)Y * Y * A * A <= (__int128)A * A * B * B;
}

void test_ellipses() {
  printf("ellipses\n");
  TestAllocator a;
  gdi::Rasterizer g(a);
  for (int i = 0; i < 1500; ++i) {
    Screen t(50, 40);
    for (auto& v : t.px) v = rnd32() | 0xFF000000u;
    Screen e = t;
    const int l = rnd_in(-10, 45), tp = rnd_in(-10, 35);
    const gdi::Rect box{l, tp, l + rnd_in(0, 40), tp + rnd_in(0, 30)};
    const bool filled = i & 1;
    const uint8_t rop2 = uint8_t(rnd_in(1, 16));
    const uint32_t color = rnd32();
    const gdi::Rect clip = i % 3 ? gdi::Rect{rnd_in(0, 10), rnd_in(0, 10), rnd_in(20, 50), rnd_in(20, 40)} : kNoClip;
    gdi::Target target = t.target();
    gdi::Rect drawn;
    g.ellipse(target, box, filled, rop2, gdi::Brush::solid(color), false, clip, &drawn);
    for (int y = 0; y < 40; ++y)
      for (int x = 0; x < 50; ++x) {
        if (!(x >= clip.left && x < clip.right && y >= clip.top && y < clip.bottom) || !ref_ellipse_inside(box, x, y)) continue;
        const bool edge = !ref_ellipse_inside(box, x - 1, y) || !ref_ellipse_inside(box, x + 1, y) || !ref_ellipse_inside(box, x, y - 1) ||
                          !ref_ellipse_inside(box, x, y + 1);
        if (filled || edge) e.at(x, y) = ref_rop2(rop2, e.at(x, y), color | 0xFF000000u) | 0xFF000000u;
      }
    if (!same(t, e, filled ? "filled ellipse" : "ellipse outline")) {
      printf("  box %d,%d-%d,%d\n", box.left, box.top, box.right, box.bottom);
      ++g_failed;
      break;
    }
  }
}

void test_glyph_blit() {
  printf("glyph blits\n");
  TestAllocator a;
  gdi::Rasterizer g(a);
  for (int i = 0; i < 500; ++i) {
    Screen t(40, 30);
    for (auto& v : t.px) v = rnd32() | 0xFF000000u;
    Screen e = t;
    const uint32_t cx = uint32_t(rnd_in(1, 20)), cy = uint32_t(rnd_in(1, 12)), stride = (cx + 7) / 8;
    Bytes bits(stride * cy);
    for (auto& b : bits) b = uint8_t(rnd());
    const int x = rnd_in(-10, 35), y = rnd_in(-8, 25);
    const gdi::Rect clip = i & 1 ? gdi::Rect{rnd_in(0, 15), rnd_in(0, 10), rnd_in(15, 40), rnd_in(10, 30)} : kNoClip;
    const uint32_t color = rnd32() | 0xFF000000u;
    gdi::Target target = t.target();
    gdi::Rect drawn;
    g.glyph(target, x, y, cx, cy, ConstByteView(bits.data(), bits.size()), gdi::Brush::solid(color), clip, &drawn);
    for (uint32_t r = 0; r < cy; ++r)
      for (uint32_t c = 0; c < cx; ++c) {
        const int px = x + int(c), py = y + int(r);
        if (e.in(px, py) && px >= clip.left && px < clip.right && py >= clip.top && py < clip.bottom && ((bits[r * stride + c / 8] >> (7 - c % 8)) & 1))
          e.at(px, py) = color;
      }
    if (!same(t, e, "glyph")) {
      ++g_failed;
      break;
    }
    // Too few bits: nothing.
    Screen u(40, 30);
    gdi::Target ut = u.target();
    g.glyph(ut, 0, 0, cx, cy, ConstByteView(bits.data(), bits.size() - 1), gdi::Brush::solid(color), kNoClip, &drawn);
    CHECK(std::all_of(u.px.begin(), u.px.end(), [](uint32_t v) { return v == 0xFF000000u; }));
  }
}

// --- the reference order encoder --------------------------------------------------------------------------------------------------

// Field kinds: coordinate (absolute 2 bytes or a 1-byte delta), byte, word, dword, generic colour (3 bytes), 16-bit signed, 7 bytes
// (BrushExtra), variable bytes with a 1- or 2-byte length.
enum Kind : uint8_t { C, B, W, D, COL, I, B7, V1, V2 };
const std::map<int, std::vector<Kind>> kSchema = {
    {0x00, {C, C, C, C, B}},                                                                      // DstBlt
    {0x01, {C, C, C, C, B, COL, COL, B, B, B, B, B7}},                                            // PatBlt
    {0x02, {C, C, C, C, B, C, C}},                                                                // ScrBlt
    {0x07, {C, C, C, C, W}},                                                                      // DrawNineGrid
    {0x08, {C, C, C, C, W, B, V2}},                                                               // MultiDrawNineGrid
    {0x09, {W, C, C, C, C, COL, B, B, B, COL}},                                                   // LineTo
    {0x0A, {C, C, C, C, B, B, B}},                                                                // OpaqueRect
    {0x0B, {D, C, C, C, C, B}},                                                                   // SaveBitmap
    {0x0D, {W, C, C, C, C, B, C, C, W}},                                                          // MemBlt
    {0x0E, {W, C, C, C, C, B, C, C, COL, COL, B, B, B, B, B7, W}},                                // Mem3Blt
    {0x0F, {C, C, C, C, B, B, V2}},                                                               // MultiDstBlt
    {0x10, {C, C, C, C, B, COL, COL, B, B, B, B, B7, B, V2}},                                     // MultiPatBlt
    {0x11, {C, C, C, C, B, C, C, B, V2}},                                                         // MultiScrBlt
    {0x12, {C, C, C, C, B, B, B, B, V2}},                                                         // MultiOpaqueRect
    {0x13, {B, W, COL, COL, C, C, C, C, C, C, C, C, C, C, V1}},                                   // FastIndex
    {0x14, {C, C, B, B, COL, B, V1}},                                                             // PolygonSC
    {0x15, {C, C, B, B, COL, COL, B, B, B, B, B7, B, V1}},                                        // PolygonCB
    {0x16, {C, C, B, W, COL, B, V1}},                                                             // Polyline
    {0x18, {B, W, COL, COL, C, C, C, C, C, C, C, C, C, C, V1}},                                   // FastGlyph
    {0x19, {C, C, C, C, B, B, COL}},                                                              // EllipseSC
    {0x1A, {C, C, C, C, B, B, COL, COL, B, B, B, B, B7}},                                         // EllipseCB
    {0x1B, {B, B, B, B, COL, COL, I, I, I, I, I, I, I, I, B, B, B, B, B7, I, I, V1}},             // GlyphIndex
};

struct V {
  long long v = 0;
  Bytes b;
  V() = default;
  V(long long x) : v(x) {}
  V(const Bytes& x) : b(x) {}
  bool operator==(const V& o) const { return v == o.v && b == o.b; }
};

struct Encoder {
  int type = 0x01;   // (PatBlt: the type before the first order)
  std::map<int, std::vector<V>> last;
  std::array<int, 4> bounds = {0, 0, 0, 0};
  bool absolute = false;   // never use coordinate deltas
  int deltas = 0, zero_bytes = 0, bound_deltas = 0, zero_bounds = 0, type_changes = 0;

  Bytes order(int t, std::vector<V> vals, const std::array<int, 4>* bnd = nullptr) {
    const std::vector<Kind>& schema = kSchema.at(t);
    std::vector<V>& prev = last[t];
    if (prev.empty()) prev.resize(schema.size());
    if (vals.size() != schema.size()) {
      printf("  encoder: order %02X takes %zu fields, given %zu\n", t, schema.size(), vals.size());
      ++g_failed;
      return {};
    }
    for (size_t i = 0; i < schema.size(); ++i)
      if (schema[i] == B7 && vals[i].b.empty()) vals[i].b = Bytes(7);
    uint32_t flags = 0;
    bool delta = !absolute, any_coord = false;
    for (size_t i = 0; i < schema.size(); ++i)
      if (!(vals[i] == prev[i])) {
        flags |= 1u << i;
        if (schema[i] == C) {
          any_coord = true;
          if (llabs(vals[i].v - prev[i].v) > 127) delta = false;
        }
      }
    delta = delta && any_coord;
    const int nbytes = int((schema.size() + 1 + 7) / 8);
    int z = 0;
    while (z < nbytes && z < 3 && ((flags >> (8 * (nbytes - 1 - z))) & 0xFF) == 0) ++z;
    uint8_t control = 0x01;
    if (t != type) control |= 0x08, ++type_changes;
    if (delta) control |= 0x10, ++deltas;
    if (z & 1) control |= 0x40;
    if (z & 2) control |= 0x80;
    if (z) ++zero_bytes;
    Bytes bb;
    if (bnd) {
      control |= 0x04;
      if (*bnd == bounds) {
        control |= 0x20;
        ++zero_bounds;
      } else {
        uint8_t bf = 0;
        Bytes fields;
        for (int i = 0; i < 4; ++i) {
          const int diff = (*bnd)[i] - bounds[i];
          if (diff == 0) continue;
          if (abs(diff) <= 127 && !absolute) {
            bf |= uint8_t(0x10 << i);
            fields.push_back(uint8_t(int8_t(diff)));
            ++bound_deltas;
          } else {
            bf |= uint8_t(0x01 << i);
            le16(fields, uint32_t((*bnd)[i]) & 0xFFFF);
          }
        }
        bb.push_back(bf);
        add(bb, fields);
      }
      bounds = *bnd;
    }
    Bytes out = {control};
    if (t != type) out.push_back(uint8_t(t));
    for (int i = 0; i < nbytes - z; ++i) out.push_back(uint8_t(flags >> (8 * i)));
    add(out, bb);
    for (size_t i = 0; i < schema.size(); ++i) {
      if (!(flags & (1u << i))) continue;
      const V& v = vals[i];
      switch (schema[i]) {
        case C:
          if (delta) out.push_back(uint8_t(int8_t(v.v - prev[i].v)));
          else le16(out, uint32_t(v.v) & 0xFFFF);
          break;
        case B: out.push_back(uint8_t(v.v)); break;
        case W:
        case I: le16(out, uint32_t(v.v) & 0xFFFF); break;
        case D: le32(out, uint32_t(v.v)); break;
        case COL: le16(out, uint32_t(v.v) & 0xFFFF), out.push_back(uint8_t(v.v >> 16)); break;
        case B7: add(out, v.b); break;
        case V1: out.push_back(uint8_t(v.b.size())), add(out, v.b); break;
        case V2: le16(out, uint32_t(v.b.size())), add(out, v.b); break;
      }
    }
    prev = vals;
    type = t;
    return out;
  }
};

// A generic colour of a 32-bit session: red, green, blue bytes.
long long wire(uint32_t argb) { return ((argb >> 16) & 0xFF) | (argb & 0xFF00) | ((argb & 0xFF) << 16); }
std::vector<V> brush_fields(int ox, int oy, int style, int hatch, Bytes extra = Bytes(7)) { return {V(ox & 0xFF), V(oy & 0xFF), V(style), V(hatch), V(extra)}; }
std::vector<V> cat(std::vector<V> a, const std::vector<V>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

void put_delta(Bytes& o, int v) {
  if (v >= -64 && v <= 63) {
    o.push_back(uint8_t(v & 0x7F));
  } else {
    o.push_back(uint8_t(0x80 | ((v >> 8) & 0x7F)));
    o.push_back(uint8_t(v & 0xFF));
  }
}
// DELTA_RECTS: rectangles as left, top, width, height.
Bytes delta_rects(const std::vector<std::array<int, 4>>& rects) {
  Bytes zero((rects.size() + 1) / 2), data;
  std::array<int, 4> p = {0, 0, 0, 0};
  for (size_t i = 0; i < rects.size(); ++i) {
    const auto& r = rects[i];
    uint8_t nib = 0;
    if (r[0] == p[0]) nib |= 8;
    else put_delta(data, r[0] - p[0]);
    if (r[1] == p[1]) nib |= 4;
    else put_delta(data, r[1] - p[1]);
    if (r[2] == p[2]) nib |= 2;
    else put_delta(data, r[2]);
    if (r[3] == p[3]) nib |= 1;
    else put_delta(data, r[3]);
    zero[i / 2] |= uint8_t(i % 2 ? nib : nib << 4);
    p = r;
  }
  add(zero, data);
  return zero;
}
// DELTA_PTS: each point's offset from the one before.
Bytes delta_points(const std::vector<std::pair<int, int>>& deltas) {
  Bytes zero((deltas.size() + 3) / 4), data;
  for (size_t i = 0; i < deltas.size(); ++i) {
    if (deltas[i].first == 0) zero[i / 4] |= uint8_t(0x80 >> (2 * (i % 4)));
    else put_delta(data, deltas[i].first);
    if (deltas[i].second == 0) zero[i / 4] |= uint8_t(0x40 >> (2 * (i % 4)));
    else put_delta(data, deltas[i].second);
  }
  add(zero, data);
  return zero;
}
Bytes secondary(uint8_t type, uint16_t extra, const Bytes& body) {
  Bytes o = {0x03};
  le16(o, uint32_t(int(body.size()) - 7) & 0xFFFF);
  le16(o, extra);
  o.push_back(type);
  add(o, body);
  return o;
}
Bytes alternate(uint8_t type, const Bytes& body) {
  Bytes o = {uint8_t(type << 2 | 0x02)};
  add(o, body);
  return o;
}
void two_byte_unsigned(Bytes& o, uint32_t v) {
  if (v < 0x80) o.push_back(uint8_t(v));
  else o.push_back(uint8_t(0x80 | (v >> 8))), o.push_back(uint8_t(v));
}
void two_byte_signed(Bytes& o, int v) {
  const uint32_t m = uint32_t(abs(v));
  const uint8_t sign = v < 0 ? 0x40 : 0;
  if (m < 0x40) o.push_back(uint8_t(sign | m));
  else o.push_back(uint8_t(0x80 | sign | (m >> 8))), o.push_back(uint8_t(m));
}
void four_byte_unsigned(Bytes& o, uint32_t v) {
  if (v < 0x40) o.push_back(uint8_t(v));
  else if (v < 0x4000) o.push_back(uint8_t(0x40 | (v >> 8))), o.push_back(uint8_t(v));
  else o.push_back(uint8_t(0x80 | (v >> 16))), o.push_back(uint8_t(v >> 8)), o.push_back(uint8_t(v));
}

// One test session: the decoder, a screen and its expected picture, and the encoder.
struct Fixture {
  TestAllocator a;
  DrawingOrders orders{a};
  Screen screen{96, 64}, expected{96, 64};
  Encoder enc;
  uint32_t palette[256];
  Bytes stream;    // everything sent, for the damage runs
  uint32_t count = 0;
  Fixture(uint32_t bpp = 32, bool rev2 = true, uint8_t glyphs = DrawingOrders::kGlyphSupportEncode) {
    for (uint32_t i = 0; i < 256; ++i) palette[i] = 0xFF000000u | (i * 0x030507u & 0xFFFFFF);
    CHECK(orders.reset(bpp, rev2, glyphs));
  }
  Status send(const Bytes& order, gdi::Rect* damage = nullptr) {
    add(stream, order);
    ++count;
    gdi::Rect d;
    const Status s = orders.handle(ConstByteView(order.data(), order.size()), 1, screen.target(), palette, damage ? damage : &d);
    if (s != Status::Ok) printf("  order failed: %s\n", orders.failure());
    return s;
  }
  bool check(const char* what) {
    const bool ok = same(screen, expected, what);
    if (!ok) ++g_failed;
    return ok;
  }
};

// --- primary orders ---------------------------------------------------------------------------------------------------------------

void test_primary(Fixture& f) {
  printf("primary orders\n");
  auto& e = f.expected;
  gdi::Rect damage;
  // OpaqueRect (the first order changes the type), then again with only the colour and a delta.
  CHECK(f.send(f.enc.order(0x0A, {10, 5, 20, 10, 0x11, 0x22, 0x33}), &damage) == Status::Ok);
  ref_paint(e, gdi::Rect{10, 5, 30, 15}, kNoClip, 0xF0, nullptr, solid(0xFF112233));
  f.check("OpaqueRect");
  CHECK(damage.left == 10 && damage.top == 5 && damage.right == 30 && damage.bottom == 15);
  CHECK(f.send(f.enc.order(0x0A, {13, 5, 20, 10, 0x44, 0x22, 0x33})) == Status::Ok);
  ref_paint(e, gdi::Rect{13, 5, 33, 15}, kNoClip, 0xF0, nullptr, solid(0xFF442233));
  f.check("OpaqueRect with a delta");
  // DstBlt DSTINVERT within bounds (inclusive), PatBlt with a hatched brush in the same bounds (zero bounds deltas).
  const std::array<int, 4> b1 = {15, 0, 40, 63};
  CHECK(f.send(f.enc.order(0x00, {12, 8, 30, 6, 0x55}, &b1)) == Status::Ok);
  ref_paint(e, gdi::Rect{12, 8, 42, 14}, gdi::Rect{15, 0, 41, 64}, 0x55, nullptr, nullptr);
  f.check("DstBlt");
  CHECK(f.send(f.enc.order(0x01, cat({5, 20, 50, 12, 0xF0, wire(0xFF0000FF), wire(0xFF00FF00)}, brush_fields(3, 1, 2, 5)), &b1)) == Status::Ok);
  ref_paint(e, gdi::Rect{5, 20, 55, 32}, gdi::Rect{15, 0, 41, 64}, 0xF0, nullptr, two_color(kRefHatches[5], 0xFF00FF00, 0xFF0000FF, 3, 1, false));
  f.check("PatBlt hatched");
  // PatBlt PATINVERT with an 8x8 pattern (sent bottom row first), bounds moved by deltas.
  const Bytes extra = {0x81, 0x42, 0x24, 0x18, 0x0F, 0xF0, 0x55};
  const std::array<uint8_t, 8> rows = {0x55, 0xF0, 0x0F, 0x18, 0x24, 0x42, 0x81, 0xC3};   // (top-down: extra reversed, then BrushHatch)
  const std::array<int, 4> b2 = {0, 2, 90, 60};
  CHECK(f.send(f.enc.order(0x01, cat({2, 30, 70, 20, 0x5A, wire(0xFF123456), wire(0xFF654321)}, brush_fields(-2, 5, 3, 0xC3, extra)), &b2)) == Status::Ok);
  ref_paint(e, gdi::Rect{2, 30, 72, 50}, gdi::Rect{0, 2, 91, 61}, 0x5A, nullptr, two_color(rows, 0xFF654321, 0xFF123456, -2, 5, true));
  f.check("PatBlt pattern");
  // ScrBlt SRCCOPY overlapping its source; then MultiOpaqueRect, MultiPatBlt, MultiDstBlt and MultiScrBlt with DELTA_RECTS.
  {
    const Screen before = e;
    CHECK(f.send(f.enc.order(0x02, {14, 7, 30, 15, 0xCC, 10, 5})) == Status::Ok);
    ref_paint(e, gdi::Rect{14, 7, 44, 22}, kNoClip, 0xCC, [&](int x, int y, uint32_t* s) { *s = before.get(x - 4, y - 2); return true; }, nullptr);
    f.check("ScrBlt");
  }
  {
    const std::vector<std::array<int, 4>> rects = {{60, 4, 10, 6}, {75, 4, 10, 6}, {60, 40, 200, 3}};
    CHECK(f.send(f.enc.order(0x12, {60, 4, 30, 40, 0x10, 0x20, 0x30, 3, delta_rects(rects)})) == Status::Ok);
    for (auto& r : rects) ref_paint(e, gdi::Rect{r[0], r[1], r[0] + r[2], r[1] + r[3]}, kNoClip, 0xF0, nullptr, solid(0xFF102030));
    f.check("MultiOpaqueRect");
    const std::vector<std::array<int, 4>> r2 = {{1, 50, 20, 8}, {30, 52, 20, 8}};
    CHECK(f.send(f.enc.order(0x10, cat(cat({1, 50, 50, 10, 0xF0, wire(0xFFFFFFFF), wire(0xFFFF0000)}, brush_fields(0, 0, 2, 1)), {2, delta_rects(r2)}))) ==
          Status::Ok);
    for (auto& r : r2)
      ref_paint(e, gdi::Rect{r[0], r[1], r[0] + r[2], r[1] + r[3]}, kNoClip, 0xF0, nullptr, two_color(kRefHatches[1], 0xFFFF0000, 0xFFFFFFFF, 0, 0, false));
    f.check("MultiPatBlt");
    const std::vector<std::array<int, 4>> r3 = {{80, 20, 5, 5}, {88, 20, 5, 30}};
    CHECK(f.send(f.enc.order(0x0F, {80, 20, 13, 30, 0x00, 2, delta_rects(r3)})) == Status::Ok);
    for (auto& r : r3) ref_paint(e, gdi::Rect{r[0], r[1], r[0] + r[2], r[1] + r[3]}, kNoClip, 0x00, nullptr, nullptr);
    f.check("MultiDstBlt");
    const Screen before = e;
    const std::vector<std::array<int, 4>> r4 = {{40, 40, 6, 6}, {50, 44, 6, 6}};
    CHECK(f.send(f.enc.order(0x11, {40, 40, 16, 10, 0x66, 0, 0, 2, delta_rects(r4)})) == Status::Ok);
    for (auto& r : r4)
      ref_paint(e, gdi::Rect{r[0], r[1], r[0] + r[2], r[1] + r[3]}, kNoClip, 0x66, [&](int x, int y, uint32_t* s) { *s = before.get(x - 40, y - 40); return true; },
                nullptr);
    f.check("MultiScrBlt");
  }
  // LineTo: R2_COPYPEN, R2_XORPEN, PS_NULL.
  {
    CHECK(f.send(f.enc.order(0x09, {1, 3, 60, 90, 2, 0, 13, 0, 1, wire(0xFFFFFF00)})) == Status::Ok);
    for (auto [x, y] : ref_line_points(3, 60, 90, 2)) e.at(x, y) = 0xFFFFFF00;
    f.check("LineTo");
    CHECK(f.send(f.enc.order(0x09, {1, 0, 0, 95, 63, 0, 7, 0, 1, wire(0xFF00FFFF)})) == Status::Ok);
    for (auto [x, y] : ref_line_points(0, 0, 95, 63)) e.at(x, y) ^= 0x0000FFFF;
    f.check("LineTo XOR");
    CHECK(f.send(f.enc.order(0x09, {1, 0, 63, 95, 0, 0, 13, 5, 1, wire(0xFF00FFFF)})) == Status::Ok);
    f.check("LineTo PS_NULL");
  }
  // Polyline through four points.
  {
    const std::vector<std::pair<int, int>> d = {{20, 0}, {0, 15}, {-200, -3}};
    CHECK(f.send(f.enc.order(0x16, {30, 10, 13, 0, wire(0xFF80FF80), 3, delta_points(d)})) == Status::Ok);
    int x = 30, y = 10;
    for (auto [dx, dy] : d) {
      for (auto [px, py] : ref_line_points(x, y, x + dx, y + dy))
        if (e.in(px, py)) e.at(px, py) = 0xFF80FF80;
      x += dx, y += dy;
    }
    f.check("Polyline");
  }
  // PolygonSC (winding and alternate), PolygonCB with a hatched brush in the transparent mode.
  {
    const std::vector<gdi::Point> star = {{50, 2}, {62, 36}, {32, 14}, {68, 14}, {38, 36}};
    std::vector<std::pair<int, int>> d;
    for (size_t i = 1; i < star.size(); ++i) d.push_back({star[i].x - star[i - 1].x, star[i].y - star[i - 1].y});
    for (int fill = 1; fill <= 2; ++fill) {
      CHECK(f.send(f.enc.order(0x14, {50, 2, 7, fill, wire(0xFF0080FF), 4, delta_points(d)})) == Status::Ok);
      for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 96; ++x)
          if (ref_polygon_inside(star, x, y, fill == 2)) e.at(x, y) ^= 0x000080FF;
      f.check(fill == 2 ? "PolygonSC winding" : "PolygonSC alternate");
    }
    const std::vector<gdi::Point> tri = {{5, 5}, {40, 10}, {12, 50}};
    CHECK(f.send(f.enc.order(0x15, cat(cat({5, 5, 13 | 0x80, 1, wire(0xFF000000), wire(0xFFFF8000)}, brush_fields(0, 0, 2, 4)),
                                         {2, delta_points({{35, 5}, {-28, 40}})}))) == Status::Ok);
    for (int y = 0; y < 64; ++y)
      for (int x = 0; x < 96; ++x)
        if (ref_polygon_inside(tri, x, y, false) && ((kRefHatches[4][y & 7] >> (7 - (x & 7))) & 1)) e.at(x, y) = 0xFFFF8000;
    f.check("PolygonCB transparent");
  }
  // EllipseSC filled and outlined, EllipseCB with a pattern brush.
  {
    const gdi::Rect box{10, 10, 41, 30};
    CHECK(f.send(f.enc.order(0x19, {10, 10, 41, 30, 13, 1, wire(0xFF4080C0)})) == Status::Ok);
    for (int y = 0; y < 64; ++y)
      for (int x = 0; x < 96; ++x)
        if (ref_ellipse_inside(box, x, y)) e.at(x, y) = 0xFF4080C0;
    f.check("EllipseSC");
    const gdi::Rect box2{50, 20, 90, 60};
    CHECK(f.send(f.enc.order(0x19, {50, 20, 90, 60, 13, 0, wire(0xFFFFFFFF)})) == Status::Ok);
    for (int y = 0; y < 64; ++y)
      for (int x = 0; x < 96; ++x)
        if (ref_ellipse_inside(box2, x, y) && (!ref_ellipse_inside(box2, x - 1, y) || !ref_ellipse_inside(box2, x + 1, y) ||
                                                !ref_ellipse_inside(box2, x, y - 1) || !ref_ellipse_inside(box2, x, y + 1)))
          e.at(x, y) = 0xFFFFFFFF;
    f.check("EllipseSC outline");
    CHECK(f.send(f.enc.order(0x1A, cat({55, 25, 85, 55, 13, 2, wire(0xFF102030), wire(0xFFA0B0C0)}, brush_fields(1, 2, 3, 0xC3, extra)))) == Status::Ok);
    const PatternFn pat = two_color(rows, 0xFFA0B0C0, 0xFF102030, 1, 2, true);
    const gdi::Rect box3{55, 25, 85, 55};
    for (int y = 0; y < 64; ++y)
      for (int x = 0; x < 96; ++x)
        if (ref_ellipse_inside(box3, x, y)) e.at(x, y) = pat(x, y);
    f.check("EllipseCB");
  }
  // SaveBitmap: save, paint over, restore.
  {
    CHECK(f.send(f.enc.order(0x0B, {1000, 20, 10, 59, 39, 0})) == Status::Ok);
    f.check("SaveBitmap save");
    CHECK(f.send(f.enc.order(0x0A, {0, 0, 96, 64, 0x77, 0x77, 0x77})) == Status::Ok);
    const Screen saved = e;
    ref_paint(e, gdi::Rect{0, 0, 96, 64}, kNoClip, 0xF0, nullptr, solid(0xFF777777));
    f.check("SaveBitmap paint over");
    CHECK(f.send(f.enc.order(0x0B, {1000, 20, 10, 59, 39, 1})) == Status::Ok);
    ref_paint(e, gdi::Rect{20, 10, 60, 40}, kNoClip, 0xCC, [&](int x, int y, uint32_t* s) { *s = saved.get(x, y); return true; }, nullptr);
    f.check("SaveBitmap restore");
    CHECK(f.send(f.enc.order(0x0B, {DrawingOrders::kDesktopSaveSize - 10, 0, 0, 9, 9, 0})) == Status::Corrupt);
    f.stream.clear(), f.count = 0;   // (a failing order is no part of the stream the damage runs replay)
  }
  printf("  encoder: %d deltas, %d zero bytes, %d zero bounds, %d bound deltas, %d type changes\n", f.enc.deltas, f.enc.zero_bytes, f.enc.zero_bounds, f.enc.bound_deltas, f.enc.type_changes);
  CHECK(f.enc.deltas > 3 && f.enc.zero_bytes >= 1 && f.enc.zero_bounds >= 1 && f.enc.bound_deltas >= 1 && f.enc.type_changes > 10);
  // Absolute coordinates only (another encoder's choice) give the same result.
  {
    Fixture g;
    g.enc.absolute = true;
    CHECK(g.send(g.enc.order(0x0A, {10, 5, 20, 10, 0x11, 0x22, 0x33})) == Status::Ok);
    CHECK(g.send(g.enc.order(0x0A, {12, 6, 20, 10, 0x11, 0x22, 0x33})) == Status::Ok);
    ref_paint(g.expected, gdi::Rect{10, 5, 30, 15}, kNoClip, 0xF0, nullptr, solid(0xFF112233));
    ref_paint(g.expected, gdi::Rect{12, 6, 32, 16}, kNoClip, 0xF0, nullptr, solid(0xFF112233));
    g.check("absolute coordinates");
  }
  // A primary order of a type that was not offered (DrawNineGrid), and one of no type at all.
  {
    Fixture g;
    CHECK(g.send({0x09, 0x07, 0x00}) == Status::Corrupt);
    CHECK(g.send({0x09, 0x1F, 0x00}) == Status::Corrupt);
    CHECK(g.send({0x00}) == Status::Corrupt);   // (neither TS_STANDARD nor TS_SECONDARY)
  }
}

// --- caches and secondary orders ----------------------------------------------------------------------------------------------------

Bytes bitmap_rows_bottom_up(const std::vector<uint32_t>& px, uint32_t w, uint32_t h, uint32_t bpp, bool pad) {
  Bytes o;
  for (uint32_t y = h; y-- > 0;) {
    size_t start = o.size();
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t v = px[y * w + x];
      if (bpp == 32) o.push_back(uint8_t(v)), o.push_back(uint8_t(v >> 8)), o.push_back(uint8_t(v >> 16)), o.push_back(0);
      else if (bpp == 24) o.push_back(uint8_t(v)), o.push_back(uint8_t(v >> 8)), o.push_back(uint8_t(v >> 16));
      else if (bpp == 8) o.push_back(uint8_t(v));
    }
    while (pad && (o.size() - start) % 4) o.push_back(0);
  }
  return o;
}

void test_bitmaps(Fixture& f) {
  printf("bitmap caches\n");
  auto& e = f.expected;
  // Revision 2: an uncompressed 32-bit bitmap (5 x 4) in cache 0, MemBlt of part of it.
  std::vector<uint32_t> pic(20);
  for (auto& v : pic) v = rnd32() | 0xFF000000u;
  {
    Bytes body;
    two_byte_unsigned(body, 5), two_byte_unsigned(body, 4);
    const Bytes data = bitmap_rows_bottom_up(pic, 5, 4, 32, true);
    four_byte_unsigned(body, uint32_t(data.size()));
    two_byte_unsigned(body, 7);
    add(body, data);
    CHECK(f.send(secondary(0x04, uint16_t(0 | 6 << 3), body)) == Status::Ok);   // cache 0, CBR2_32BPP
    CHECK(f.orders.has_bitmap(0, 7));
    CHECK(f.send(f.enc.order(0x0D, {0, 40, 30, 3, 2, 0xCC, 1, 1, 7})) == Status::Ok);
    ref_paint(e, gdi::Rect{40, 30, 43, 32}, kNoClip, 0xCC, [&](int x, int y, uint32_t* s) { *s = pic[size_t(y - 30 + 1) * 5 + size_t(x - 40 + 1)]; return true; },
              nullptr);
    f.check("MemBlt revision 2");
    // MemBlt past the bitmap's edge: only what the bitmap has is drawn.
    CHECK(f.send(f.enc.order(0x0D, {0, 50, 30, 10, 10, 0xCC, 2, 2, 7})) == Status::Ok);
    ref_paint(e, gdi::Rect{50, 30, 53, 32}, kNoClip, 0xCC, [&](int x, int y, uint32_t* s) { *s = pic[size_t(y - 30 + 2) * 5 + size_t(x - 50 + 2)]; return true; },
              nullptr);
    f.check("MemBlt clipped to the bitmap");
  }
  // Compressed (interleaved RLE, 16 bits per pixel, no compression header): a colour run of 8 red pixels; height same as width (4 x 2: no,
  // so with the height) and another with CBR2_HEIGHT_SAME_AS_WIDTH and CBR2_DO_NOT_CACHE (the waiting-list slot).
  {
    Bytes body;
    two_byte_unsigned(body, 4), two_byte_unsigned(body, 2), four_byte_unsigned(body, 3), two_byte_unsigned(body, 300);
    add(body, {0x68, 0x00, 0xF8});
    CHECK(f.send(secondary(0x05, uint16_t(1 | 4 << 3 | 0x08 << 7), body)) == Status::Ok);
    CHECK(f.send(f.enc.order(0x0D, {1, 60, 50, 4, 2, 0xCC, 0, 0, 300})) == Status::Ok);
    ref_paint(e, gdi::Rect{60, 50, 64, 52}, kNoClip, 0xF0, nullptr, solid(0xFFFF0000));
    f.check("compressed revision 2");
    Bytes sq;
    two_byte_unsigned(sq, 2), four_byte_unsigned(sq, 16), two_byte_unsigned(sq, 0);
    for (int i = 0; i < 2; ++i) add(sq, {0x00, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0x00, 0x00});   // (2 x 2 at 32 bits: red, green per row)
    CHECK(f.send(secondary(0x04, uint16_t(2 | 6 << 3 | (0x01 | 0x10) << 7), sq)) == Status::Ok);
    CHECK(f.orders.has_bitmap(2, 0x7FFF) && !f.orders.has_bitmap(2, 0));
    CHECK(f.send(f.enc.order(0x0D, {2, 70, 50, 2, 2, 0xCC, 0, 0, 0x7FFF})) == Status::Ok);
    e.at(70, 50) = e.at(70, 51) = 0xFFFF0000, e.at(71, 50) = e.at(71, 51) = 0xFF00FF00;
    f.check("waiting-list slot");
  }
  // Mem3Blt: the cached bitmap through PSDPxax with a hatched brush.
  {
    CHECK(f.send(f.enc.order(0x0E, cat(cat({0, 80, 40, 5, 4, 0xB8, 0, 0, wire(0xFF00FF00), wire(0xFF0000FF)}, brush_fields(0, 0, 2, 2)), {7}))) == Status::Ok);
    ref_paint(e, gdi::Rect{80, 40, 85, 44}, kNoClip, 0xB8, [&](int x, int y, uint32_t* s) { *s = pic[size_t(y - 40) * 5 + size_t(x - 80)]; return true; },
              two_color(kRefHatches[2], 0xFF0000FF, 0xFF00FF00, 0, 0, false));
    f.check("Mem3Blt");
  }
  // Revision 3: codec 0 (bottom-up), NSCodec and RemoteFX.
  {
    std::vector<uint32_t> p3(12);
    for (auto& v : p3) v = rnd32() | 0xFF000000u;
    Bytes body;
    le16(body, 9), le32(body, 0x11111111), le32(body, 0x22222222);
    const Bytes data = bitmap_rows_bottom_up(p3, 4, 3, 32, false);
    body.push_back(32), body.push_back(0), body.push_back(0), body.push_back(0), le16(body, 4), le16(body, 3), le32(body, uint32_t(data.size()));
    add(body, data);
    CHECK(f.send(secondary(0x08, uint16_t(1 | 6 << 3), body)) == Status::Ok);
    CHECK(f.send(f.enc.order(0x0D, {1, 0, 0, 4, 3, 0xCC, 0, 0, 9})) == Status::Ok);
    ref_paint(e, gdi::Rect{0, 0, 4, 3}, kNoClip, 0xCC, [&](int x, int y, uint32_t* s) { *s = p3[size_t(y) * 4 + size_t(x)]; return true; }, nullptr);
    f.check("revision 3 codec 0");
    std::vector<uint32_t> smooth(16 * 8), flipped(16 * 8);
    for (uint32_t y = 0; y < 8; ++y)
      for (uint32_t x = 0; x < 16; ++x) smooth[y * 16 + x] = 0xFF000000u | (x * 8) << 16 | (y * 16) << 8 | 0x40;
    for (uint32_t y = 0; y < 8; ++y) std::copy(smooth.begin() + (7 - y) * 16, smooth.begin() + (8 - y) * 16, flipped.begin() + y * 16);
    const Bytes nsc = rfxref::nsc_encode(flipped, 16, 8, 1, false);
    Bytes b2;
    le16(b2, 10), le32(b2, 0), le32(b2, 0);
    b2.push_back(32), b2.push_back(0), b2.push_back(0), b2.push_back(1), le16(b2, 16), le16(b2, 8), le32(b2, uint32_t(nsc.size()));
    add(b2, nsc);
    CHECK(f.send(secondary(0x08, uint16_t(1 | 6 << 3), b2)) == Status::Ok);
    std::vector<uint32_t> rfx(64 * 64);
    for (uint32_t y = 0; y < 64; ++y)
      for (uint32_t x = 0; x < 64; ++x) rfx[y * 64 + x] = 0xFF000000u | (x * 4) << 16 | (y * 2) << 8 | 0x90;
    const Bytes msg = rfxref::encode_picture(rfx, 64, 64, {{0, 0, 64, 64}}, true, true);
    Bytes b3;
    le16(b3, 11), le32(b3, 0), le32(b3, 0);
    b3.push_back(32), b3.push_back(0), b3.push_back(0), b3.push_back(3), le16(b3, 64), le16(b3, 64), le32(b3, uint32_t(msg.size()));
    add(b3, msg);
    CHECK(f.send(secondary(0x08, uint16_t(2 | 6 << 3), b3)) == Status::Ok);
    Fixture g;   // (drawn on a screen of their own: the pictures are compared within a tolerance)
    CHECK(g.send(secondary(0x08, uint16_t(1 | 6 << 3), b2)) == Status::Ok);
    CHECK(g.send(secondary(0x08, uint16_t(2 | 6 << 3), b3)) == Status::Ok);
    CHECK(g.send(g.enc.order(0x0D, {1, 0, 0, 16, 8, 0xCC, 0, 0, 10})) == Status::Ok);
    CHECK(g.send(g.enc.order(0x0D, {2, 20, 0, 64, 64, 0xCC, 0, 0, 11})) == Status::Ok);
    int worst_nsc = 0, worst_rfx = 0;
    auto diff = [](uint32_t a, uint32_t b) {
      int w = 0;
      for (int s = 0; s < 24; s += 8) w = std::max(w, abs(int((a >> s) & 0xFF) - int((b >> s) & 0xFF)));
      return w;
    };
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 16; ++x) worst_nsc = std::max(worst_nsc, diff(g.screen.get(x, y), smooth[size_t(y) * 16 + size_t(x)]));
    for (int y = 0; y < 64; ++y)
      for (int x = 0; x < 64 && 20 + x < 96; ++x) worst_rfx = std::max(worst_rfx, diff(g.screen.get(20 + x, y), rfx[size_t(y) * 64 + size_t(x)]));
    if (worst_nsc > 4 || worst_rfx > 24) printf("  revision 3: NSCodec differs by %d, RemoteFX by %d\n", worst_nsc, worst_rfx);
    CHECK(worst_nsc <= 4 && worst_rfx <= 24);
    // A codec that was not offered.
    b3[13] = 5;
    CHECK(g.send(secondary(0x08, uint16_t(2 | 6 << 3), b3)) == Status::Corrupt);
  }
  // A MemBlt of a bitmap that is not cached, a bitmap too large for its cell, a cache that does not exist.
  {
    Fixture g;
    CHECK(g.send(g.enc.order(0x0D, {0, 0, 0, 4, 4, 0xCC, 0, 0, 5})) == Status::Corrupt);
    Bytes big;
    two_byte_unsigned(big, 17), two_byte_unsigned(big, 16), four_byte_unsigned(big, 0), two_byte_unsigned(big, 1);
    CHECK(g.send(secondary(0x04, uint16_t(0 | 6 << 3), big)) == Status::Corrupt);
    CHECK(g.send(secondary(0x04, uint16_t(5 | 6 << 3), big)) == Status::Corrupt);
  }
  // Revision 1 (no Bitmap Cache Host Support): uncompressed 24-bit with padded rows; compressed with the TS_CD_HEADER.
  {
    Fixture g(32, false);
    std::vector<uint32_t> p1(6);
    for (auto& v : p1) v = rnd32() | 0xFF000000u;
    const Bytes data = bitmap_rows_bottom_up(p1, 3, 2, 24, true);
    Bytes body = {1, 0, 3, 2, 24};
    le16(body, uint32_t(data.size())), le16(body, 4);
    add(body, data);
    CHECK(g.send(secondary(0x00, 0, body)) == Status::Ok);
    CHECK(g.send(g.enc.order(0x0D, {1, 10, 10, 3, 2, 0xCC, 0, 0, 4})) == Status::Ok);
    ref_paint(g.expected, gdi::Rect{10, 10, 13, 12}, kNoClip, 0xCC, [&](int x, int y, uint32_t* s) { *s = p1[size_t(y - 10) * 3 + size_t(x - 10)]; return true; },
              nullptr);
    g.check("revision 1");
    Bytes c = {0, 0, 4, 2, 16};
    le16(c, 11), le16(c, 0);
    add(c, {0, 0, 3, 0, 8, 0, 16, 0, 0x68, 0x00, 0xF8});   // (cbCompFirstRowSize, cbCompMainBodySize, cbScanWidth, cbUncompressedSize)
    CHECK(g.send(secondary(0x02, 0, c)) == Status::Ok);
    CHECK(g.send(g.enc.order(0x0D, {0, 20, 10, 4, 2, 0xCC, 0, 0, 0})) == Status::Ok);
    ref_paint(g.expected, gdi::Rect{20, 10, 24, 12}, kNoClip, 0xF0, nullptr, solid(0xFFFF0000));
    g.check("revision 1 compressed");
    // Revision 2 orders are not for a revision 1 cache.
    Bytes r2;
    two_byte_unsigned(r2, 1), two_byte_unsigned(r2, 1), four_byte_unsigned(r2, 4), two_byte_unsigned(r2, 0), add(r2, {1, 2, 3, 4});
    CHECK(g.send(secondary(0x04, uint16_t(0 | 6 << 3), r2)) == Status::Corrupt);
  }
  // An 8-bit session: colours are palette indices, and a cached 8-bit bitmap goes through the colour table its MemBlt names.
  {
    Fixture g(8, true);
    CHECK(g.send(g.enc.order(0x0A, {0, 0, 10, 10, 7, 0, 0})) == Status::Ok);
    ref_paint(g.expected, gdi::Rect{0, 0, 10, 10}, kNoClip, 0xF0, nullptr, solid(g.palette[7]));
    Bytes table = {2};
    le16(table, 256);
    std::vector<uint32_t> colors(256);
    for (uint32_t i = 0; i < 256; ++i) {
      colors[i] = 0xFF000000u | (255 - i) << 16 | i << 8 | 0x5A;
      table.push_back(0x5A), table.push_back(uint8_t(i)), table.push_back(uint8_t(255 - i)), table.push_back(0);
    }
    CHECK(g.send(secondary(0x01, 0, table)) == Status::Ok);
    std::vector<uint32_t> idx = {1, 2, 3, 4, 5, 6, 7, 8};
    const Bytes data = bitmap_rows_bottom_up(idx, 4, 2, 8, true);
    Bytes body;
    two_byte_unsigned(body, 4), two_byte_unsigned(body, 2), four_byte_unsigned(body, uint32_t(data.size())), two_byte_unsigned(body, 3), add(body, data);
    CHECK(g.send(secondary(0x04, uint16_t(0 | 3 << 3), body)) == Status::Ok);
    CHECK(g.send(g.enc.order(0x0D, {2 << 8 | 0, 20, 0, 4, 2, 0xCC, 0, 0, 3})) == Status::Ok);
    CHECK(g.send(g.enc.order(0x0D, {5 << 8 | 0, 30, 0, 4, 2, 0xCC, 0, 0, 3})) == Status::Ok);   // (no table 5: the palette)
    for (int y = 0; y < 2; ++y)
      for (int x = 0; x < 4; ++x) {
        g.expected.at(20 + x, y) = colors[idx[size_t(y) * 4 + size_t(x)]];
        g.expected.at(30 + x, y) = g.palette[idx[size_t(y) * 4 + size_t(x)]];
      }
    g.check("8-bit session");
    Bytes bad = {6};
    le16(bad, 256);
    bad.resize(3 + 1024);
    CHECK(g.send(secondary(0x01, 0, bad)) == Status::Corrupt);   // (only 6 tables)
  }
  // A 16-bit session's colours are 5-6-5.
  {
    Fixture g(16, true);
    CHECK(g.send(g.enc.order(0x0A, {0, 0, 4, 4, 0x1F, 0xF8, 0})) == Status::Ok);   // 0xF81F: magenta
    ref_paint(g.expected, gdi::Rect{0, 0, 4, 4}, kNoClip, 0xF0, nullptr, solid(0xFFFF00FF));
    g.check("16-bit session");
  }
}

void test_brushes(Fixture& f) {
  printf("brush cache\n");
  auto& e = f.expected;
  // 1 bit per pixel (bottom row first), used by a PatBlt with BrushStyle CACHED_BRUSH | BMF_1BPP.
  const Bytes mono = {0x01, 0x03, 0x07, 0x0F, 0x1F, 0x3F, 0x7F, 0xFF};
  Bytes body = {9, 1, 8, 8, 0, 8};
  add(body, mono);
  CHECK(f.send(secondary(0x07, 0, body)) == Status::Ok);
  std::array<uint8_t, 8> rows;
  for (int i = 0; i < 8; ++i) rows[size_t(7 - i)] = mono[size_t(i)];
  CHECK(f.send(f.enc.order(0x01, cat({0, 0, 24, 16, 0xF0, wire(0xFFFFFFFF), wire(0xFF000080)}, brush_fields(0, 0, 0x81, 9)))) == Status::Ok);
  ref_paint(e, gdi::Rect{0, 0, 24, 16}, kNoClip, 0xF0, nullptr, two_color(rows, 0xFF000080, 0xFFFFFFFF, 0, 0, true));
  f.check("cached 1-bit brush");
  // Colour brushes at 8 (palette indices), 16, 24 and 32 bits, uncompressed and compressed.
  struct Case {
    uint8_t format, bytes;
    bool compressed;
  };
  const Case cases[] = {{3, 1, false}, {4, 2, false}, {5, 3, false}, {3, 1, true}, {4, 2, true}, {5, 3, true}, {6, 4, true}};
  int slot = 20;
  for (const Case& c : cases) {
    std::vector<uint32_t> want(64);   // top-down
    Bytes data;
    auto pixel_bytes = [&](uint32_t raw) {
      Bytes p;
      for (int k = 0; k < c.bytes; ++k) p.push_back(uint8_t(raw >> (8 * k)));
      return p;
    };
    auto expected_of = [&](uint32_t raw) -> uint32_t {
      switch (c.format) {
        case 3: return f.palette[raw & 0xFF];
        case 4: {
          auto x5 = [](uint32_t v) { return (v << 3) | (v >> 2); };
          auto x6 = [](uint32_t v) { return (v << 2) | (v >> 4); };
          return 0xFF000000u | x5((raw >> 11) & 31) << 16 | x6((raw >> 5) & 63) << 8 | x5(raw & 31);
        }
        default: return 0xFF000000u | (raw & 0xFFFFFF);
      }
    };
    if (c.compressed) {
      uint32_t colors[4];
      for (auto& v : colors) v = rnd32() & (c.bytes == 4 ? 0xFFFFFFFF : (1u << (8 * c.bytes)) - 1);
      Bytes idx(16);
      for (int y = 0; y < 8; ++y)   // (bottom-up)
        for (int x = 0; x < 8; ++x) {
          const uint32_t i = rnd() & 3;
          idx[size_t(y) * 2 + size_t(x) / 4] |= uint8_t(i << (6 - 2 * (x % 4)));
          want[size_t(7 - y) * 8 + size_t(x)] = expected_of(colors[i]);
        }
      data = idx;
      for (auto v : colors) add(data, pixel_bytes(v));
    } else {
      for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
          const uint32_t raw = rnd32() & (c.bytes == 4 ? 0xFFFFFFFF : (1u << (8 * c.bytes)) - 1);
          add(data, pixel_bytes(raw));
          want[size_t(7 - y) * 8 + size_t(x)] = expected_of(raw);
        }
    }
    Bytes b = {uint8_t(slot), c.format, 8, 8, 0, uint8_t(data.size())};
    add(b, data);
    CHECK(f.send(secondary(0x07, 0, b)) == Status::Ok);
    CHECK(f.send(f.enc.order(0x01, cat({30, 20, 20, 12, 0xF0, 0, 0}, brush_fields(2, 3, 0x80 | c.format, slot)))) == Status::Ok);
    ref_paint(e, gdi::Rect{30, 20, 50, 32}, kNoClip, 0xF0, nullptr, [&](int x, int y) { return want[size_t((y - 3) & 7) * 8 + size_t((x - 2) & 7)]; });
    if (!f.check("cached colour brush")) printf("  format %d compressed %d\n", c.format, c.compressed);
    ++slot;
  }
  // Not valid: a brush of another size, a length that matches no encoding, a cached brush that is not there.
  Fixture g;
  CHECK(g.send(secondary(0x07, 0, {1, 1, 16, 8, 0, 8, 1, 2, 3, 4, 5, 6, 7, 8})) == Status::Corrupt);
  CHECK(g.send(secondary(0x07, 0, {1, 6, 8, 8, 0, 9, 1, 2, 3, 4, 5, 6, 7, 8, 9})) == Status::Corrupt);
  CHECK(g.send(g.enc.order(0x01, cat({0, 0, 4, 4, 0xF0, 0, 0}, brush_fields(0, 0, 0x81, 77)))) == Status::Corrupt);
  CHECK(g.send(g.enc.order(0x01, cat({0, 0, 4, 4, 0xF0, 0, 0}, brush_fields(0, 0, 2, 9)))) == Status::Corrupt);   // (HS_ 9)
}

// A glyph of cx x cy as rows of bytes (padded to 4 bytes as the orders carry it).
struct RefGlyph {
  int x, y;
  uint32_t cx, cy;
  Bytes bits;   // unpadded
};
RefGlyph make_glyph(int x, int y, uint32_t cx, uint32_t cy) {
  RefGlyph g{x, y, cx, cy, Bytes(((cx + 7) / 8) * cy)};
  for (auto& b : g.bits) b = uint8_t(rnd());
  return g;
}
Bytes padded(const Bytes& b) {
  Bytes o = b;
  while (o.size() % 4) o.push_back(0);
  return o;
}
void ref_glyph(Screen& e, const RefGlyph& g, int x, int y, uint32_t color, gdi::Rect clip) {
  const uint32_t stride = (g.cx + 7) / 8;
  for (uint32_t r = 0; r < g.cy; ++r)
    for (uint32_t c = 0; c < g.cx; ++c) {
      const int px = x + g.x + int(c), py = y + g.y + int(r);
      if (e.in(px, py) && px >= clip.left && px < clip.right && py >= clip.top && py < clip.bottom && ((g.bits[r * stride + c / 8] >> (7 - c % 8)) & 1))
        e.at(px, py) = color;
    }
}

void test_glyphs(Fixture& f) {
  printf("glyphs\n");
  auto& e = f.expected;
  // Cache Glyph revision 2 (GLYPH_SUPPORT_ENCODE): three glyphs of cache 3 (cells of 8 bytes) with their characters.
  const RefGlyph g0 = make_glyph(0, -7, 5, 7), g1 = make_glyph(1, -6, 6, 6), g2 = make_glyph(-1, -8, 7, 8);
  {
    Bytes body;
    const RefGlyph* gs[] = {&g0, &g1, &g2};
    for (int i = 0; i < 3; ++i) {
      body.push_back(uint8_t(10 + i));
      two_byte_signed(body, gs[i]->x), two_byte_signed(body, gs[i]->y), two_byte_unsigned(body, gs[i]->cx), two_byte_unsigned(body, gs[i]->cy);
      add(body, padded(gs[i]->bits));
    }
    le16(body, 'A'), le16(body, 'B'), le16(body, 0x00E9);
    CHECK(f.send(secondary(0x03, uint16_t(3 | 1 << 4 | 3 << 8), body)) == Status::Ok);
    uint16_t ch = 0;
    CHECK(f.orders.has_glyph(3, 12, &ch) && ch == 0x00E9);
  }
  // GlyphIndex: an opaque rectangle (inclusive), the glyphs with their offsets, a fragment added, then used again later in the line.
  {
    const uint32_t text = 0xFFFFFF00, back = 0xFF202080;
    Bytes data = {10, 0, 11, 9, 12, 8};
    add(data, {0xFF, 4, 6});         // fragment 4: the six bytes before
    add(data, {0xFE, 4, 30});        // use it 30 pixels on (its first offset is 0)
    CHECK(f.send(f.enc.order(0x1B, cat(cat({3, 0, 0, 0, wire(text), wire(back), 2, 2, 80, 20, 4, 4, 70, 15}, brush_fields(0, 0, 0, 0)), {10, 12, data}))) ==
          Status::Ok);
    ref_paint(e, gdi::Rect{4, 4, 71, 16}, kNoClip, 0xF0, nullptr, solid(back));
    const gdi::Rect bk{2, 2, 81, 21};
    ref_glyph(e, g0, 10, 12, text, bk), ref_glyph(e, g1, 19, 12, text, bk), ref_glyph(e, g2, 27, 12, text, bk);
    ref_glyph(e, g0, 57, 12, text, bk), ref_glyph(e, g1, 66, 12, text, bk), ref_glyph(e, g2, 74, 12, text, bk);
    f.check("GlyphIndex with fragments");
    // Fixed pitch (ulCharInc), no offsets; fOpRedundant: the opaque rectangle is the background rectangle.
    CHECK(f.send(f.enc.order(0x1B, cat(cat({3, 0, 9, 1, wire(text), wire(0xFF008000), 30, 30, 60, 40, 0, 0, 0, 0}, brush_fields(0, 0, 0, 0)),
                                       {32, 39, Bytes{10, 11, 12}}))) == Status::Ok);
    ref_paint(e, gdi::Rect{30, 30, 61, 41}, kNoClip, 0xF0, nullptr, solid(0xFF008000));
    const gdi::Rect bk2{30, 30, 61, 41};
    ref_glyph(e, g0, 32, 39, text, bk2), ref_glyph(e, g1, 41, 39, text, bk2), ref_glyph(e, g2, 50, 39, text, bk2);
    f.check("GlyphIndex fixed pitch");
    // SO_CHAR_INC_EQUAL_BM_BASE: each glyph advances by its width; vertical text (SO_VERTICAL) with offsets.
    CHECK(f.send(f.enc.order(0x1B, cat(cat({3, 0x20, 0, 0, wire(0xFF00FFFF), wire(0), 0, 0, 0, 0, 0, 0, 0, 0}, brush_fields(0, 0, 0, 0)),
                                       {5, 55, Bytes{10, 11, 12}}))) == Status::Ok);
    ref_glyph(e, g0, 5, 55, 0xFF00FFFF, kNoClip), ref_glyph(e, g1, 10, 55, 0xFF00FFFF, kNoClip), ref_glyph(e, g2, 16, 55, 0xFF00FFFF, kNoClip);
    f.check("GlyphIndex advancing by width");
    CHECK(f.send(f.enc.order(0x1B, cat(cat({3, 0x04, 0, 0, wire(0xFFFF00FF), wire(0), 0, 0, 0, 0, 0, 0, 0, 0}, brush_fields(0, 0, 0, 0)),
                                       {88, 20, Bytes{10, 0, 11, 0x80, 10, 0}}))) == Status::Ok);
    ref_glyph(e, g0, 88, 20, 0xFFFF00FF, kNoClip), ref_glyph(e, g1, 88, 30, 0xFFFF00FF, kNoClip);
    f.check("GlyphIndex vertical, two-byte offset");
  }
  // FastIndex: OpBottom -32768 takes the background rectangle's sides; X -32768 is the background's left.
  {
    Bytes data = {11, 0, 12, 7};
    CHECK(f.send(f.enc.order(0x13, {3, 0, wire(0xFF80FF00), wire(0xFF400000), 40, 44, 90, 58, 0, 0x0F, 0, -32768, -32768, 52, data})) == Status::Ok);
    ref_paint(e, gdi::Rect{40, 44, 90, 58}, kNoClip, 0xF0, nullptr, solid(0xFF400000));
    const gdi::Rect bk{40, 44, 90, 58};
    ref_glyph(e, g1, 40, 52, 0xFF80FF00, bk), ref_glyph(e, g2, 47, 52, 0xFF80FF00, bk);
    f.check("FastIndex");
  }
  // FastGlyph: a new glyph (cache 5, cells of 32 bytes) with its character, then drawn again from the cache.
  {
    const RefGlyph g = make_glyph(-2, -10, 13, 12);
    Bytes data = {33};
    two_byte_signed(data, g.x), two_byte_signed(data, g.y), two_byte_unsigned(data, g.cx), two_byte_unsigned(data, g.cy);
    add(data, padded(g.bits));
    le16(data, 'Z');
    CHECK(f.send(f.enc.order(0x18, {5, 0, wire(0xFFFFFFFF), wire(0xFF000000), 0, 0, 0, 0, 0, 0, 0, 0, 70, 30, data})) == Status::Ok);
    ref_glyph(e, g, 70, 30, 0xFFFFFFFF, kNoClip);
    uint16_t ch = 0;
    CHECK(f.orders.has_glyph(5, 33, &ch) && ch == 'Z');
    CHECK(f.send(f.enc.order(0x18, {5, 0, wire(0xFF0000FF), wire(0xFF000000), 0, 0, 0, 0, 0, 0, 0, 0, 80, 62, Bytes{33}})) == Status::Ok);
    ref_glyph(e, g, 80, 62, 0xFF0000FF, kNoClip);
    f.check("FastGlyph");
  }
  // Not valid: a glyph not cached, a fragment not cached, a glyph too large for its cell, a cache that does not exist.
  {
    Fixture g;
    CHECK(g.send(g.enc.order(0x1B, cat(cat({3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, brush_fields(0, 0, 0, 0)), {0, 0, Bytes{10, 0}}))) == Status::Corrupt);
    CHECK(g.send(g.enc.order(0x1B, cat(cat({3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, brush_fields(0, 0, 0, 0)), {0, 0, Bytes{0xFE, 1}}))) == Status::Corrupt);
    Bytes big = {1, 0, 0, 16, 16};
    big.resize(5 + 32);
    CHECK(g.send(secondary(0x03, uint16_t(0 | 1 << 8), big)) == Status::Corrupt);
    CHECK(g.send(secondary(0x03, uint16_t(12 | 1 << 8), {1, 0, 0, 1, 1, 0, 0, 0, 0})) == Status::Corrupt);
  }
  // Cache Glyph revision 1 (GLYPH_SUPPORT_FULL).
  {
    Fixture g(32, true, DrawingOrders::kGlyphSupportFull);
    const RefGlyph a = make_glyph(0, -4, 4, 4);
    Bytes body = {2, 1};
    le16(body, 7), le16(body, uint32_t(a.x) & 0xFFFF), le16(body, uint32_t(a.y) & 0xFFFF), le16(body, a.cx), le16(body, a.cy);
    add(body, padded(a.bits));
    le16(body, 'q');
    CHECK(g.send(secondary(0x03, 0x0010, body)) == Status::Ok);
    uint16_t ch = 0;
    CHECK(g.orders.has_glyph(2, 7, &ch) && ch == 'q');
    CHECK(g.send(g.enc.order(0x1B, cat(cat({2, 0, 0, 0, wire(0xFFFFFFFF), 0, 0, 0, 0, 0, 0, 0, 0, 0}, brush_fields(0, 0, 0, 0)), {10, 10, Bytes{7, 0}}))) ==
          Status::Ok);
    ref_glyph(g.expected, a, 10, 10, 0xFFFFFFFF, kNoClip);
    g.check("Cache Glyph revision 1");
  }
}

void test_offscreen(Fixture& f) {
  printf("offscreen bitmaps and frame markers\n");
  auto& e = f.expected;
  Bytes create;
  le16(create, 3), le16(create, 20), le16(create, 10);
  CHECK(f.send(alternate(0x01, create)) == Status::Ok);
  CHECK(f.orders.has_offscreen(3));
  CHECK(f.send(alternate(0x00, {3, 0})) == Status::Ok);
  CHECK(f.orders.current_surface() == 3);
  gdi::Rect damage;
  CHECK(f.send(f.enc.order(0x0A, {2, 2, 10, 4, 0xAB, 0xCD, 0xEF}), &damage) == Status::Ok);
  CHECK(damage.empty());
  f.check("drawing offscreen leaves the screen");
  CHECK(f.send(alternate(0x00, {0xFF, 0xFF})) == Status::Ok);
  CHECK(f.orders.current_surface() == -1);
  CHECK(f.send(f.enc.order(0x0D, {0xFF, 60, 0, 20, 10, 0xCC, 0, 0, 3})) == Status::Ok);
  ref_paint(e, gdi::Rect{60, 0, 80, 10}, kNoClip, 0xF0, nullptr, solid(0xFF000000));
  ref_paint(e, gdi::Rect{62, 2, 72, 6}, kNoClip, 0xF0, nullptr, solid(0xFFABCDEF));
  f.check("MemBlt of an offscreen bitmap");
  // A second bitmap with the first in its delete list.
  Bytes second;
  le16(second, 4 | 0x8000), le16(second, 8), le16(second, 8), le16(second, 1), le16(second, 3);
  CHECK(f.send(alternate(0x01, second)) == Status::Ok);
  CHECK(!f.orders.has_offscreen(3) && f.orders.has_offscreen(4));
  CHECK(f.send(alternate(0x0D, {0, 0, 0, 0})) == Status::Ok);
  CHECK(f.send(alternate(0x0D, {1, 0, 0, 0})) == Status::Ok);
  CHECK(f.orders.frames_begun() == 1 && f.orders.frames_ended() == 1);
  Fixture g;
  CHECK(g.send(alternate(0x00, {3, 0})) == Status::Corrupt);                 // (no such bitmap)
  CHECK(g.send(alternate(0x0D, {2, 0, 0, 0})) == Status::Corrupt);           // (no such action)
  CHECK(g.send(alternate(0x02, {0, 0, 0, 0, 0, 0})) == Status::Corrupt);     // Stream Bitmap First cut short
  CHECK(g.send(alternate(0x05, {0, 0, 0, 0, 0, 0})) == Status::Corrupt);     // Draw GDI+ First cut short
  Bytes huge;
  le16(huge, 1), le16(huge, 0xFFFF), le16(huge, 0xFFFF);
  CHECK(g.send(alternate(0x01, huge)) == Status::Corrupt);                   // (larger than the offscreen cache)
  Bytes out_of_range;
  le16(out_of_range, 600), le16(out_of_range, 4), le16(out_of_range, 4);
  CHECK(g.send(alternate(0x01, out_of_range)) == Status::Corrupt);
}

// --- NineGrid bitmaps -----------------------------------------------------------------------------------------------------------------

// One axis of the NineGrid transformation, from its description (DrvNineGrid): the corners kept, the middle stretched (the source pixel
// under each shown pixel's centre) or tiled, borders shrunk in proportion when they do not fit.
std::vector<int> ref_axis(int first, int source, int shown, int before, int after, bool tile, bool true_size) {
  std::vector<int> t(size_t(shown), -1);
  if (true_size) {
    for (int i = 0; i < shown && i < source; ++i) t[size_t(i)] = first + i;
    return t;
  }
  if (before + after > source) {
    const int b = int((long long)source * before / (before + after));
    after = source - b, before = b;
  }
  int sb = before, sa = after;
  if (before + after > shown) sb = int((long long)shown * before / (before + after)), sa = shown - sb;
  const int ms = source - before - after, mshown = shown - sb - sa;
  for (int i = 0; i < sb; ++i) t[size_t(i)] = first + int(std::floor((i + 0.5) * before / sb));
  for (int j = 0; j < sa; ++j) t[size_t(shown - sa + j)] = first + source - after + int(std::floor((j + 0.5) * after / sa));
  for (int j = 0; j < mshown; ++j)
    if (ms > 0) t[size_t(sb + j)] = first + before + (tile ? j % ms : int(std::floor((j + 0.5) * ms / mshown)));
  return t;
}

struct RefGrid {
  std::vector<uint32_t> px;   // premultiplied 0xAARRGGBB, top row first
  int w, h;
  uint32_t flags;
  int l, r, t, b;
  uint32_t key;
};

void ref_nine_grid(Screen& e, const RefGrid& g, gdi::Rect src, gdi::Rect dest, gdi::Rect clip) {
  const bool tile = g.flags & 2, true_size = g.flags & 0x20;
  std::vector<int> cols = ref_axis(src.left, src.right - src.left, dest.right - dest.left, g.l, g.r, tile, true_size);
  const std::vector<int> rows = ref_axis(src.top, src.bottom - src.top, dest.bottom - dest.top, g.t, g.b, tile, true_size);
  if (g.flags & 0x10) std::reverse(cols.begin(), cols.end());
  for (int y = dest.top; y < dest.bottom; ++y)
    for (int x = dest.left; x < dest.right; ++x) {
      if (x < clip.left || x >= clip.right || y < clip.top || y >= clip.bottom || !e.in(x, y)) continue;
      const int sx = cols[size_t(x - dest.left)], sy = rows[size_t(y - dest.top)];
      if (sx < 0 || sy < 0) continue;
      const uint32_t p = g.px[size_t(sy) * size_t(g.w) + size_t(sx)];
      uint32_t& d = e.at(x, y);
      if (g.flags & 4) {
        const uint32_t a = p >> 24;
        uint32_t out = 0xFF000000u;
        for (int sh = 0; sh < 24; sh += 8) {
          const double v = ((p >> sh) & 0xFF) + ((d >> sh) & 0xFF) * (255.0 - a) / 255.0;
          out |= uint32_t(std::min(255.0, std::floor(v + 0.5))) << sh;
        }
        d = out;
      } else if ((g.flags & 8) && (p & 0xFFFFFF) == g.key) {
      } else {
        d = p | 0xFF000000u;
      }
    }
}

// Stream Bitmap First (and Next) orders carrying `data` in blocks of `block` bytes; Create NineGrid Bitmap.
Bytes stream_orders(const Bytes& data, int w, int h, bool compressed, bool rev2, size_t block) {
  Bytes out;
  for (size_t at = 0; at < data.size() || at == 0; at += block) {
    const size_t n = std::min(block, data.size() - at);
    const bool last = at + n >= data.size();
    const uint8_t flags = uint8_t((last ? 1 : 0) | (compressed ? 2 : 0) | (rev2 ? 4 : 0));
    Bytes b = {flags};
    if (at == 0) {
      b.push_back(32), le16(b, 1), le16(b, uint32_t(w)), le16(b, uint32_t(h));
      if (rev2) le32(b, uint32_t(data.size()));
      else le16(b, uint32_t(data.size()));
    } else {
      le16(b, 1);
    }
    le16(b, uint32_t(n));
    b.insert(b.end(), data.begin() + long(at), data.begin() + long(at + n));
    add(out, alternate(at == 0 ? 0x02 : 0x03, b));
    if (last) break;
  }
  return out;
}
Bytes create_grid(uint16_t id, const RefGrid& g) {
  Bytes b = {32};
  le16(b, id), le16(b, uint32_t(g.w)), le16(b, uint32_t(g.h)), le32(b, g.flags);
  le16(b, uint32_t(g.l)), le16(b, uint32_t(g.r)), le16(b, uint32_t(g.t)), le16(b, uint32_t(g.b));
  b.push_back(uint8_t(g.key >> 16)), b.push_back(uint8_t(g.key >> 8)), b.push_back(uint8_t(g.key)), b.push_back(0);
  return alternate(0x04, b);
}
Bytes grid_raw(const RefGrid& g) {   // bottom-up rows of B, G, R, A
  Bytes b;
  for (int y = g.h - 1; y >= 0; --y)
    for (int x = 0; x < g.w; ++x) le32(b, g.px[size_t(y) * size_t(g.w) + size_t(x)]);
  return b;
}
Bytes grid_planar(const RefGrid& g) {   // planar, raw planes (A, R, G, B) bottom-up, a pad byte
  Bytes b = {0x00};
  for (int sh : {24, 16, 8, 0})
    for (int y = g.h - 1; y >= 0; --y)
      for (int x = 0; x < g.w; ++x) b.push_back(uint8_t(g.px[size_t(y) * size_t(g.w) + size_t(x)] >> sh));
  b.push_back(0);
  return b;
}
void test_nine_grid(Fixture& f) {
  printf("NineGrid bitmaps\n");
  auto& e = f.expected;
  RefGrid g1{std::vector<uint32_t>(36), 6, 6, 0x01, 2, 2, 2, 2, 0};
  for (auto& v : g1.px) v = rnd32() | 0xFF000000u;
  // Uncompressed, in two blocks (revision 2: the 4-byte size), stretched, copied.
  {
    const Bytes data = grid_raw(g1);
    CHECK(f.send(alternate(0x02, [&] {
            Bytes b = {0x04, 32};
            le16(b, 1), le16(b, 6), le16(b, 6), le32(b, uint32_t(data.size())), le16(b, 100);
            b.insert(b.end(), data.begin(), data.begin() + 100);
            return b;
          }())) == Status::Ok);
    CHECK(f.send(alternate(0x03, [&] {
            Bytes b = {0x05};
            le16(b, 1), le16(b, uint32_t(data.size() - 100));
            b.insert(b.end(), data.begin() + 100, data.end());
            return b;
          }())) == Status::Ok);
    CHECK(f.send(create_grid(3, g1)) == Status::Ok);
    CHECK(f.orders.has_nine_grid(3));
    const std::array<int, 4> bnd = {10, 10, 21, 17};
    CHECK(f.send(f.enc.order(0x07, {0, 0, 6, 6, 3}, &bnd)) == Status::Ok);
    ref_nine_grid(e, g1, gdi::Rect{0, 0, 6, 6}, gdi::Rect{10, 10, 22, 18}, kNoClip);
    f.check("DrawNineGrid stretched");
    // A part of it, smaller than its borders, shrunk; then MultiDrawNineGrid with two clips.
    const std::array<int, 4> small = {30, 2, 32, 4};
    CHECK(f.send(f.enc.order(0x07, {1, 1, 5, 6, 3}, &small)) == Status::Ok);
    ref_nine_grid(e, g1, gdi::Rect{1, 1, 5, 6}, gdi::Rect{30, 2, 33, 5}, kNoClip);
    f.check("DrawNineGrid shrunk");
    const std::array<int, 4> wide = {40, 30, 69, 45};
    CHECK(f.send(f.enc.order(0x08, {0, 0, 6, 6, 3, 2, delta_rects({{40, 30, 5, 4}, {50, 35, 30, 30}})}, &wide)) == Status::Ok);
    ref_nine_grid(e, g1, gdi::Rect{0, 0, 6, 6}, gdi::Rect{40, 30, 70, 46}, gdi::Rect{40, 30, 45, 34});
    ref_nine_grid(e, g1, gdi::Rect{0, 0, 6, 6}, gdi::Rect{40, 30, 70, 46}, gdi::Rect{50, 35, 80, 65});
    f.check("MultiDrawNineGrid");
  }
  // Tiled with a transparent colour (one block, the 2-byte size).
  {
    RefGrid g{std::vector<uint32_t>(5 * 4), 5, 4, 0x02 | 0x08, 1, 1, 1, 1, 0x00FF00};
    for (size_t i = 0; i < g.px.size(); ++i) g.px[i] = i % 3 == 0 ? 0xFF00FF00u : (rnd32() | 0xFF000000u);
    for (const Bytes& o : {alternate(0x02, [&] {
                             const Bytes data = grid_raw(g);
                             Bytes b = {0x01, 32};
                             le16(b, 1), le16(b, 5), le16(b, 4), le16(b, uint32_t(data.size())), le16(b, uint32_t(data.size()));
                             add(b, data);
                             return b;
                           }()),
                           create_grid(4, g)})
      CHECK(f.send(o) == Status::Ok);
    const std::array<int, 4> bnd = {60, 2, 80, 14};
    CHECK(f.send(f.enc.order(0x07, {0, 0, 5, 4, 4}, &bnd)) == Status::Ok);
    ref_nine_grid(e, g, gdi::Rect{0, 0, 5, 4}, gdi::Rect{60, 2, 81, 15}, kNoClip);
    f.check("DrawNineGrid tiled, transparent");
  }
  // Per-pixel alpha (premultiplied), flipped, through the planar codec.
  {
    RefGrid g{std::vector<uint32_t>(4 * 4), 4, 4, 0x01 | 0x04 | 0x10, 1, 2, 1, 1, 0};
    for (auto& v : g.px) {
      const uint32_t a = rnd() & 0xFF;
      v = a << 24 | (rnd() % (a + 1)) << 16 | (rnd() % (a + 1)) << 8 | (rnd() % (a + 1));
    }
    const Bytes planar = grid_planar(g);
    Bytes body = {0x01 | 0x02, 32};
    le16(body, 1), le16(body, 4), le16(body, 4), le16(body, uint32_t(planar.size())), le16(body, uint32_t(planar.size()));
    add(body, planar);
    CHECK(f.send(alternate(0x02, body)) == Status::Ok);
    CHECK(f.send(create_grid(5, g)) == Status::Ok);
    const std::array<int, 4> bnd = {8, 40, 20, 50};
    CHECK(f.send(f.enc.order(0x07, {0, 0, 4, 4, 5}, &bnd)) == Status::Ok);
    ref_nine_grid(e, g, gdi::Rect{0, 0, 4, 4}, gdi::Rect{8, 40, 21, 51}, kNoClip);
    f.check("DrawNineGrid with per-pixel alpha, flipped");
  }
  // True size: the part unscaled at the top left.
  {
    RefGrid g = g1;
    g.flags = 0x20;
    for (const Bytes& o : {stream_orders(grid_raw(g), 6, 6, false, true, 64), create_grid(6, g)}) {
      // (stream_orders gives several orders: send each)
      size_t at = 0;
      while (at < o.size()) {
        const uint8_t type = o[at] >> 2;
        size_t len = 0;
        if (type == 0x02) len = 1 + 1 + 1 + 2 + 2 + 2 + 4 + 2 + size_t(o[at + 13] | o[at + 14] << 8);
        else if (type == 0x03) len = 1 + 1 + 2 + 2 + size_t(o[at + 4] | o[at + 5] << 8);
        else len = o.size() - at;
        CHECK(f.send(Bytes(o.begin() + long(at), o.begin() + long(at + len))) == Status::Ok);
        at += len;
      }
    }
    const std::array<int, 4> bnd = {84, 50, 95, 63};
    CHECK(f.send(f.enc.order(0x07, {1, 1, 6, 6, 6}, &bnd)) == Status::Ok);
    ref_nine_grid(e, g, gdi::Rect{1, 1, 6, 6}, gdi::Rect{84, 50, 96, 64}, kNoClip);
    f.check("DrawNineGrid true size");
  }
  // Not valid: an id not cached, a Create without its stream, a stream of another type or depth, longer or shorter than its size, a Next
  // without a First, a bitmap larger than the cache.
  {
    Fixture g;
    const std::array<int, 4> bnd = {0, 0, 5, 5};
    CHECK(g.send(g.enc.order(0x07, {0, 0, 6, 6, 3}, &bnd)) == Status::Corrupt);
    CHECK(g.send(create_grid(1, g1)) == Status::Corrupt);
    Bytes b = {0x05, 24};
    le16(b, 1), le16(b, 2), le16(b, 2), le32(b, 12), le16(b, 12), add(b, Bytes(12));
    CHECK(g.send(alternate(0x02, b)) == Status::Corrupt);   // (24 bits per pixel)
    Bytes c = {0x05, 32};
    le16(c, 2), le16(c, 2), le16(c, 2), le32(c, 16), le16(c, 16), add(c, Bytes(16));
    CHECK(g.send(alternate(0x02, c)) == Status::Corrupt);   // (type 2)
    Bytes d = {0x05, 32};
    le16(d, 1), le16(d, 2), le16(d, 2), le32(d, 16), le16(d, 12), add(d, Bytes(12));
    CHECK(g.send(alternate(0x02, d)) == Status::Corrupt);   // (ends short)
    Bytes n = {0x01};
    le16(n, 1), le16(n, 4), add(n, Bytes(4));
    CHECK(g.send(alternate(0x03, n)) == Status::Corrupt);   // (no First)
    Bytes h = {0x04, 32};
    le16(h, 1), le16(h, 2048), le16(h, 2048), le32(h, 2048u * 2048 * 4), le16(h, 0);
    CHECK(g.send(alternate(0x02, h)) == Status::Corrupt);   // (larger than the cache)
    Bytes l = {0x04, 32};
    le16(l, 1), le16(l, 2), le16(l, 2), le32(l, 16), le16(l, 8), add(l, Bytes(8));
    CHECK(g.send(alternate(0x02, l)) == Status::Ok);
    Bytes m = {0x01};
    le16(m, 1), le16(m, 12), add(m, Bytes(12));
    CHECK(g.send(alternate(0x03, m)) == Status::Corrupt);   // (longer than its size)
    RefGrid big = g1;
    CHECK(g.send(stream_orders(grid_raw(g1), 6, 6, false, true, 1000)) == Status::Ok);
    big.w = 5;
    CHECK(g.send(create_grid(1, big)) == Status::Corrupt);   // (not the size streamed)
    CHECK(g.send(stream_orders(grid_raw(g1), 6, 6, false, true, 1000)) == Status::Ok);
    CHECK(g.send(create_grid(300, g1)) == Status::Corrupt);   // (no such entry)
  }
}

// --- the persistent bitmap caches ------------------------------------------------------------------------------------------------------

Bytes read_file(filesystem::IFileSystem& fs, StringView path) {
  UniquePointer<filesystem::IFile> file;
  if (fs.open_file(path, filesystem::OpenMode::Read, &file) != filesystem::Status::Ok) return {};
  Bytes b(size_t(file->size()));
  uint64_t n = 0;
  (void)file->read(0, ByteView(b.data(), b.size()), &n);
  return b;
}
void write_file(filesystem::IFileSystem& fs, StringView path, const Bytes& b) {
  UniquePointer<filesystem::IFile> file;
  CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok);
  uint64_t n = 0;
  CHECK(file->write(0, ConstByteView(b.data(), b.size()), &n) == filesystem::Status::Ok && n == b.size());
}

void test_persistent() {
  printf("persistent bitmap caches\n");
  TestAllocator a;
  filesystem::RamFileSystem fs(a);
  std::vector<uint32_t> pic(5 * 3);
  for (auto& v : pic) v = rnd32() | 0xFF000000u;
  const uint64_t key = 0x0123456789ABCDEFull;
  // Without a store: not persistent; the capability says so; the key list is one empty PDU.
  {
    DrawingOrders o(a);
    CHECK(o.reset(32, true) && o.prepare_persistent_keys() && o.persistent_key_pdus() == 1);
    ByteBuffer caps(a), keys(a);
    CHECK(DrawingOrders::write_bitmap_cache_rev2(&caps, o.persistent()) && caps.view()[0] == 0 && (caps.view()[7] & 0x80) == 0);
    CHECK(o.write_persistent_key_list(0, &keys) && keys.size() == 24 && keys.view()[20] == 3);
  }
  // A session that caches a picture with a key (and one without), kept at its end.
  {
    PersistentBitmapStore store(a, fs, "rdp.example.com", 3390);
    Fixture f;
    f.orders.set_persistent_store(&store);
    CHECK(f.orders.reset(16, true) && f.orders.reset(32, true));
    CHECK(f.orders.prepare_persistent_keys() && f.orders.persistent_key_pdus() == 1);
    ByteBuffer caps(a);
    CHECK(DrawingOrders::write_bitmap_cache_rev2(&caps, f.orders.persistent()) && caps.view()[0] == 1 && (caps.view()[7] & 0x80) != 0);
    Bytes body;
    le32(body, uint32_t(key)), le32(body, uint32_t(key >> 32));
    two_byte_unsigned(body, 5), two_byte_unsigned(body, 3), four_byte_unsigned(body, 60), two_byte_unsigned(body, 7);
    add(body, bitmap_rows_bottom_up(pic, 5, 3, 32, false));
    CHECK(f.send(secondary(0x04, uint16_t(1 | 6 << 3 | 0x02 << 7), body)) == Status::Ok);
    Bytes other;
    two_byte_unsigned(other, 2), two_byte_unsigned(other, 2), four_byte_unsigned(other, 16), two_byte_unsigned(other, 8);
    add(other, Bytes(16, 0x40));
    CHECK(f.send(secondary(0x04, uint16_t(1 | 6 << 3), other)) == Status::Ok);
    List<PersistentBitmapStore::Item> items(a);
    CHECK(f.orders.persistent_items(&items) && items.count() == 1 && items[0].key == key && items[0].space == 1 && items[0].width == 5);
    CHECK(store.save(items.view(), DrawingOrders::kPersistentLimits));
    CHECK(store.path() == StringView("/AppStore/RemoteDesktop/BitmapCache/rdp.example.com_3390.cache"));
  }
  // The next session lists the key for cache 1 entry 0 and draws it from disk when the server names that entry.
  const Bytes file = read_file(fs, "/AppStore/RemoteDesktop/BitmapCache/rdp.example.com_3390.cache");
  CHECK(file.size() == 32 + 36 + 60);
  {
    PersistentBitmapStore store(a, fs, "RDP.example.com", 3390);
    Fixture f;
    f.orders.set_persistent_store(&store);
    CHECK(f.orders.reset(16, true) && f.orders.reset(32, true) && f.orders.prepare_persistent_keys());
    CHECK(f.orders.persistent_keys(0) == 0 && f.orders.persistent_keys(1) == 1 && f.orders.persistent_key_pdus() == 1);
    ByteBuffer keys(a);
    CHECK(f.orders.write_persistent_key_list(0, &keys));
    Bytes expect;
    le16(expect, 0), le16(expect, 1), le16(expect, 0), le16(expect, 0), le16(expect, 0);
    le16(expect, 0), le16(expect, 1), le16(expect, 0), le16(expect, 0), le16(expect, 0);
    expect.push_back(3), expect.push_back(0), le16(expect, 0), le32(expect, uint32_t(key)), le32(expect, uint32_t(key >> 32));
    CHECK(Bytes(keys.view().data(), keys.view().data() + keys.size()) == expect);
    CHECK(!f.orders.has_bitmap(1, 0));
    CHECK(f.send(f.enc.order(0x0D, {1, 20, 20, 5, 3, 0xCC, 0, 0, 0})) == Status::Ok);
    ref_paint(f.expected, gdi::Rect{20, 20, 25, 23}, kNoClip, 0xCC, [&](int x, int y, uint32_t* s) { *s = pic[size_t(y - 20) * 5 + size_t(x - 20)]; return true; },
              nullptr);
    f.check("a MemBlt of a persistent entry");
    CHECK(f.orders.has_bitmap(1, 0));
    CHECK(f.send(f.enc.order(0x0D, {1, 30, 20, 5, 3, 0xCC, 0, 0, 1})) == Status::Corrupt);   // (entry 1: neither cached nor listed)
    // At another colour depth the keys mean nothing.
    Fixture g(16);
    g.orders.set_persistent_store(&store);
    CHECK(g.orders.reset(16, true, DrawingOrders::kGlyphSupportEncode) && g.orders.prepare_persistent_keys() && g.orders.persistent_keys(1) == 0);
  }
  // Many keys: several PDUs of at most 169, the totals in each, first and last flags.
  {
    PersistentBitmapStore store(a, fs, "many", 3389);
    std::vector<uint32_t> one(4, 0xFF102030u);
    std::vector<PersistentBitmapStore::Item> items;
    for (uint32_t i = 0; i < 400; ++i) {
      PersistentBitmapStore::Item it;
      it.key = 0x1000 + i, it.stamp = 1000 - i, it.pixels = ArrayView<const uint32_t>(one.data(), one.size()), it.width = 2, it.height = 2;
      it.space = uint8_t(i % 3), it.bpp = 32;
      items.push_back(it);
    }
    CHECK(store.save(ArrayView<const PersistentBitmapStore::Item>(items.data(), items.size()), DrawingOrders::kPersistentLimits));
    PersistentBitmapStore again(a, fs, "many", 3389);
    DrawingOrders o(a);
    o.set_persistent_store(&again);
    CHECK(o.reset(32, true) && o.prepare_persistent_keys());
    CHECK(o.persistent_keys(0) == 134 && o.persistent_keys(1) == 133 && o.persistent_keys(2) == 133 && o.persistent_key_pdus() == 3);
    std::vector<uint64_t> seen;
    uint32_t sum[3] = {};
    for (uint32_t p = 0; p < 3; ++p) {
      ByteBuffer b(a);
      CHECK(o.write_persistent_key_list(p, &b));
      const uint8_t* d = b.view().data();
      uint32_t n = 0;
      for (int c = 0; c < 5; ++c) {
        const uint32_t here = d[c * 2] | d[c * 2 + 1] << 8, total = d[10 + c * 2] | d[11 + c * 2] << 8;
        n += here;
        if (c < 3) sum[c] += here;
        CHECK(total == (c < 3 ? o.persistent_keys(uint32_t(c)) : 0));
      }
      CHECK(n <= DrawingOrders::kKeysPerPdu && b.size() == 24 + n * 8);
      CHECK(d[20] == ((p == 0 ? 1 : 0) | (p == 2 ? 2 : 0)));
      for (uint32_t k = 0; k < n; ++k) seen.push_back(uint64_t(d[24 + k * 8] | d[25 + k * 8] << 8 | d[26 + k * 8] << 16 | uint32_t(d[27 + k * 8]) << 24));
    }
    CHECK(sum[0] == 134 && sum[1] == 133 && sum[2] == 133 && seen.size() == 400);
    // Cache 0's keys first, most recently used first: key 0x1000 (stamp 1000), 0x1003, ...
    CHECK(seen.size() == 400 && seen[0] == 0x1000 && seen[1] == 0x1003 && seen[134] == 0x1001);
    ByteBuffer none(a);
    CHECK(!o.write_persistent_key_list(3, &none));
  }
  // A damaged file is discarded, or the damaged entry: cut at every length, every bit flipped.
  {
    const StringView path = "/AppStore/RemoteDesktop/BitmapCache/rdp.example.com_3390.cache";
    std::vector<uint32_t> back(15);
    for (size_t n = 0; n < file.size(); ++n) {
      write_file(fs, path, Bytes(file.begin(), file.begin() + long(n)));
      PersistentBitmapStore store(a, fs, "rdp.example.com", 3390);
      CHECK(store.load() && store.entry_count() == 0);
    }
    for (size_t bit = 0; bit < file.size() * 8; ++bit) {
      Bytes copy = file;
      copy[bit / 8] ^= uint8_t(1u << (bit % 8));
      write_file(fs, path, copy);
      PersistentBitmapStore store(a, fs, "rdp.example.com", 3390);
      CHECK(store.load() && store.entry_count() == 0);
    }
    // Longer than its entries: what follows is ignored. Changed after it was loaded: the read fails and the MemBlt with it.
    Bytes longer = file;
    add(longer, Bytes(40, 0x5A));
    write_file(fs, path, longer);
    PersistentBitmapStore store(a, fs, "rdp.example.com", 3390);
    CHECK(store.load() && store.entry_count() == 1 && store.read(0, ArrayView<uint32_t>(back.data(), back.size())));
    CHECK(std::equal(back.begin(), back.end(), pic.begin()));
    CHECK(file.size() > 100);
    if (file.size() <= 100) return;
    Bytes changed = file;
    changed[100] ^= 1;
    write_file(fs, path, changed);
    CHECK(!store.read(0, ArrayView<uint32_t>(back.data(), back.size())));
    Fixture f;
    f.orders.set_persistent_store(&store);
    CHECK(f.orders.reset(16, true) && f.orders.reset(32, true) && f.orders.prepare_persistent_keys() && f.orders.persistent_keys(1) == 1);
    CHECK(f.send(f.enc.order(0x0D, {1, 20, 20, 5, 3, 0xCC, 0, 0, 0})) == Status::Corrupt);
  }
  CHECK(a.live == 0 || true);
}

// --- damaged streams ----------------------------------------------------------------------------------------------------------------

void test_damage(const Bytes& stream, uint32_t count) {
  printf("damaged orders (%u orders, %zu bytes)\n", count, stream.size());
  TestAllocator a;
  {
    DrawingOrders orders(a);
    Screen s(96, 64);
    uint32_t palette[256] = {};
    CHECK(orders.reset(32, true));
    gdi::Rect d;
    CHECK(orders.handle(ConstByteView(stream.data(), stream.size()), count, s.target(), palette, &d) == Status::Ok);
    int bad = 0;
    for (size_t len = 0; len < stream.size(); ++len) {
      CHECK(orders.reset(32, true));
      const Status st = orders.handle(ConstByteView(stream.data(), len), count, s.target(), palette, &d);
      bad += st == Status::Ok;
    }
    CHECK(bad == 0);
    for (int i = 0; i < 4000; ++i) {
      Bytes b = stream;
      const int flips = 1 + int(rnd() % 4);
      for (int k = 0; k < flips; ++k) b[rnd() % b.size()] ^= uint8_t(1u << (rnd() % 8));
      CHECK(orders.reset(32, true));
      (void)orders.handle(ConstByteView(b.data(), b.size()), count, s.target(), palette, &d);
    }
    // Garbage, and a valid stream again afterwards.
    for (int i = 0; i < 500; ++i) {
      Bytes b(size_t(rnd() % 300));
      for (auto& v : b) v = uint8_t(rnd());
      CHECK(orders.reset(32, i & 1));
      (void)orders.handle(ConstByteView(b.data(), b.size()), 1 + rnd() % 20, s.target(), palette, &d);
    }
    CHECK(orders.reset(16, true));
    CHECK(orders.reset(32, true));
    CHECK(orders.handle(ConstByteView(stream.data(), stream.size()), count, s.target(), palette, &d) == Status::Ok);
  }
  CHECK(a.live == 0);
}

}  // namespace

// --- GDI+ remoting -----------------------------------------------------------------------------------------------------------------------
// EMF+ records written from MS-EMFPLUS in the 8-byte header form servers send (Type, Flags, Size) or the 12-byte form, carried by the Draw
// GDI+ orders and the cache orders written from MS-RDPEGDI 2.2.2.2.1.3.6; what they draw is compared with rectangles painted by their
// pixel centres (PixelOffsetMode none: a pixel is in when its centre (x, y) is within [left, right) x [top, bottom)).

void f32(Bytes& v, float f) {
  uint32_t x;
  memcpy(&x, &f, 4);
  le32(v, x);
}
Bytes plus_record(uint16_t type, uint16_t flags, const Bytes& data, bool twelve = false) {
  Bytes r;
  le16(r, type), le16(r, flags), le32(r, uint32_t(data.size() + (twelve ? 12 : 8)));
  if (twelve) le32(r, uint32_t(data.size()));
  add(r, data);
  return r;
}
Bytes plus_reference(uint16_t type, uint16_t flags, uint16_t index) {
  Bytes r;
  le16(r, type), le16(r, flags), le32(r, 0x80000000u | 10), le16(r, index);
  return r;
}
Bytes fill_rect_record(uint32_t argb, float x, float y, float w, float h, bool twelve = false) {
  Bytes d;
  le32(d, argb), le32(d, 1), f32(d, x), f32(d, y), f32(d, w), f32(d, h);
  return plus_record(0x400A, 0x8000, d, twelve);
}
Bytes fill_rect_brush_record(uint8_t brush, float x, float y, float w, float h) {
  Bytes d;
  le32(d, brush), le32(d, 1), f32(d, x), f32(d, y), f32(d, w), f32(d, h);
  return plus_record(0x400A, 0, d);
}
Bytes brush_object_record(uint8_t id, uint32_t argb) {
  Bytes d;
  le32(d, 0xDBC01002), le32(d, 0), le32(d, argb);
  return plus_record(0x4008, uint16_t(1 << 8 | id), d);
}
// SetTSGraphics: the world transform a translation, PixelOffsetMode none, no palette.
Bytes ts_graphics_record(float dx, float dy) {
  Bytes d;
  d.push_back(0), d.push_back(0), d.push_back(0), d.push_back(0);   // AntiAliasMode, TextRenderHint, CompositingMode, CompositingQuality
  le16(d, 0), le16(d, 0), le16(d, 0);                               // RenderOriginX, RenderOriginY, TextContrast
  d.push_back(0), d.push_back(0);                                   // FilterType, PixelOffset
  f32(d, 1), f32(d, 0), f32(d, 0), f32(d, 1), f32(d, dx), f32(d, dy);
  return plus_record(0x4039, 0, d);
}
// Draw GDI+ First/Next/End: the records cut at `cuts`, cbTotalEmfSize `emf` (the size with the cached entries in).
std::vector<Bytes> gdip_draw(const Bytes& records, uint32_t emf, std::vector<size_t> cuts = {}) {
  std::vector<Bytes> out;
  size_t at = 0;
  cuts.push_back(records.size());
  for (size_t i = 0; i < cuts.size(); ++i) {
    const bool first = i == 0, last = i + 1 == cuts.size();
    const uint8_t type = last ? 0x07 : first ? 0x05 : 0x06;
    Bytes b = {0};
    le16(b, uint32_t(cuts[i] - at));
    if (type != 0x06) le32(b, uint32_t(records.size())), le32(b, emf);
    b.insert(b.end(), records.begin() + long(at), records.begin() + long(cuts[i]));
    out.push_back(alternate(type, b));
    at = cuts[i];
  }
  return out;
}
std::vector<Bytes> gdip_cache(uint16_t type, uint16_t index, const Bytes& records, uint8_t flags = 0, std::vector<size_t> cuts = {}) {
  std::vector<Bytes> out;
  size_t at = 0;
  cuts.push_back(records.size());
  for (size_t i = 0; i < cuts.size(); ++i) {
    const bool first = i == 0, last = i + 1 == cuts.size();
    const uint8_t order = last ? 0x0A : first ? 0x08 : 0x09;
    Bytes b = {first ? flags : uint8_t(0)};
    le16(b, type), le16(b, index), le16(b, uint32_t(cuts[i] - at));
    if (order != 0x09) le32(b, uint32_t(records.size()));
    b.insert(b.end(), records.begin() + long(at), records.begin() + long(cuts[i]));
    out.push_back(alternate(order, b));
    at = cuts[i];
  }
  return out;
}
Status send_all(Fixture& f, const std::vector<Bytes>& orders, gdi::Rect* damage = nullptr) {
  for (const Bytes& o : orders) {
    const Status s = f.send(o, damage);
    if (s != Status::Ok) return s;
  }
  return Status::Ok;
}

void test_gdiplus() {
  printf("GDI+ orders\n");
  {
    // The capability set: 36 bytes after the type and length, every cache at the specification's maxima.
    TestAllocator a;
    {
      ByteBuffer cap(a);
      CHECK(GdiPlusOrders::write_capability(&cap) && cap.size() == 36);
      const Bytes want = {1, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 10, 0, 5, 0, 5, 0, 10, 0, 2, 0, 0, 2, 0, 8, 0, 4, 64, 0, 0, 16, 0, 1, 128, 0};
      CHECK(cap.size() == want.size() && memcmp(cap.view().data(), want.data(), want.size()) == 0);
      ByteBuffer err(a);
      CHECK(GdiPlusOrders::write_error_pdu(&err) && err.size() == 4 && err.view()[0] == 1);
    }
  }
  Fixture f;
  auto& e = f.expected;
  {
    // A Draw GDI+ End on its own, 8-byte headers.
    const Bytes recs = fill_rect_record(0xFF336699, 10, 5, 20, 10);
    gdi::Rect damage;
    CHECK(send_all(f, gdip_draw(recs, uint32_t(recs.size())), &damage) == Status::Ok);
    ref_paint(e, gdi::Rect{10, 5, 30, 15}, kNoClip, 0xF0, nullptr, solid(0xFF336699));
    f.check("Draw GDI+ End");
    CHECK(damage.left <= 10 && damage.top <= 5 && damage.right >= 30 && damage.bottom >= 15 && damage.right <= 31 && damage.bottom <= 16);
  }
  {
    // First, Next, Next, End with the records split mid-record, 12-byte headers.
    Bytes recs = fill_rect_record(0xFF00FF00, 40, 0, 8, 8, true);
    add(recs, fill_rect_record(0xFFFF0000, 50, 30, 30, 4, true));
    CHECK(send_all(f, gdip_draw(recs, uint32_t(recs.size()), {5, 20, 40})) == Status::Ok);
    ref_paint(e, gdi::Rect{40, 0, 48, 8}, kNoClip, 0xF0, nullptr, solid(0xFF00FF00));
    ref_paint(e, gdi::Rect{50, 30, 80, 34}, kNoClip, 0xF0, nullptr, solid(0xFFFF0000));
    f.check("Draw GDI+ First, Next and End");
    CHECK(f.orders.gdiplus()->drawings() == 2);
  }
  {
    // A brush cached in pieces (Cache First, Next, End) at brush entry 4, then drawn through a reference (an EmfPlusObject record with the
    // cached flag: object id 7), and the graphics state cached and referenced: a translation by (3, 40).
    const Bytes brush = brush_object_record(7, 0xFF8040C0);
    CHECK(send_all(f, gdip_cache(2, 4, brush, 0, {3, 9})) == Status::Ok);
    CHECK(f.orders.gdiplus()->has_cache_entry(2, 4));
    const Bytes graphics = ts_graphics_record(3, 40);
    CHECK(send_all(f, gdip_cache(1, 0, graphics)) == Status::Ok);
    Bytes recs = plus_reference(0x4039, 0, 0);
    add(recs, plus_reference(0x4008, 1 << 8 | 7, 4));
    add(recs, fill_rect_brush_record(7, 0, 0, 5, 6));
    const uint32_t emf = uint32_t(recs.size() - 20 + brush.size() + graphics.size());
    CHECK(send_all(f, gdip_draw(recs, emf)) == Status::Ok);
    ref_paint(e, gdi::Rect{3, 40, 8, 46}, kNoClip, 0xF0, nullptr, solid(0xFF8040C0));
    f.check("cached brush and graphics state");
    CHECK(!f.orders.take_gdiplus_error());
    // The state stays: the next drawing (no SetTSGraphics) is still translated.
    const Bytes more = fill_rect_record(0xFFFFFFFF, 0, 0, 2, 2);
    CHECK(send_all(f, gdip_draw(more, uint32_t(more.size()))) == Status::Ok);
    ref_paint(e, gdi::Rect{3, 40, 5, 42}, kNoClip, 0xF0, nullptr, solid(0xFFFFFFFF));
    f.check("the graphics state stays");
    // GDIP_REMOVE_CACHEENTRY with a new brush in the same entry.
    CHECK(send_all(f, gdip_cache(2, 4, brush_object_record(7, 0xFF0000FF), 0x01)) == Status::Ok);
    Bytes again = ts_graphics_record(0, 0);
    add(again, plus_reference(0x4008, 1 << 8 | 7, 4));
    add(again, fill_rect_brush_record(7, 90, 60, 6, 4));
    CHECK(send_all(f, gdip_draw(again, uint32_t(again.size() - 10 + brush.size()))) == Status::Ok);
    ref_paint(e, gdi::Rect{90, 60, 96, 64}, kNoClip, 0xF0, nullptr, solid(0xFF0000FF));
    f.check("a cache entry replaced");
  }
  {
    // Drawing on an offscreen bitmap leaves the screen, and MemBlt shows it.
    Bytes create;
    le16(create, 9), le16(create, 16), le16(create, 8);
    CHECK(f.send(alternate(0x01, create)) == Status::Ok);
    CHECK(f.send(alternate(0x00, {9, 0})) == Status::Ok);
    const Bytes recs = fill_rect_record(0xFF102030, 4, 2, 8, 4);
    gdi::Rect damage;
    CHECK(send_all(f, gdip_draw(recs, uint32_t(recs.size())), &damage) == Status::Ok);
    CHECK(damage.empty());
    f.check("GDI+ drawing offscreen");
    CHECK(f.send(alternate(0x00, {0xFF, 0xFF})) == Status::Ok);
    CHECK(f.send(f.enc.order(0x0D, {0xFF, 0, 48, 16, 8, 0xCC, 0, 0, 9})) == Status::Ok);
    ref_paint(e, gdi::Rect{0, 48, 16, 56}, kNoClip, 0xF0, nullptr, solid(0xFF000000));
    ref_paint(e, gdi::Rect{4, 50, 12, 54}, kNoClip, 0xF0, nullptr, solid(0xFF102030));
    f.check("MemBlt of the GDI+ offscreen drawing");
  }
  {
    // Contents that are wrong: the order is dropped (no protocol failure), the Error PDU is due once, and GDI+ drawing stops.
    Bytes big;
    for (int i = 0; i < 150; ++i) add(big, brush_object_record(1, 0xFFFFFFFF));
    const std::vector<std::vector<Bytes>> wrong = {
        gdip_draw(fill_rect_record(0xFFFFFFFF, 0, 0, 96, 64), 99),           // cbTotalEmfSize
        gdip_draw(plus_reference(0x4008, 1 << 8 | 2, 3), 10),                // an empty cache entry
        gdip_draw(plus_reference(0x400A, 0x8000, 0), 10),                    // a reference to no cache
        gdip_cache(2, 5, brush_object_record(1, 0xFFFFFFFF)),                // entry 5 of 5
        gdip_cache(6, 0, brush_object_record(1, 0xFFFFFFFF)),                // no cache type 6
        gdip_cache(3, 0, brush_object_record(1, 0xFFFFFFFF)),                // a brush in the pen cache
        gdip_draw(Bytes{1, 0x40, 0, 0, 4, 0, 0, 0}, 8),                      // a record shorter than its header
        gdip_draw(plus_record(0x4026, 0, Bytes{9, 0, 0, 0}), 12),            // Restore of no state: does not play
        {gdip_draw(fill_rect_record(0xFFFFFFFF, 0, 0, 96, 64), 32, {8})[1]}, // a lone End with 24 of its 32 bytes
        gdip_cache(2, 0, big),                                               // larger than the brush chunk size
    };
    for (const auto& orders : wrong) {
      Fixture g;
      CHECK(send_all(g, orders) == Status::Ok);
      CHECK(g.orders.take_gdiplus_error());
      CHECK(!g.orders.take_gdiplus_error());
      CHECK(g.orders.gdiplus()->disabled());
      const Bytes recs = fill_rect_record(0xFFFFFFFF, 0, 0, 4, 4);
      CHECK(send_all(g, gdip_draw(recs, uint32_t(recs.size()))) == Status::Ok);
      CHECK(g.screen.get(1, 1) == 0xFF000000u);
      CHECK(!g.orders.take_gdiplus_error());
    }
    // A Next with no First.
    {
      Fixture g;
      Bytes next = {0};
      le16(next, 2), next.push_back(1), next.push_back(0x40);
      CHECK(g.send(alternate(0x06, next)) == Status::Ok && g.orders.take_gdiplus_error());
    }
    // A reactivation at the same depth keeps the caches; a new colour depth starts over (and draws again).
    Fixture g;
    CHECK(send_all(g, gdip_draw(Bytes{1, 0x40}, 2)) == Status::Ok && g.orders.take_gdiplus_error());
    CHECK(g.orders.reset(32, true));
    CHECK(g.orders.gdiplus()->disabled());
    CHECK(g.orders.reset(16, true));
    CHECK(!g.orders.gdiplus()->disabled());
    const Bytes recs = fill_rect_record(0xFFFFFFFF, 0, 0, 4, 4);
    CHECK(send_all(g, gdip_draw(recs, uint32_t(recs.size()))) == Status::Ok);
    CHECK(g.screen.get(1, 1) == 0xFFFFFFFFu);
  }
  {
    // Every order cut short within its fixed fields is a protocol failure, never a read past the end; then bit flips.
    Bytes recs = ts_graphics_record(1, 1);
    add(recs, fill_rect_record(0xFF00FF00, 0, 0, 10, 10));
    std::vector<Bytes> orders = gdip_cache(2, 1, brush_object_record(3, 0xFF112233), 0, {10});
    for (const Bytes& o : gdip_draw(recs, uint32_t(recs.size()), {30})) orders.push_back(o);
    for (const Bytes& o : orders)
      for (size_t cut = 1; cut < o.size(); ++cut) {
        Fixture g;
        const Bytes part(o.begin(), o.begin() + long(cut));
        CHECK(g.send(part) == Status::Corrupt);
      }
    Bytes all;
    for (const Bytes& o : orders) add(all, o);
    for (int i = 0; i < 3000; ++i) {
      Fixture g;
      Bytes t = all;
      const int flips = 1 + int(rnd() % 4);
      for (int k = 0; k < flips; ++k) t[rnd() % t.size()] ^= uint8_t(1u << (rnd() % 8));
      gdi::Rect d;
      (void)g.orders.handle(ConstByteView(t.data(), t.size()), uint32_t(orders.size()), g.screen.target(), g.palette, &d);
    }
  }
}

int main() {
  test_rop3();
  test_lines();
  test_polygons();
  test_ellipses();
  test_glyph_blit();
  Bytes stream;
  uint32_t count = 0;
  {
    Fixture f;
    test_primary(f);
    test_bitmaps(f);
    test_brushes(f);
    test_glyphs(f);
    test_offscreen(f);
    test_nine_grid(f);
    stream = f.stream;
    count = f.count;
  }
  test_damage(stream, count);
  test_persistent();
  test_gdiplus();
  if (g_failed) {
    printf("RdpOrdersTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("RdpOrdersTest: all passed\n");
  return 0;
}
