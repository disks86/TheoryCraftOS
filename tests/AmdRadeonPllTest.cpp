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

// Radeon pixel PLL searches (RadeonKmsCore/AmdRadeonPll) against docs/Hardware/AMD/RadeonKmsCore.md 12.2. The exact cases were worked
// out with a separate transcription of the document's steps; the sweeps check, for every mode clock from 25 to 400 MHz, that the
// dividers lie in their ranges, the clock formula of the document reproduces the reported clock, and the error stays small.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPll.hpp"

using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

PllLimits avivo(uint32_t reference, uint32_t vco_min, uint32_t vco_max, uint32_t flags) {
  PllLimits l;
  apply_divider_ranges(PllKind::Avivo, &l);
  l.reference_freq = reference;
  l.pll_out_min = vco_min;
  l.pll_out_max = vco_max;
  l.lcd_pll_out_min = vco_min;
  l.lcd_pll_out_max = vco_max;
  l.flags = flags;
  return l;
}

bool same(const PllResult& r, uint32_t clock, uint32_t fb, uint32_t frac, uint32_t ref, uint32_t post) {
  const bool ok = r.dot_clock == clock && r.fb_div == fb && r.frac_fb_div == frac && r.ref_div == ref && r.post_div == post;
  if (!ok) printf("  got clock %u fb %u.%u ref %u post %u\n", r.dot_clock, r.fb_div, r.frac_fb_div, r.ref_div, r.post_div);
  return ok;
}

void ranges() {
  PllLimits l;
  apply_divider_ranges(PllKind::P1Legacy, &l);
  CHECK(l.min_post_div == 1 && l.max_post_div == 16 && l.min_ref_div == 2 && l.max_ref_div == 0x3ff && l.min_feedback_div == 4 && l.max_feedback_div == 0x7ff &&
        l.max_frac_feedback_div == 0);
  apply_divider_ranges(PllKind::P2Legacy, &l);
  CHECK(l.max_post_div == 12);
  apply_divider_ranges(PllKind::Avivo, &l);
  CHECK(l.min_post_div == 2 && l.max_post_div == 0x7f && l.max_frac_feedback_div == 9);
  apply_divider_ranges(PllKind::Dcpll, &l);
  CHECK(l.max_feedback_div == 0xfff);
  apply_divider_ranges(PllKind::EngineMemory, &l);
  CHECK(l.min_post_div == 1 && l.max_post_div == 1 && l.max_ref_div == 0xff && l.max_feedback_div == 0xff);

  apply_fallback_limits(AmdRadeonChip(Family::R420, flag::kPcie, 0), 1, &l);
  CHECK(l.reference_freq == 2700 && l.reference_div == 12 && l.pll_out_min == 20000 && l.pll_out_max == 50000 && l.pll_in_min == 100 && l.pll_in_max == 1350);
  apply_fallback_limits(AmdRadeonChip(Family::RS300, flag::kIgp, 0), 6, &l);
  CHECK(l.reference_freq == 1432 && l.reference_div == 6 && l.pll_out_min == 12500 && l.pll_out_max == 35000 && l.pll_in_min == 40 && l.pll_in_max == 500);

  uint32_t code = 99;
  const uint32_t dividers[] = {1, 2, 4, 8, 3, 16, 6, 12};
  for (uint32_t i = 0; i < 8; ++i) CHECK(legacy_post_div_code(dividers[i], &code) && code == i);
  for (uint32_t d : {0u, 5u, 7u, 9u, 10u, 11u, 13u, 14u, 15u, 17u, 1000u}) CHECK(!legacy_post_div_code(d, &code));
}

void avivo_exact() {
  PllResult r;
  CHECK(compute_pll_avivo(avivo(2700, 40000, 110000, 0), 148500, &r) && same(r, 14850, 66, 0, 2, 6));
  CHECK(compute_pll_avivo(avivo(2700, 40000, 110000, pll_flag::kUseFracFbDiv), 148500, &r) && same(r, 14850, 77, 0, 2, 7));
  CHECK(compute_pll_avivo(avivo(2700, 40000, 110000, pll_flag::kUseFracFbDiv), 25175, &r) && same(r, 2517, 69, 0, 2, 37));
  CHECK(compute_pll_avivo(avivo(2700, 40000, 110000, pll_flag::kPreferMinmOverMaxp), 25175, &r) && same(r, 2517, 69, 0, 2, 37));
  PllLimits fixed_ref = avivo(10000, 60000, 120000, pll_flag::kUseFracFbDiv | pll_flag::kUseRefDiv);
  fixed_ref.reference_div = 4;
  CHECK(compute_pll_avivo(fixed_ref, 65000, &r) && same(r, 6500, 46, 8, 4, 18));
  // A given post divider.
  PllLimits fixed_post = avivo(2700, 40000, 110000, pll_flag::kUsePostDiv);
  fixed_post.post_div = 10;
  CHECK(compute_pll_avivo(fixed_post, 148500, &r) && r.post_div == 10);
  // The LCD VCO range is used with "is LCD".
  PllLimits lcd = avivo(2700, 40000, 110000, pll_flag::kIsLcd);
  lcd.lcd_pll_out_min = 70000;
  lcd.lcd_pll_out_max = 75000;
  CHECK(compute_pll_avivo(lcd, 148500, &r) && r.post_div == 5);   // 14850 * 5 = 74250, the only post divider inside
  // Refused: zero target or reference, an empty post divider range.
  CHECK(!compute_pll_avivo(avivo(2700, 40000, 110000, 0), 0, &r) && !compute_pll_avivo(avivo(0, 40000, 110000, 0), 148500, &r));
  CHECK(!compute_pll_avivo(avivo(2700, 40000, 41000, 0), 400000, &r));
  PllLimits zero_post = avivo(2700, 40000, 110000, pll_flag::kUsePostDiv);
  CHECK(!compute_pll_avivo(zero_post, 148500, &r));
}

