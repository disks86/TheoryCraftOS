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

// PSR2 selective fetch (document 12.11.4): the SU area of a commit (damage, moved planes, the full-update cases, the line-0 and
// version 30 Panel Replay workarounds, alignment to the granularity or the DSC slice height, the early-transport cursor growth),
// the plane registers and PSR2_MAN_TRK_CTL computed by hand per version, the register writes of a commit, turning it off, refused
// input, and random rectangles that must always give an aligned area inside the pipe.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSelFetch.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.pipe_mask = 0xF;
  info.transcoder_mask = version >= 14 ? 0x0F : 0x1F;
  for (auto& n : info.planes_per_pipe) n = 4;
  return info;
}

SfContext ctx_1080p() {
  SfContext c;
  c.width = 1920, c.height = 1080, c.y_granularity = 4;
  return c;
}

SfPlane full_plane(uint8_t index) {
  SfPlane p;
  p.plane = index;
  p.visible = p.was_visible = true;
  p.dst = SfRect{0, 0, 1920, 1080};
  p.old_dst = p.dst;
  p.src_width = 1920;
  return p;
}

SuArea area_of(const DisplayInfo& info, const SfContext& ctx, std::vector<SfPlane> planes, SfCursor cursor = {}) {
  SuArea a;
  CHECK(compute_su_area(info, ctx, ArrayView<const SfPlane>(planes.data(), planes.size()), cursor, &a) == SfStatus::Ok);
  return a;
}

