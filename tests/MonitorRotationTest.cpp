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

// Host-side tests for turned monitors: the coordinate mappings (oriented <-> physical, rectangles, absolute input), the blocked turned copy against
// a plain per-pixel reference (every rotation, scaled and not, odd sizes, damaged arguments), the compositor and the per-monitor views showing a
// turned monitor, the layout's turned rectangles, and SystemMonitors turning the Steam Deck's 800x1280 panel at its native mode only.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "FakeMonitors.hpp"
#include "Hardware/Monitor/MonitorDisplay.hpp"
#include "Hardware/Monitor/MonitorRenderers.hpp"
#include "Hardware/Monitor/MonitorRotation.hpp"
#include "Hardware/Monitor/SystemMonitors.hpp"

using namespace hardware;
using namespace fakemon;

[[noreturn]] void bounds_violation(const char* what, uint64_t index, uint64_t size) {
  printf("BOUNDS VIOLATION: %s (index %llu, size %llu)\n", what, (unsigned long long)index, (unsigned long long)size);
  abort();
}

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return aligned_alloc(64, (size + 63) / 64 * 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    if (alignment < 64) alignment = 64;
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static const MonitorRotation kAll[] = {MonitorRotation::Rotate0, MonitorRotation::Rotate90, MonitorRotation::Rotate180, MonitorRotation::Rotate270};

static uint32_t pixel_of(uint32_t x, uint32_t y) { return 0xFF000000u | (y << 12) | x; }
static std::vector<uint32_t> desktop_picture(uint32_t w, uint32_t h) {
  std::vector<uint32_t> p(size_t{w} * h);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) p[size_t{y} * w + x] = pixel_of(x, y);
  return p;
}

static uint64_t g_seed = 0x9E3779B97F4A7C15ull;
static uint32_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return static_cast<uint32_t>(g_seed >> 16);
}

static void test_mappings() {
  // degrees
  MonitorRotation r = MonitorRotation::Rotate0;
  CHECK(rotation_from_degrees(90, &r) && r == MonitorRotation::Rotate90);
  CHECK(rotation_from_degrees(-90, &r) && r == MonitorRotation::Rotate270);
  CHECK(rotation_from_degrees(540, &r) && r == MonitorRotation::Rotate180);
  CHECK(rotation_from_degrees(0, &r) && r == MonitorRotation::Rotate0);
  CHECK(!rotation_from_degrees(45, &r) && r == MonitorRotation::Rotate0);
  CHECK(rotation_degrees(MonitorRotation::Rotate270) == 270 && rotation_swaps(MonitorRotation::Rotate90) && !rotation_swaps(MonitorRotation::Rotate180));
  for (MonitorRotation a : kAll) {
    CHECK(rotation_compose(a, rotation_inverse(a)) == MonitorRotation::Rotate0);
    for (MonitorRotation b : kAll)
      CHECK(rotation_degrees(rotation_compose(a, b)) == (rotation_degrees(a) + rotation_degrees(b)) % 360);
  }
  // The Steam Deck: an 800x1280 panel whose top is the case's right edge (Rotate90). The desktop's top left is the panel's bottom left, the
  // desktop's top right its top left.
  const MonitorSize deck{1280, 800};
  CHECK(rotated_size(MonitorRotation::Rotate90, MonitorSize{800, 1280}) == deck);
  CHECK(rotate_to_physical(MonitorRotation::Rotate90, deck, {0, 0}) == MonitorPoint({0, 1279}));
  CHECK(rotate_to_physical(MonitorRotation::Rotate90, deck, {1279, 0}) == MonitorPoint({0, 0}));
  CHECK(rotate_to_physical(MonitorRotation::Rotate90, deck, {1279, 799}) == MonitorPoint({799, 0}));
  CHECK(rotate_to_physical(MonitorRotation::Rotate270, deck, {0, 0}) == MonitorPoint({799, 0}));
  CHECK(rotate_to_physical(MonitorRotation::Rotate180, MonitorSize{4, 3}, {0, 0}) == MonitorPoint({3, 2}));
  // Every pixel, every rotation, a few sizes: the mappings are inverse, a bijection onto the physical picture, and the rectangle mapping matches
  // the points (and its inverse is the rotation's inverse).
  const MonitorSize sizes[] = {{1, 1}, {5, 3}, {3, 5}, {17, 9}, {16, 16}};
  for (MonitorSize o : sizes)
    for (MonitorRotation rot : kAll) {
      const MonitorSize p = rotated_size(rot, o);
      std::vector<int> hit(size_t{p.width} * p.height, 0);
      bool ok = true;
      for (uint32_t y = 0; y < o.height; ++y)
        for (uint32_t x = 0; x < o.width; ++x) {
          const MonitorPoint ph = rotate_to_physical(rot, o, {x, y});
          ok = ok && ph.x < p.width && ph.y < p.height && rotate_to_oriented(rot, p, ph) == MonitorPoint({x, y});
          ok = ok && rotate_to_physical(rotation_inverse(rot), p, ph) == MonitorPoint({x, y});
          if (ph.x < p.width && ph.y < p.height) ++hit[size_t{ph.y} * p.width + ph.x];
        }
      for (int h : hit) ok = ok && h == 1;
      CHECK(ok);
      for (int i = 0; i < 40; ++i) {
        MonitorPixels rect;
        rect.x = next_random() % o.width;
        rect.y = next_random() % o.height;
        rect.width = 1 + next_random() % (o.width - rect.x);
        rect.height = 1 + next_random() % (o.height - rect.y);
        const MonitorPixels pr = rotate_rect_to_physical(rot, o, rect);
        bool inside = pr.x + pr.width <= p.width && pr.y + pr.height <= p.height && uint64_t{pr.width} * pr.height == uint64_t{rect.width} * rect.height;
        // the corners of the rectangle land inside the physical one, and its inverse gives the rectangle back
        const MonitorPoint c0 = rotate_to_physical(rot, o, {rect.x, rect.y});
        const MonitorPoint c1 = rotate_to_physical(rot, o, {rect.x + rect.width - 1, rect.y + rect.height - 1});
        inside = inside && c0.x >= pr.x && c0.x < pr.x + pr.width && c1.y >= pr.y && c1.y < pr.y + pr.height;
        inside = inside && rotate_rect_to_physical(rotation_inverse(rot), p, pr) == rect;
        CHECK(inside);
      }
    }
  // absolute input: 0..max onto pixels, the last value on the last pixel, never past it
  CHECK(scale_absolute(0, 32767, 1280) == 0 && scale_absolute(32767, 32767, 1280) == 1279 && scale_absolute(16384, 32767, 1280) == 640);
  CHECK(scale_absolute(70000, 32767, 1280) == 1279 && scale_absolute(5, 0, 1280) == 0 && scale_absolute(5, 10, 0) == 0);
}

