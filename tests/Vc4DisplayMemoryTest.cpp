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

// Vc4DisplayMemory: the display-list, LBM and UPM allocators and the size formulas of Vc4Display.md section 9 and Vc4Display.Downstream.md section 4,
// with values worked out by hand from the documents. Exhaustion, double release, bad sizes.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayMemory.hpp"

using namespace hardware::vc4_display;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void dlist() {
  DlistAllocator a;
  CHECK(!a.reset(32));   // nothing after the reserved words
  CHECK(!a.reset(0));
  CHECK(!a.allocate(1));   // a failed reset leaves nothing to hand out
  CHECK(a.reset(4096));
  CHECK(a.words() == 4096 && a.free_words() == 4064);
  const Optional<uint32_t> first = a.allocate(11);
  CHECK(first && *first == 32);   // never below word 32
  const Optional<uint32_t> second = a.allocate(100);
  CHECK(second && *second == 43);
  CHECK(!a.allocate(0));
  CHECK(!a.allocate(5000));
  CHECK(a.release(*first));
  CHECK(!a.release(*first));   // double release
  CHECK(!a.release(7));        // never allocated
  CHECK(*a.allocate(11) == 32);   // reused (first fit)
  // Fill up: an exhausted SRAM refuses, then a release makes room again.
  const Optional<uint32_t> rest = a.allocate(a.free_words());
  CHECK(rest && a.free_words() == 0);
  CHECK(!a.allocate(1));
  CHECK(a.release(*rest));

  // GEN6 head limit: a list that would end past word 4096 is refused and nothing is leaked.
  DlistAllocator g6;
  CHECK(g6.reset(8192));
  const Optional<uint32_t> big = g6.allocate(4000);
  CHECK(big && *big == 32);
  const uint32_t before = g6.free_words();
  CHECK(!g6.allocate_below(100, kGen6HeadLimit));
  CHECK(g6.free_words() == before && g6.allocation_count() == 1);
  CHECK(*g6.allocate_below(64, kGen6HeadLimit) == 4032);
  // Table full: more allocations than the allocator tracks.
  DlistAllocator many;
  CHECK(many.reset(4096));
  uint32_t got = 0;
  while (many.allocate(1)) ++got;
  CHECK(got >= 32 && got <= kDlistAllocations);
}

void lbm() {
  LbmAllocator a;
  ChipInfo bad = chip_info(Chip::Bcm2835);
  bad.lbm_units = 0;
  CHECK(!a.reset(bad));
  CHECK(!a.allocate(1));
  CHECK(a.reset(chip_info(Chip::Bcm2835)));
  const Optional<uint32_t> x = a.allocate(1);
  const Optional<uint32_t> y = a.allocate(33);
  CHECK(x && *x == 0 && y && *y == 32);   // 32-word alignment, sizes rounded up
  CHECK(a.free_units() == 48 * 1024 - 32 - 64);
  CHECK(!a.allocate(0) && !a.allocate(48 * 1024 + 1));
  CHECK(a.release(*x) && a.release(*y) && a.free_units() == 48 * 1024);
  CHECK(a.reset(chip_info(Chip::Bcm2711)));
  CHECK(*a.allocate(1) == 0 && *a.allocate(1) == 64);
  CHECK(a.reset(chip_info(Chip::Bcm2712C0)));
  CHECK(*a.allocate(1) == 0 && *a.allocate(1) == 1 && a.units() == 1024);
}

void upm() {
  UpmAllocator u;
  u.reset();
  CHECK(u.free_units() == kUpmUnits);
  CHECK(!u.allocate(0) && !u.allocate(100) && !u.allocate((kUpmUnits + 1) * 256));
  const Optional<uint32_t> a = u.allocate(512);
  CHECK(a && *a == 0 && *u.allocate(256) == 2);
  CHECK(u.release(*a) && !u.release(*a));
  for (uint32_t h = 1; h <= kUpmHandles; ++h) CHECK(*u.take_handle() == h);
  CHECK(!u.take_handle());
  CHECK(u.handles_in_use() == 32);
  CHECK(u.give_handle(7) && !u.give_handle(7) && !u.give_handle(0) && !u.give_handle(33));
  CHECK(*u.take_handle() == 7);
  u.reset();
  CHECK(u.handles_in_use() == 0 && *u.take_handle() == 1);
}