void test_area() {
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12);
  SfContext ctx = ctx_1080p();
  SfPlane p = full_plane(0);
  // No damage: empty.
  SuArea a = area_of(tgl, ctx, {p});
  CHECK(!a.full_update && a.y1 == 0 && a.y2 == 0 && a.empty());
  // Damage 100..150 -> aligned to 4: 100..152.
  p.damage = SfRect{10, 100, 20, 150};
  a = area_of(tgl, ctx, {p});
  CHECK(!a.full_update && a.y1 == 100 && a.y2 == 152);
  // Damage outside the plane is clipped to it.
  SfPlane small = full_plane(1);
  small.dst = SfRect{0, 500, 100, 600};
  small.damage = SfRect{0, 400, 100, 550};
  a = area_of(tgl, ctx, {small});
  CHECK(a.y1 == 500 && a.y2 == 552);
  // A moved plane: old and new rectangles.
  SfPlane m = full_plane(1);
  m.old_dst = SfRect{0, 0, 100, 50};
  m.dst = SfRect{0, 201, 100, 261};
  m.changed = true;
  a = area_of(tgl, ctx, {m});
  CHECK(a.y1 == 0 && a.y2 == 264);
  // A plane that disappeared: its old rectangle.
  SfPlane gone = m;
  gone.visible = false;
  gone.old_dst = SfRect{0, 30, 100, 41};
  a = area_of(tgl, ctx, {gone});
  CHECK(a.y1 == 28 && a.y2 == 44);
  // The cursor moved.
  SfCursor cur;
  cur.visible = true, cur.changed = true;
  cur.old_dst = SfRect{0, 900, 64, 964}, cur.dst = SfRect{0, 990, 64, 1054};
  a = area_of(tgl, ctx, {p}, cur);
  CHECK(a.y1 == 100 && a.y2 == 1056);
  // Damage reaching past the bottom is clipped to the pipe.
  SfPlane tall = full_plane(0);
  tall.damage = SfRect{0, 1070, 10, 5000};
  a = area_of(tgl, ctx, {tall});
  CHECK(a.y1 == 1068 && a.y2 == 1080);

  // Full updates: scaled, rotated, negative position, pipe scaler, asynchronous flip.
  SfPlane s = p;
  s.scaled = true;
  CHECK(area_of(tgl, ctx, {s}).full_update);
  s = p, s.rotated = true;
  CHECK(area_of(tgl, ctx, {s}).full_update);
  s = p, s.dst.y1 = -4;
  CHECK(area_of(tgl, ctx, {s}).full_update);
  SfContext k = ctx;
  k.pipe_scaler = true;
  a = area_of(tgl, k, {p});
  CHECK(a.full_update && a.y1 == 0 && a.y2 == 1080);
  k = ctx, k.async_flip = true;
  CHECK(area_of(tgl, k, {p}).full_update);
  // An invisible scaled plane does not force a full update.
  s = p, s.scaled = true, s.visible = false, s.was_visible = false;
  CHECK(!area_of(tgl, ctx, {s, p}).full_update);

  // Start at line 0 (MSO, Wa_16029024088) only when something changed.
  k = ctx, k.start_at_line0 = true;
  a = area_of(tgl, k, {p});
  CHECK(a.y1 == 0 && a.y2 == 152);
  SfPlane quiet = full_plane(0);
  CHECK(area_of(tgl, k, {quiet}).empty());

  // ADL-P with DSC: the slice height (108).
  const DisplayInfo adlp = info_of(Platform::AlderLakeP, 13);
  k = ctx, k.dsc_slice_height = 108;
  a = area_of(adlp, k, {p});
  CHECK(a.y1 == 0 && a.y2 == 216);
  a = area_of(tgl, k, {p});   // Tiger Lake keeps the SU granularity
  CHECK(a.y1 == 100 && a.y2 == 152);

  // Early transport: the area grows to hold the cursor, aligned again (granularity 8).
  k = ctx, k.early_transport = true, k.y_granularity = 8;
  SfCursor c2;
  c2.visible = true, c2.dst = SfRect{0, 140, 64, 204};
  a = area_of(info_of(Platform::LunarLake, 20), k, {p}, c2);
  CHECK(a.y1 == 96 && a.y2 == 208);
  c2.dst = SfRect{0, 600, 64, 664};   // not touching: unchanged
  a = area_of(info_of(Platform::LunarLake, 20), k, {p}, c2);
  CHECK(a.y1 == 96 && a.y2 == 152);

  // Version 30 Panel Replay on external DP: an empty area becomes one line (then aligned) on wide modes.
  const DisplayInfo ptl = info_of(Platform::PantherLake, 30);
  k = ctx, k.pr_external_v30 = true;
  a = area_of(ptl, k, {quiet});
  CHECK(a.y1 == 0 && a.y2 == 4);
  k.width = 272;
  CHECK(area_of(ptl, k, {quiet}).empty());
  k.width = 600, k.uhbr = true;
  CHECK(area_of(ptl, k, {quiet}).empty());
  k.width = 615;
  CHECK(!area_of(ptl, k, {quiet}).empty());
  k.width = 1000, k.ycbcr420 = true;
  CHECK(area_of(ptl, k, {quiet}).empty());
  k.uhbr = false;
  CHECK(!area_of(ptl, k, {quiet}).empty());

  // Refused input.
  SuArea out;
  std::vector<SfPlane> one = {p};
  const ArrayView<const SfPlane> view(one.data(), one.size());
  CHECK(compute_su_area(info_of(Platform::IceLake, 11), ctx, view, SfCursor{}, &out) == SfStatus::NoSelectiveFetch);
  k = ctx, k.pipe = 5;
  CHECK(compute_su_area(tgl, k, view, SfCursor{}, &out) == SfStatus::NoSuchPipe);
  k = ctx, k.y_granularity = 0;
  CHECK(compute_su_area(tgl, k, view, SfCursor{}, &out) == SfStatus::BadInput);
  k = ctx, k.y_granularity = 7;   // 1080 is not a multiple of 7
  CHECK(compute_su_area(tgl, k, view, SfCursor{}, &out) == SfStatus::BadInput);
  std::vector<SfPlane> bad = {p};
  bad[0].plane = 6;
  CHECK(compute_su_area(tgl, ctx, ArrayView<const SfPlane>(bad.data(), bad.size()), SfCursor{}, &out) == SfStatus::BadInput);
}