// The reference: physical pixel by pixel through rotate_to_oriented and the maps.
static uint32_t reference_pixel(MonitorRotation r, MonitorSize oriented, const RotatedSource& s, uint32_t px, uint32_t py) {
  const MonitorPoint o = rotate_to_oriented(r, rotated_size(r, oriented), {px, py});
  return s.pixels[uint64_t((s.row_base + s.rows[o.y]) * s.pitch + s.column_base + s.columns[o.x])];
}

static void test_gather() {
  for (int round = 0; round < 300; ++round) {
    const MonitorRotation r = kAll[next_random() % 4];
    const MonitorSize oriented{1 + next_random() % 70, 1 + next_random() % 70};
    // the source: the oriented picture at a scale of 1..3 (nearest neighbour), inside a bigger picture at an offset
    const uint32_t scale = 1 + next_random() % 3;
    const uint32_t lw = (oriented.width + scale - 1) / scale, lh = (oriented.height + scale - 1) / scale;
    const uint32_t ox = next_random() % 9, oy = next_random() % 9;
    const uint32_t pitch = ox + lw + next_random() % 5, rows = oy + lh;
    std::vector<uint32_t> source(size_t{pitch} * rows);
    for (size_t i = 0; i < source.size(); ++i) source[i] = next_random();
    std::vector<uint32_t> columns(oriented.width), lines(oriented.height);
    for (uint32_t x = 0; x < oriented.width; ++x) columns[x] = x / scale;
    for (uint32_t y = 0; y < oriented.height; ++y) lines[y] = y / scale;
    RotatedSource s;
    s.pixels = ArrayView<const uint32_t>(source.data(), source.size());
    s.pitch = pitch;
    s.column_base = ox;
    s.row_base = oy;
    s.columns = ArrayView<const uint32_t>(columns.data(), columns.size());
    s.rows = ArrayView<const uint32_t>(lines.data(), lines.size());
    const MonitorSize physical = rotated_size(r, oriented);
    MonitorPixels area;
    area.x = next_random() % physical.width;
    area.y = next_random() % physical.height;
    area.width = 1 + next_random() % (physical.width - area.x);
    area.height = 1 + next_random() % (physical.height - area.y);
    const uint32_t out_pitch = area.width + next_random() % 4;
    std::vector<uint32_t> out(size_t{out_pitch} * area.height, 0xDEADBEEFu);
    CHECK(rotate_gather(r, oriented, area, s, ArrayView<uint32_t>(out.data(), out.size()), out_pitch));
    bool same = true;
    for (uint32_t y = 0; y < area.height; ++y)
      for (uint32_t x = 0; x < out_pitch; ++x) {
        const uint32_t got = out[size_t{y} * out_pitch + x];
        same = same && (x < area.width ? got == reference_pixel(r, oriented, s, area.x + x, area.y + y) : got == 0xDEADBEEFu);   // (the pitch's slack untouched)
      }
    CHECK(same);
  }
  // Damaged arguments are refused, nothing read or written out of bounds (the sanitizers watch).
  std::vector<uint32_t> source(64 * 32, 1), columns(64), lines(32), out(64 * 64);
  for (uint32_t i = 0; i < 64; ++i) columns[i] = i;
  for (uint32_t i = 0; i < 32; ++i) lines[i] = i;
  RotatedSource s;
  s.pixels = ArrayView<const uint32_t>(source.data(), source.size());
  s.pitch = 64;
  s.columns = ArrayView<const uint32_t>(columns.data(), columns.size());
  s.rows = ArrayView<const uint32_t>(lines.data(), lines.size());
  const MonitorSize o{64, 32};      // turned 90: 32 x 64 pixels
  const ArrayView<uint32_t> all(out.data(), out.size());
  CHECK(rotate_gather(MonitorRotation::Rotate90, o, {0, 0, 32, 64}, s, all, 32));
  CHECK(!rotate_gather(MonitorRotation::Rotate90, o, {0, 0, 33, 64}, s, all, 33));             // wider than the physical picture
  CHECK(!rotate_gather(MonitorRotation::Rotate90, o, {1, 0, 32, 1}, s, all, 32));              // runs off its right edge
  CHECK(!rotate_gather(MonitorRotation::Rotate90, o, {0, 0xFFFFFFF0u, 1, 32}, s, all, 32));    // a y that would wrap
  CHECK(!rotate_gather(MonitorRotation::Rotate90, o, {0, 0, 32, 64}, s, all, 31));             // pitch below the width
  CHECK(!rotate_gather(MonitorRotation::Rotate90, o, {0, 0, 32, 64}, s, all.first(32 * 64 - 1), 32));   // output one short
  RotatedSource shorter = s;
  shorter.pixels = s.pixels.first(64 * 32 - 1);      // the source truncated by one pixel
  CHECK(!rotate_gather(MonitorRotation::Rotate90, o, {0, 0, 32, 64}, shorter, all, 32));
  CHECK(rotate_gather(MonitorRotation::Rotate90, o, {0, 1, 32, 63}, shorter, all, 32));        // (the area that does not need the last pixel: rows 1.. show columns ..62)
  RotatedSource left = s;
  left.column_base = -1;                             // a map that points before the source
  CHECK(!rotate_gather(MonitorRotation::Rotate0, o, {0, 0, 64, 32}, left, all, 64));
  CHECK(rotate_gather(MonitorRotation::Rotate0, o, {1, 0, 63, 32}, left, all, 64));
  RotatedSource wide = s;
  wide.column_base = 1;                              // a column past the pitch (it would read the next row)
  CHECK(!rotate_gather(MonitorRotation::Rotate180, o, {0, 0, 64, 32}, wide, all, 64));
  RotatedSource bad_map = s;
  bad_map.columns = s.columns.first(10);             // a map shorter than the picture
  CHECK(!rotate_gather(MonitorRotation::Rotate0, o, {0, 0, 4, 4}, bad_map, all, 64));
  RotatedSource flipped = s;
  std::vector<uint32_t> broken(lines);
  broken[5] ^= 0x40000000u;                          // a bit flipped in the row map: far past the source
  flipped.rows = ArrayView<const uint32_t>(broken.data(), broken.size());
  CHECK(!rotate_gather(MonitorRotation::Rotate270, o, {0, 0, 32, 64}, flipped, all, 32));
  CHECK(rotate_gather(MonitorRotation::Rotate270, o, {0, 0, 0, 0}, s, ArrayView<uint32_t>(), 0));   // nothing to do
}