void avivo_sweep() {
  for (uint32_t flags : {0u, pll_flag::kUseFracFbDiv, pll_flag::kPreferMinmOverMaxp}) {
    const PllLimits l = avivo(2700, 40000, 110000, flags);
    for (uint32_t khz = 25000; khz <= 400000; khz += 997) {
      PllResult r;
      if (!compute_pll_avivo(l, khz, &r)) {
        CHECK(!"no dividers");
        continue;
      }
      CHECK(r.post_div >= 2 && r.post_div <= 0x7f && r.ref_div >= 1 && r.fb_div >= 4 && r.frac_fb_div <= 9);
      CHECK(r.dot_clock == (2700ull * r.fb_div * 10 + 2700ull * r.frac_fb_div) / (uint64_t{r.ref_div} * r.post_div * 10));
      const uint64_t want = khz / 10;
      const uint64_t error = r.dot_clock > want ? r.dot_clock - want : want - r.dot_clock;
      CHECK(error * 100 <= want + 100);   // within 1 % (221.409 MHz without fractions lands 0.6 % off, as the steps of the document give)
    }
  }
}

PllLimits legacy(uint32_t reference, uint32_t post_max, uint32_t in_min, uint32_t in_max, uint32_t out_min, uint32_t out_max) {
  PllLimits l;
  apply_divider_ranges(post_max == 16 ? PllKind::P1Legacy : PllKind::P2Legacy, &l);
  l.reference_freq = reference;
  l.pll_in_min = in_min, l.pll_in_max = in_max, l.pll_out_min = out_min, l.pll_out_max = out_max;
  l.flags = pll_flag::kLegacy;
  return l;
}

void legacy_exact() {
  PllResult r;
  CHECK(compute_pll_legacy(legacy(2700, 16, 40, 500, 12500, 35000), 65000, &r) && same(r, 6500, 260, 0, 27, 4));
  CHECK(compute_pll_legacy(legacy(1432, 12, 100, 1350, 20000, 50000), 108000, &r) && same(r, 10799, 181, 0, 6, 4));
  // A fixed reference and post divider.
  PllLimits fixed = legacy(2700, 16, 40, 500, 12500, 35000);
  fixed.flags |= pll_flag::kUseRefDiv | pll_flag::kUsePostDiv;
  fixed.reference_div = 12;
  fixed.post_div = 2;
  CHECK(compute_pll_legacy(fixed, 108000, &r) && r.ref_div == 12 && r.post_div == 2 && r.fb_div == 96 && r.dot_clock == 10800);
  // Nothing fits: input range never met.
  CHECK(!compute_pll_legacy(legacy(2700, 16, 5000, 6000, 12500, 35000), 65000, &r));
  CHECK(!compute_pll_legacy(legacy(2700, 16, 40, 500, 12500, 35000), 0, &r));
  // "Prefer closest lower" never goes above the target.
  PllLimits lower = legacy(2700, 16, 40, 500, 12500, 35000);
  lower.flags |= pll_flag::kPreferClosestLower;
  for (uint32_t khz = 25000; khz <= 200000; khz += 1231) {
    CHECK(compute_pll_legacy(lower, khz, &r));
    CHECK(r.dot_clock * 10 <= khz);
  }
}

void legacy_sweep() {
  const PllLimits l = legacy(2700, 16, 40, 500, 12500, 35000);
  for (uint32_t khz = 25000; khz <= 350000; khz += 1009) {
    PllResult r;
    if (!compute_pll_legacy(l, khz, &r)) {
      CHECK(!"no dividers");
      continue;
    }
    uint32_t code = 0;
    CHECK(legacy_post_div_code(r.post_div, &code));   // only dividers the legacy PLL has
    CHECK(r.ref_div >= 2 && r.ref_div <= 0x3ff && r.fb_div >= 4 && r.fb_div <= 0x7ff);
    const uint64_t vco = (2700ull * r.fb_div + r.ref_div / 2) / r.ref_div;
    CHECK(vco >= 12500 && vco <= 35000);
    const uint64_t hz = (2700ull * 10000 * r.fb_div + uint64_t{r.ref_div} * r.post_div / 2) / (uint64_t{r.ref_div} * r.post_div);
    CHECK(r.dot_clock == hz / 10000);
    const uint64_t want = uint64_t{khz} * 1000;
    const uint64_t error = hz > want ? hz - want : want - hz;
    CHECK(error * 200 <= want);
  }
}

}  // namespace

int main() {
  ranges();
  avivo_exact();
  avivo_sweep();
  legacy_exact();
  legacy_sweep();
  if (g_failed) {
    printf("AmdRadeonPllTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonPllTest: all passed\n");
  return 0;
}