void test_random_areas() {
  const DisplayInfo info = info_of(Platform::MeteorLake, 14);
  srand(12345);
  for (int i = 0; i < 2000; ++i) {
    SfContext ctx = ctx_1080p();
    const uint16_t grans[] = {1, 2, 4, 8, 12, 20, 24, 40, 54};
    ctx.y_granularity = grans[rand() % 9];
    ctx.early_transport = rand() & 1;
    std::vector<SfPlane> planes;
    for (int n = 0; n < 1 + rand() % 4; ++n) {
      SfPlane p;
      p.plane = uint8_t(n);
      p.visible = rand() & 1, p.was_visible = rand() & 1, p.changed = rand() & 1;
      auto rect = [] {
        const int32_t y = rand() % 3000 - 1000, x = rand() % 3000 - 1000;
        return SfRect{x, y, x + rand() % 2000, y + rand() % 2000};
      };
      p.dst = rect(), p.old_dst = rect(), p.damage = rect();
      if (p.dst.y1 < 0) p.dst.y1 = 0;   // keep most commits partial
      if (p.dst.x1 < 0) p.dst.x1 = 0;
      planes.push_back(p);
    }
    SfCursor cur;
    cur.visible = rand() & 1;
    cur.dst = SfRect{0, rand() % 1200 - 60, 64, 0};
    cur.dst.y2 = cur.dst.y1 + 64;
    SuArea a;
    CHECK(compute_su_area(info, ctx, ArrayView<const SfPlane>(planes.data(), planes.size()), cur, &a) == SfStatus::Ok);
    CHECK(a.y1 <= a.y2 && a.y2 <= 1080);
    if (!a.full_update && a.y2 > a.y1) CHECK(a.y1 % ctx.y_granularity == 0 && a.y2 % ctx.y_granularity == 0);
    for (const SfPlane& p : planes) {
      const SfPlaneRegs regs = sel_fetch_plane_regs(p, p, a, ctx.early_transport);
      if (regs.enable) CHECK((regs.size >> 16) < 1080 && p.visible);
    }
  }
}

void test_registers() {
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12), adlp = info_of(Platform::AlderLakeP, 13);
  SfPlane p = full_plane(0);
  SuArea a;
  a.y1 = 100, a.y2 = 152;
  SfPlaneRegs r = sel_fetch_plane_regs(p, p, a, false);
  CHECK(r.enable && r.pos == 100u << 16 && r.offset == 100u << 16 && r.size == (51u << 16 | 1919u));
  // A plane lower down and offset in its surface; with early transport its position is relative to the area.
  SfPlane q = full_plane(1);
  q.dst = SfRect{64, 120, 576, 400}, q.surface_x = 8, q.surface_y = 16, q.src_width = 512;
  r = sel_fetch_plane_regs(q, q, a, false);
  CHECK(r.enable && r.pos == (120u << 16 | 64u) && r.offset == (16u << 16 | 8u) && r.size == (31u << 16 | 511u));
  r = sel_fetch_plane_regs(q, q, a, true);
  CHECK(r.pos == (20u << 16 | 64u));
  SfPlane early = q;
  early.dst.y1 = 50;
  r = sel_fetch_plane_regs(early, early, a, true);   // starts above the area: clamped at 0, clip 50 lines into the plane
  CHECK(r.pos == (0u << 16 | 64u) && r.offset == ((16u + 50u) << 16 | 8u));
  // The UV plane counts half lines (ceil).
  SfPlane uv = early;
  uv.uv_plane = true;
  uv.dst.y1 = 49;
  r = sel_fetch_plane_regs(uv, uv, a, false);
  CHECK(r.offset == ((16u + 26u) << 16 | 8u));
  // A linked Y plane uses its UV plane's area.
  SfPlane y = full_plane(2);
  y.dst = SfRect{0, 0, 10, 10};
  r = sel_fetch_plane_regs(y, q, a, false);
  CHECK(r.enable && r.size == (31u << 16 | 1919u));
  // Outside the area, invisible, empty area: off.
  SfPlane off = q;
  off.dst = SfRect{0, 500, 10, 600};
  CHECK(!sel_fetch_plane_regs(off, off, a, false).enable);
  off = q, off.visible = false;
  CHECK(!sel_fetch_plane_regs(off, off, a, false).enable);
  CHECK(!sel_fetch_plane_regs(q, q, SuArea{}, false).enable);
  // Full update: the whole plane.
  SuArea full;
  full.full_update = true, full.y2 = 1080;
  r = sel_fetch_plane_regs(q, q, full, false);
  CHECK(r.enable && r.pos == (120u << 16 | 64u) && r.size == (279u << 16 | 511u));

  // PSR2_MAN_TRK_CTL: 4-line units on Tiger Lake, lines on ADL-P/14+.
  CHECK(man_trk_value(tgl, a) == (1u << 31 | 1u << 1 | 26u << 21 | 39u << 11));
  CHECK(man_trk_value(tgl, full) == (1u << 31 | 1u << 1 | 1u << 2));
  CHECK(man_trk_value(adlp, a) == (1u << 31 | 100u << 16 | 151u));
  CHECK(man_trk_value(adlp, full) == (1u << 31 | 1u << 13));
  CHECK(man_trk_value(info_of(Platform::LunarLake, 20), SuArea{}) == 1u << 31);
}