static void test_layout() {
  TestAllocator a;
  {
    MonitorLayout layout(a);
    // The Deck's panel turned, then a 1920x1080 monitor beside it.
    CHECK(layout.add(0, 800, 1280, MonitorRotation::Rotate90) && layout.add(1, 1920, 1080));
    CHECK(layout.at(0).rect == MonitorRect({0, 0, 1280, 800}) && layout.at(1).rect == MonitorRect({1280, 0, 1920, 1080}));
    CHECK(layout.at(0).oriented_size() == MonitorSize({1280, 800}) && layout.at(0).physical_width == 800);
    // the external monitor turned to portrait: 1080x1920, still to the right, touching
    CHECK(layout.set_rotation(1, MonitorRotation::Rotate270) && layout.at(1).rect.width == 1080 && layout.at(1).rect.height == 1920 && layout.connected());
    // at 200 %: 540x960
    CHECK(layout.set_mode(1, 1920, 1080, 200) && layout.at(1).rect.width == 540 && layout.at(1).rect.height == 960 && layout.at(1).rotation == MonitorRotation::Rotate270);
    // a plain resize keeps the rotation (the mode at 100 %)
    CHECK(layout.resize(1, 1280, 1024) && layout.at(1).rect.width == 1024 && layout.at(1).rect.height == 1280);
    CHECK(!layout.set_rotation(7, MonitorRotation::Rotate90));
    // set_rotation that does not change it changes nothing
    const MonitorRect before = layout.at(0).rect;
    CHECK(layout.set_rotation(0, MonitorRotation::Rotate90) && layout.at(0).rect == before);

    // From the surface (the pixels in a row: the panel 800x1280, then the other 1280x1024) back to the desktop.
    CHECK(layout.resize(1, 1280, 1024) && layout.set_rotation(1, MonitorRotation::Rotate0));
    CHECK(layout.at(1).rect == MonitorRect({1280, 0, 1280, 1024}));
    const ScanoutPlacement places[2] = {{0, 0, 0, 800, 1280}, {1, 800, 0, 1280, 1024}};
    const ArrayView<const ScanoutPlacement> pv(places, 2);
    int32_t x = -1, y = -1;
    // the panel's pixel (0, 0) - its top left as it scans out - is the desktop's top right of the panel (the panel's top is on the right)
    CHECK(layout.surface_to_desktop(pv, 0, 0, &x, &y) && x == 1279 && y == 0);
    CHECK(layout.surface_to_desktop(pv, 0, 1279, &x, &y) && x == 0 && y == 0);
    CHECK(layout.surface_to_desktop(pv, 799, 1279, &x, &y) && x == 0 && y == 799);
    CHECK(layout.surface_to_desktop(pv, 400, 640, &x, &y) && x == 639 && y == 400);
    // the other monitor: its pixels at 800.. are desktop 1280..
    CHECK(layout.surface_to_desktop(pv, 800, 0, &x, &y) && x == 1280 && y == 0);
    CHECK(layout.surface_to_desktop(pv, 2079, 1023, &x, &y) && x == 2559 && y == 1023);
    // below the shorter monitor (the surface is 1280 high): the nearest pixel of it
    CHECK(layout.surface_to_desktop(pv, 1000, 1200, &x, &y) && x == 1480 && y == 1023);
    // at 200 % the turned panel's pixels are halved
    CHECK(layout.set_mode(0, 800, 1280, 200) && layout.at(0).rect.width == 640 && layout.at(0).rect.height == 400);
    layout.pack_row();
    CHECK(layout.surface_to_desktop(pv, 0, 1279, &x, &y) && x == 0 && y == 0);
    CHECK(layout.surface_to_desktop(pv, 799, 0, &x, &y) && x == 639 && y == 399);
    CHECK(!layout.surface_to_desktop(ArrayView<const ScanoutPlacement>(), 0, 0, &x, &y));
    CHECK(layout.set_enabled(0, false) && layout.set_enabled(1, false) && !layout.surface_to_desktop(pv, 0, 0, &x, &y));
  }
  CHECK(a.live == 0);
}