void sizes() {
  // GEN4/GEN5, section 9: an RGB plane 1920 wide scaled vertically with TPZ, horizontal none.
  LbmPlane rgb;
  rgb.src_w[0] = 1920;
  rgb.crtc_w = 1920;
  CHECK(lbm_size_gen45(Generation::Gen4, rgb) == 0);   // no vertical scaling
  rgb.v[0] = Filter::Tpz;
  CHECK(lbm_size_gen45(Generation::Gen4, rgb) == 1920 * 8 / 2);         // 15360 bytes, already a multiple of 64
  CHECK(lbm_size_gen45(Generation::Gen5, rgb) == 1920 * 8 / 4);
  rgb.v[0] = Filter::Ppf;
  CHECK(lbm_size_gen45(Generation::Gen4, rgb) == 1920 * 16 / 2);
  // Horizontal TPZ: the scaled width counts.
  rgb.h[0] = Filter::Tpz;
  rgb.crtc_w = 1001;
  CHECK(lbm_size_gen45(Generation::Gen5, rgb) == (1001 * 16 + 127) / 128 * 128 / 4);
  CHECK(lbm_size_gen45(Generation::Gen4, rgb) == (1001 * 16 + 63) / 64 * 64 / 2);
  // YUV, vertical TPZ: still 16 bytes per pixel.
  LbmPlane yuv;
  yuv.yuv = true;
  yuv.hsub = 2;
  yuv.src_w[0] = 1280;
  yuv.src_w[1] = 1280;   // luma pixels: the formula divides by hsub
  yuv.crtc_w = 1920;
  yuv.v[0] = Filter::Tpz;
  yuv.v[1] = Filter::Ppf;
  CHECK(lbm_size_gen45(Generation::Gen4, yuv) == 1280 * 16 / 2);

  // GEN6 mainline: luma min(1280, 1920) = 1280, words 2 (TPZ), 1 component: ceil(1280*2/128) = 20; chroma (subsampled) 1280 / 2 = 640, words 4, 2
  // components, 128 / 2 = 64 per line: ceil(640*4*2/64) = 80. Max 80.
  CHECK(lbm_size_gen6(yuv, LbmRule::Mainline) == 80);
  // Downstream: chroma width ceil(1280/2) = 640, the same; luma with horizontal PPF is min(span, crtc) = 1280 -> 20. Max 80.
  CHECK(lbm_size_gen6(yuv, LbmRule::Downstream) == 80);
  // A luma-only vertical scale: 20.
  yuv.v[1] = Filter::None;
  CHECK(lbm_size_gen6(yuv, LbmRule::Mainline) == 20);
  // Downstream with luma horizontal TPZ: width = crtc_w 1920 -> ceil(1920*2/128) = 30; mainline keeps min(src, crtc) = 1280 -> 20.
  yuv.h[0] = Filter::Tpz;
  CHECK(lbm_size_gen6(yuv, LbmRule::Downstream) == 30);
  CHECK(lbm_size_gen6(yuv, LbmRule::Mainline) == 20);

  // RGB on GEN6: XRGB (no alpha) PPF, 1000 wide: mainline 3 components -> ceil(1000*4*3/128) = 94 (1000 rounded to 4 is 1000).
  LbmPlane x;
  x.src_w[0] = 1000;
  x.crtc_w = 2000;
  x.v[0] = Filter::Ppf;
  CHECK(lbm_size_gen6(x, LbmRule::Mainline) == 94);
  CHECK(lbm_size_gen6(x, LbmRule::Downstream) == 94);
  // ARGB with an opaque plane: both 4 components -> 125.
  x.format_has_alpha = true;
  CHECK(lbm_size_gen6(x, LbmRule::Mainline) == 125);
  CHECK(lbm_size_gen6(x, LbmRule::Downstream) == 125);
  // ARGB with plane alpha: mainline 3, downstream 3.
  x.plane_alpha_opaque = false;
  CHECK(lbm_size_gen6(x, LbmRule::Mainline) == 94);
  CHECK(lbm_size_gen6(x, LbmRule::Downstream) == 94);
  // Vertical TPZ RGB: downstream always 4 components, 2 words: ceil(1000*2*4/128) = 63; mainline 3 components: ceil(6000/128) = 47.
  x.v[0] = Filter::Tpz;
  CHECK(lbm_size_gen6(x, LbmRule::Downstream) == 63);
  CHECK(lbm_size_gen6(x, LbmRule::Mainline) == 47);
  x.v[0] = Filter::None;
  CHECK(lbm_size_gen6(x, LbmRule::Mainline) == 0);
  // YUV444 downstream doubles the width.
  LbmPlane y444;
  y444.yuv = true;
  y444.yuv444 = true;
  y444.hsub = 1;
  y444.src_w[0] = y444.src_w[1] = 100;
  y444.crtc_w = 400;
  y444.v[0] = y444.v[1] = Filter::Ppf;
  // Mainline: luma ceil(100*4/128) = 4, chroma (hsub 1) ceil(100*4*2/128) = 7. Downstream doubles: luma ceil(200*4/128) = 7, chroma ceil(1600/128) = 13.
  CHECK(lbm_size_gen6(y444, LbmRule::Mainline) == 7);
  CHECK(lbm_size_gen6(y444, LbmRule::Downstream) == 13);
  // Odd widths: mainline floors width / hsub, downstream rounds up (then both round to 4).
  LbmPlane odd;
  odd.yuv = true;
  odd.hsub = 2;
  odd.src_w[0] = odd.src_w[1] = 9;
  odd.crtc_w = 9;
  odd.v[1] = Filter::Ppf;
  CHECK(lbm_size_gen6(odd, LbmRule::Mainline) == 1);     // 9/2 = 4 -> 4: 4*4*2/64 = 0.5 -> 1
  CHECK(lbm_size_gen6(odd, LbmRule::Downstream) == 1);   // ceil(4.5) = 5 -> 8: 64/64 = 1

  // UPM (section 9): stride 7680 (1920 XRGB): words (7680 + 62) / 32 = 241, region 7712, two lines 15424 -> 15616 (61 units).
  CHECK(*upm_size(7680, 0) == 15616);
  CHECK(*upm_size(7680, 1) == 30976);   // four lines: 30848 -> 30976
  CHECK(*upm_size(0, 0) == 256);        // (0 + 62) / 32 = 1 word: 64 bytes -> one unit
  CHECK(!upm_size(7680, 4));            // no such encoding
  CHECK(!upm_size(70000, 3));           // 16 lines of 70 KB do not fit in 256 KiB
  CHECK(!upm_size(0xffffffff, 0));
}

}  // namespace

int main() {
  dlist();
  lbm();
  upm();
  sizes();
  if (g_failed) {
    printf("Vc4DisplayMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayMemoryTest: all passed\n");
  return 0;
}