void test_program() {
  RegisterModel regs("display", 0x200000);
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12);
  IntelDisplaySklSelFetch sf(regs, tgl);
  SfContext ctx = ctx_1080p();
  std::vector<SfPlane> planes = {full_plane(0), full_plane(1)};
  planes[1].dst = SfRect{0, 500, 100, 600};
  SuArea a;
  a.y1 = 100, a.y2 = 152;
  SfCursor cur;
  cur.visible = true, cur.dst = SfRect{0, 130, 64, 194}, cur.ctl = 0x04000027u, cur.pos = 130u << 16;
  const ArrayView<const SfPlane> view(planes.data(), planes.size());
  CHECK(sf.program(ctx, view, cur, a, false) == SfStatus::Ok);
  CHECK(regs.wrote_exactly({{0x60910, man_trk_value(tgl, a)},
                            {0x70894, 100u << 16},
                            {0x7089C, 100u << 16},
                            {0x70898, 51u << 16 | 1919u},
                            {0x70890, 1u << 31},
                            {0x708B0, 0},
                            {0x70880, 0x04000027u}}));
  // An invalidate's continuous full frame: PSR2_MAN_TRK_CTL left alone below 20; the cursor outside the area: 0.
  const uint64_t n = regs.write_count();
  cur.dst = SfRect{0, 800, 64, 864};
  CHECK(sf.program(ctx, view, cur, a, true) == SfStatus::Ok);
  CHECK(regs.writes_to(0x60910).size() == 1 && regs.writes_to(0x70880).back() == 0 && regs.write_count() == n + 6);
  // Off.
  CHECK(sf.disable(0) == SfStatus::Ok);
  CHECK(regs.writes_to(0x708F0).back() == 0 && regs.writes_to(0x70880).back() == 0 && regs.writes_to(0x70920).empty());
  CHECK(sf.disable(7) == SfStatus::NoSuchPipe);
  // Bad input.
  std::vector<SfPlane> bad = {full_plane(0)};
  bad[0].linked_uv = 3;
  CHECK(sf.program(ctx, ArrayView<const SfPlane>(bad.data(), bad.size()), cur, a, false) == SfStatus::BadInput);
  IntelDisplaySklSelFetch icl(regs, info_of(Platform::IceLake, 11));
  CHECK(icl.program(ctx, view, cur, a, false) == SfStatus::NoSelectiveFetch && icl.disable(0) == SfStatus::NoSelectiveFetch);

  // Lunar Lake, pipe B, early transport with two DSC engines.
  RegisterModel lr("display", 0x200000);
  const DisplayInfo lnl = info_of(Platform::LunarLake, 20);
  IntelDisplaySklSelFetch lsf(lr, lnl);
  SfContext lc = ctx_1080p();
  lc.pipe = 1, lc.transcoder = 1, lc.early_transport = true, lc.dsc_slice_height = 54, lc.dsc_engines = 2;
  SuArea la;
  la.y1 = 108, la.y2 = 216;
  cur.pos = 0x12345;
  CHECK(lsf.program(lc, view, cur, la, true) == SfStatus::Ok);   // version 20: the continuous full frame does not hold it back
  CHECK(lr.peek(0x61910) == (1u << 31 | 108u << 16 | 215u));
  CHECK(lr.peek(0x71074) == (1919u << 16 | 107u));
  CHECK(lr.peek(0x78264) == (2u << 20 | 108u) && lr.peek(0x78364) == (2u << 20 | 108u));
  CHECK(lr.peek(0x7108C) == 0x12345u);
  SuArea lfull;
  lfull.full_update = true, lfull.y2 = 1080;
  CHECK(lsf.program(lc, view, cur, lfull, false) == SfStatus::Ok);
  CHECK(lr.peek(0x71074) == 0 && lr.peek(0x78264) == 0 && lr.peek(0x61910) == (1u << 31 | 1u << 13));
}

}  // namespace

int main() {
  test_area();
  test_random_areas();
  test_registers();
  test_program();
  if (g_failed) {
    printf("IntelDisplaySklSelFetchTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklSelFetchTest: passed\n");
  return 0;
}