// The compositor: what lands on each physical pixel is the desktop pixel the oriented point shows.
static void test_display() {
  TestAllocator a;
  {
    // The Deck: an 800x1280 surface, the desktop 1280x800.
    FakeGpu gpu;
    gpu.w = 800;
    gpu.h = 1280;
    MonitorLayout layout(a);
    CHECK(layout.add(0, 800, 1280, MonitorRotation::Rotate90));
    const ScanoutPlacement one[1] = {{0, 0, 0, 800, 1280}};
    MonitorDisplay display(gpu, a);
    CHECK(display.update(layout, one, 1) && display.scaling() && display.width() == 1280 && display.height() == 800);
    std::vector<uint32_t> picture = desktop_picture(1280, 800);
    display.blit(0, 0, 1280, 800, picture.data(), 1280);
    bool all = true;
    for (uint32_t py = 0; py < 1280; ++py)
      for (uint32_t px = 0; px < 800; ++px) {
        const MonitorPoint o = rotate_to_oriented(MonitorRotation::Rotate90, MonitorSize{800, 1280}, {px, py});
        all = all && gpu.screen[size_t{py} * 800 + px] == pixel_of(o.x, o.y);
      }
    CHECK(all);
    // the desktop's top left is the panel's bottom left; its top right the panel's top left
    CHECK(gpu.screen[size_t{1279} * 800] == pixel_of(0, 0) && gpu.screen[0] == pixel_of(1279, 0));
    // strips of kRotateBlock rows: one blit each
    CHECK(gpu.blits == int((1280 + kRotateBlock - 1) / kRotateBlock));
    // a small damaged rectangle: only its pixels change (desktop 100..109 x 50..53 = panel columns 50..53, rows 1170..1179)
    gpu.screen.assign(size_t{800} * 1280, 0);
    display.blit(100, 50, 10, 4, picture.data() + 50 * 1280 + 100, 1280);
    uint32_t changed = 0;
    for (uint32_t v : gpu.screen) changed += v != 0;
    CHECK(changed == 40 && gpu.screen[size_t{1279 - 100} * 800 + 50] == pixel_of(100, 50) && gpu.screen[size_t{1279 - 109} * 800 + 53] == pixel_of(109, 53));
    // a blit that runs off the desktop: harmless
    display.blit(1270, 790, 100, 100, picture.data(), 1280);

    // Two monitors: a 1024x768 one at 100 % turned 180 and a 1280x1024 one at 200 % turned 270 (a 512x640 desktop), the desktop drawn at 100 %.
    FakeGpu gpu2;
    gpu2.w = 1024 + 1280;
    gpu2.h = 1024;
    MonitorLayout two(a);
    CHECK(two.add(0, 1024, 768, MonitorRotation::Rotate180) && two.add(1, 1280, 1024, MonitorRotation::Rotate270) && two.set_mode(1, 1280, 1024, 200));
    CHECK(two.at(1).rect == MonitorRect({1024, 0, 512, 640}));
    const ScanoutPlacement places[2] = {{0, 0, 0, 1024, 768}, {1, 1024, 0, 1280, 1024}};
    MonitorDisplay both(gpu2, a);
    CHECK(both.update(two, places, 2) && both.width() == 1536 && both.height() == 768);
    std::vector<uint32_t> wide = desktop_picture(1536, 768);
    both.blit(0, 0, 1536, 768, wide.data(), 1536);
    bool first = true, second = true;
    for (uint32_t py = 0; py < 768; ++py)
      for (uint32_t px = 0; px < 1024; ++px) first = first && gpu2.screen[size_t{py} * gpu2.w + px] == pixel_of(1023 - px, 767 - py);
    for (uint32_t py = 0; py < 1024; ++py)
      for (uint32_t px = 0; px < 1280; ++px) {
        const MonitorPoint o = rotate_to_oriented(MonitorRotation::Rotate270, MonitorSize{1280, 1024}, {px, py});
        second = second && gpu2.screen[size_t{py} * gpu2.w + 1024 + px] == pixel_of(1024 + o.x / 2, o.y / 2);
      }
    CHECK(first && second);
    // HiDPI: the desktop drawn at 200 %: the second monitor (at 200 %) is 1:1 turned, the first (100 %) every other pixel
    CHECK(both.update(two, places, 2, 200) && both.width() == 3072 && both.height() == 1536);
    std::vector<uint32_t> big = desktop_picture(3072, 1536);
    both.blit(0, 0, 3072, 1536, big.data(), 3072);
    CHECK(gpu2.screen[0] == pixel_of(2 * 1023, 2 * 767) && gpu2.screen[size_t{767} * gpu2.w + 1023] == pixel_of(0, 0));
    const MonitorPoint o = rotate_to_oriented(MonitorRotation::Rotate270, MonitorSize{1280, 1024}, {7, 9});
    CHECK(gpu2.screen[size_t{9} * gpu2.w + 1024 + 7] == pixel_of(2048 + o.x, o.y));
  }
  CHECK(a.live == 0);
}

// The per-monitor views (monitors at different scales): a turned monitor's picture has its turned size and is turned when it is presented.
static void test_renderers() {
  TestAllocator a;
  {
    FakeGpu gpu;
    gpu.w = 800 + 400;
    gpu.h = 1280;
    MonitorLayout mixed(a);
    // A: the Deck's panel at 200 % turned 90 (pixels 800x1280, picture 1280x800, layout 640x400); B: 400x300 at 100 % beside it.
    CHECK(mixed.add(0, 800, 1280, MonitorRotation::Rotate90) && mixed.set_mode(0, 800, 1280, 200) && mixed.add(1, 400, 300));
    CHECK(MonitorRenderers::mixed_scales(mixed) && mixed.at(0).rect == MonitorRect({0, 0, 640, 400}));
    const ScanoutPlacement two[2] = {{0, 0, 0, 800, 1280}, {1, 800, 0, 400, 300}};
    MonitorRenderers views(gpu, a);
    CHECK(views.update(mixed, two, 2) && views.view_count() == 2);
    graphics::IRenderer2D& r = views.renderer();
    CHECK(r.extent().width == 1040 && r.extent().height == 400);
    r.clear(0xFF000000u);
    r.fill_rect({10, 20, 5, 3}, 0xFFFF0000u);      // on A: picture pixels 20..29 x 40..45
    r.fill_rect({650, 10, 4, 4}, 0xFF00FF00u);     // on B: its pixels 10..13 x 10..13
    r.present();
    auto at = [&](uint32_t x, uint32_t y) { return gpu.screen[size_t{y} * gpu.w + x] & 0xFFFFFF; };
    auto on_a = [&](uint32_t ox, uint32_t oy) {
      const MonitorPoint p = rotate_to_physical(MonitorRotation::Rotate90, MonitorSize{1280, 800}, {ox, oy});
      return at(p.x, p.y);
    };
    CHECK(on_a(20, 40) == 0xFF0000 && on_a(29, 45) == 0xFF0000 && on_a(19, 40) == 0 && on_a(30, 40) == 0 && on_a(20, 46) == 0);
    CHECK(at(810, 10) == 0x00FF00 && at(813, 13) == 0x00FF00 && at(814, 10) == 0);
    // the picture read back is the layout's, upright
    std::vector<uint32_t> frame(1040 * 400, 0);
    CHECK(r.read_frame(ArrayView<uint32_t>(frame.data(), frame.size())));
    CHECK((frame[21 * 1040 + 12] & 0xFFFFFF) == 0xFF0000 && (frame[11 * 1040 + 651] & 0xFFFFFF) == 0x00FF00);
  }
  CHECK(a.live == 0);
}

// An EDID of a built-in 800x1280 panel (the Deck's look-alike).
static Bytes panel_edid() {
  Bytes e = dell_edid(false);
  e[8] = 0x59; e[9] = 0x96;   // "VLV"
  e[21] = 10; e[22] = 16;
  e[35] = e[36] = e[37] = 0;
  for (int i = 38; i < 54; i += 2) { e[i] = 1; e[i + 1] = 1; }
  put_dtd(&e[54], 6600, 800, 40, 1280, 20, 100, 160, false);
  put_text(&e[72], 0xFC, "ANX7530 U");
  fix_checksum(e.data());
  return e;
}

static void test_system_monitors() {
  TestAllocator a;
  {
    // The firmware's framebuffer, already turned by the firmware (1280x800): the panel stays as it is.
    FakeGpu gop;
    gop.w = 1280;
    gop.h = 800;
    SystemMonitors fw(&gop, a);
    fw.initialize();
    fw.set_panel_orientation(MonitorRotation::Rotate90, 800, 1280);
    CHECK(fw.rotation_of(fw.layout().at(0).id) == MonitorRotation::Rotate0 && !fw.needs_compositing());
    CHECK(fw.apply() && fw.desktop_width() == 1280 && fw.desktop_height() == 800);
    // A framebuffer at the panel's native scan-out (800x1280): turned, a 1280x800 desktop on an 800x1280 surface.
    FakeGpu native;
    native.w = 800;
    native.h = 1280;
    SystemMonitors deck(&native, a);
    deck.initialize();
    deck.set_panel_orientation(MonitorRotation::Rotate90, 800, 1280);
    const uint32_t id = deck.layout().at(0).id;
    CHECK(deck.rotation_of(id) == MonitorRotation::Rotate90 && deck.needs_compositing() && deck.panel_orientation() == MonitorRotation::Rotate90);
    CHECK(deck.apply() && deck.desktop_width() == 1280 && deck.desktop_height() == 800 && deck.surface_width() == 800 && deck.surface_height() == 1280);
    // A tablet over the surface (QEMU's window shows the pixels as they scan out): its top left is the desktop's top right.
    int32_t x = 0, y = 0;
    CHECK(deck.absolute_to_desktop(0, 32767, 0, 32767, &x, &y) && x == 1279 && y == 0);
    CHECK(deck.absolute_to_desktop(0, 32767, 32767, 32767, &x, &y) && x == 0 && y == 0);
    CHECK(deck.absolute_to_desktop(32767, 32767, 16384, 32767, &x, &y) && x == 639 && y == 799);
    CHECK(!deck.absolute_to_desktop(5, 0, 5, 10, &x, &y));
    // the user turns it back (and the save/restore that Display Settings' Revert uses brings the rotation back)
    SystemMonitors::State saved;
    deck.save(&saved);
    CHECK(deck.set_rotation(id, MonitorRotation::Rotate0) && deck.apply() && deck.desktop_width() == 800 && deck.desktop_height() == 1280 && !deck.needs_compositing());
    CHECK(deck.restore(saved) && deck.rotation_of(id) == MonitorRotation::Rotate90 && deck.apply() && deck.desktop_width() == 1280);
    CHECK(!deck.set_rotation(999, MonitorRotation::Rotate90) && !deck.set_rotation(id, static_cast<MonitorRotation>(7)));

    // A display driver that reads connectors: the panel on an Internal connector (EDID native 800x1280) and an external monitor.
    FakeSource src;
    src.add("eDP-1", panel_edid(), true, ConnectorType::Internal);
    src.add("DP-1", small_edid());
    FakeGpu gpu;
    gpu.source = &src;
    gpu.w = 800;
    gpu.h = 1280;
    SystemMonitors m(&gpu, a);
    m.initialize();
    CHECK(m.layout().count() == 2 && m.rotation_of(0) == MonitorRotation::Rotate0);
    m.set_panel_orientation(MonitorRotation::Rotate90, 800, 1280);
    CHECK(m.rotation_of(0) == MonitorRotation::Rotate90 && m.rotation_of(1) == MonitorRotation::Rotate0);   // (only the built-in panel)
    CHECK(m.layout().at(m.layout().find(0)).rect == MonitorRect({0, 0, 1280, 800}) && m.layout().at(m.layout().find(1)).rect == MonitorRect({1280, 0, 1920, 1080}));
    CHECK(m.apply() && m.desktop_width() == 3200 && m.desktop_height() == 1080);
    // the surface holds the pixels as they scan out: the panel's 800x1280, then 1920x1080
    CHECK(src.last.size() == 2 && src.last[0].width == 800 && src.last[0].height == 1280 && src.last[1].x == 800 && src.last_w == 2720 && src.last_h == 1280);
    // the external monitor turned to portrait, at 175 %: 1080 / 1.75 = 617 is under 640, so the scale drops to the largest that fits (150 %)
    CHECK(m.set_scale(1, 175) && m.scale_of(1) == 175);
    CHECK(m.set_rotation(1, MonitorRotation::Rotate90) && m.scale_of(1) == 150 && m.layout().at(m.layout().find(1)).rect.width == 720);
    // when the panel's resolution is set to its turned size (1280x800, if a device offers it) it shows as it is; back at native, turned again
    m.set_panel_orientation(MonitorRotation::Rotate90, 800, 1280);
    CHECK(m.rotation_of(0) == MonitorRotation::Rotate90);
  }
  CHECK(a.live == 0);
}

int main() {
  test_mappings();
  test_gather();
  test_layout();
  test_display();
  test_renderers();
  test_system_monitors();
  if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
  printf("monitor rotation tests passed\n");
  return 0;
}
