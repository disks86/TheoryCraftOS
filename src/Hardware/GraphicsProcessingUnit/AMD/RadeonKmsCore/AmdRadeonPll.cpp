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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPll.hpp"

namespace hardware::amd_radeon {
namespace {

uint64_t gcd(uint64_t a, uint64_t b) {
  while (b != 0) {
    const uint64_t t = a % b;
    a = b;
    b = t;
  }
  return a;
}

uint64_t div_round_up(uint64_t n, uint64_t d) { return (n + d - 1) / d; }
uint64_t div_round_closest(uint64_t n, uint64_t d) { return (n + d / 2) / d; }
uint64_t clamp(uint64_t v, uint64_t lo, uint64_t hi) { return v < lo ? lo : (v > hi ? hi : v); }
uint64_t absolute_difference(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

// Step 4 of the AVIVO search: the ratio in lowest terms, then scaled up to the two minimums. False for a zero term.
bool reduce_ratio(uint64_t* nom, uint64_t* den, uint64_t nom_min, uint64_t den_min) {
  if (*nom == 0 || *den == 0) [[unlikely]] return false;
  const uint64_t divisor = gcd(*nom, *den);
  *nom /= divisor;
  *den /= divisor;
  if (*nom < nom_min) {
    const uint64_t factor = div_round_up(nom_min, *nom);
    *nom *= factor;
    *den *= factor;
  }
  if (*den < den_min) {
    const uint64_t factor = div_round_up(den_min, *den);
    *nom *= factor;
    *den *= factor;
  }
  return true;
}

// Step 5: the reference and feedback dividers for one post divider.
void fb_ref_div(uint64_t nom, uint64_t den, uint64_t post_div, uint64_t fb_div_max, uint64_t ref_div_max, uint64_t* fb_div, uint64_t* ref_div) {
  const uint64_t rmax = clamp(100 / post_div, 1, ref_div_max);
  *ref_div = clamp(den / post_div, 1, rmax);
  *fb_div = div_round_closest(nom * *ref_div * post_div, den);
  if (*fb_div > fb_div_max) {
    *ref_div = *ref_div * fb_div_max / *fb_div;
    *fb_div = fb_div_max;
  }
}

// The legacy search's rounding division (the reference driver rounds to nearest here; see the status file).
uint64_t div_nearest(uint64_t n, uint64_t d) { return (n + d / 2) / d; }

}  // namespace

void apply_divider_ranges(PllKind kind, PllLimits* l) {
  l->min_frac_feedback_div = 0;
  l->max_frac_feedback_div = 0;
  switch (kind) {
    case PllKind::P1Legacy:
      l->min_post_div = 1, l->max_post_div = 16, l->min_ref_div = 2, l->max_ref_div = 0x3ff, l->min_feedback_div = 4, l->max_feedback_div = 0x7ff;
      break;
    case PllKind::P2Legacy:
      l->min_post_div = 1, l->max_post_div = 12, l->min_ref_div = 2, l->max_ref_div = 0x3ff, l->min_feedback_div = 4, l->max_feedback_div = 0x7ff;
      break;
    case PllKind::Avivo:
      l->min_post_div = 2, l->max_post_div = 0x7f, l->min_ref_div = 2, l->max_ref_div = 0x3ff, l->min_feedback_div = 4, l->max_feedback_div = 0x7ff;
      l->max_frac_feedback_div = 9;
      break;
    case PllKind::Dcpll:
      l->min_post_div = 2, l->max_post_div = 0x7f, l->min_ref_div = 2, l->max_ref_div = 0x3ff, l->min_feedback_div = 4, l->max_feedback_div = 0xfff;
      l->max_frac_feedback_div = 9;
      break;
    case PllKind::EngineMemory:
      l->min_post_div = 1, l->max_post_div = 1, l->min_ref_div = 2, l->max_ref_div = 0xff, l->min_feedback_div = 4, l->max_feedback_div = 0xff;
      break;
  }
}

void apply_fallback_limits(const AmdRadeonChip& chip, uint32_t ref_div_register, PllLimits* l) {
  l->reference_freq = chip.igp() ? 1432 : 2700;
  l->reference_div = ref_div_register < 2 ? 12 : ref_div_register;
  if (chip.at_least(Family::R420)) {
    l->pll_out_min = 20000, l->pll_out_max = 50000, l->pll_in_min = 100, l->pll_in_max = 1350;
  } else {
    l->pll_out_min = 12500, l->pll_out_max = 35000, l->pll_in_min = 40, l->pll_in_max = 500;
  }
}

bool compute_pll_avivo(const PllLimits& pll, uint32_t freq_khz, PllResult* result) {
  const bool frac = (pll.flags & pll_flag::kUseFracFbDiv) != 0;
  const bool prefer_min_m = (pll.flags & pll_flag::kPreferMinmOverMaxp) != 0;
  // Step 1.
  const uint64_t target = frac ? freq_khz : freq_khz / 10;
  uint64_t fb_div_min = pll.min_feedback_div, fb_div_max = pll.max_feedback_div;
  uint64_t vco_min = (pll.flags & pll_flag::kIsLcd) ? pll.lcd_pll_out_min : pll.pll_out_min;
  uint64_t vco_max = (pll.flags & pll_flag::kIsLcd) ? pll.lcd_pll_out_max : pll.pll_out_max;
  if (frac) {
    fb_div_min *= 10, fb_div_max *= 10, vco_min *= 10, vco_max *= 10;
  }
  if (target == 0 || pll.reference_freq == 0) [[unlikely]] return false;
  // Step 2.
  const uint64_t ref_div_min = (pll.flags & pll_flag::kUseRefDiv) ? pll.reference_div : pll.min_ref_div;
  uint64_t ref_div_max = pll.max_ref_div;
  if (frac && (pll.flags & pll_flag::kUseRefDiv)) ref_div_max = pll.reference_div;
  else if (prefer_min_m) ref_div_max = pll.max_ref_div < 7 ? pll.max_ref_div : 7;
  // Step 3.
  uint64_t post_div_min = 0, post_div_max = 0;
  if (pll.flags & pll_flag::kUsePostDiv) {
    post_div_min = post_div_max = pll.post_div;
  } else {
    post_div_min = vco_min / target;
    if (target * post_div_min < vco_min) ++post_div_min;
    if (post_div_min < pll.min_post_div) post_div_min = pll.min_post_div;
    post_div_max = vco_max / target;
    if (target * post_div_max > vco_max) --post_div_max;
    if (post_div_max > pll.max_post_div) post_div_max = pll.max_post_div;
  }
  if (post_div_min == 0 || post_div_min > post_div_max || ref_div_max == 0 || fb_div_max == 0) [[unlikely]] return false;
  // Step 4.
  uint64_t nom = target, den = pll.reference_freq;
  if (!reduce_ratio(&nom, &den, fb_div_min, post_div_min)) [[unlikely]] return false;
  // Step 5.
  uint64_t post_div_best = prefer_min_m ? post_div_min : post_div_max;
  uint64_t diff_best = UINT64_MAX;
  for (uint64_t post_div = post_div_min; post_div <= post_div_max; ++post_div) {
    uint64_t fb_div = 0, ref_div = 0;
    fb_ref_div(nom, den, post_div, fb_div_max, ref_div_max, &fb_div, &ref_div);
    if (ref_div == 0) continue;   // (only with a feedback maximum far below the ratio: no divider pair for this post divider)
    const uint64_t diff = absolute_difference(target, uint64_t{pll.reference_freq} * fb_div / (ref_div * post_div));
    if (diff < diff_best || (diff == diff_best && !prefer_min_m)) {
      post_div_best = post_div;
      diff_best = diff;
    }
  }
  // Step 6.
  uint64_t fb_div = 0, ref_div = 0;
  fb_ref_div(nom, den, post_div_best, fb_div_max, ref_div_max, &fb_div, &ref_div);
  if (!reduce_ratio(&fb_div, &ref_div, fb_div_min, ref_div_min)) [[unlikely]] return false;
  // Step 7.
  if (frac && (fb_div % 10) != 0) {
    const uint64_t jitter_min = (9 - fb_div % 10) * 20 + 50;
    const uint64_t minimum = fb_div_min > jitter_min ? fb_div_min : jitter_min;
    if (fb_div < minimum) {
      const uint64_t factor = div_round_up(minimum, fb_div);
      fb_div *= factor;
      ref_div *= factor;
    }
  }
  PllResult out;
  out.fb_div = static_cast<uint32_t>(frac ? fb_div / 10 : fb_div);
  out.frac_fb_div = static_cast<uint32_t>(frac ? fb_div % 10 : 0);
  out.ref_div = static_cast<uint32_t>(ref_div);
  out.post_div = static_cast<uint32_t>(post_div_best);
  // Step 8.
  out.dot_clock = static_cast<uint32_t>((uint64_t{pll.reference_freq} * out.fb_div * 10 + uint64_t{pll.reference_freq} * out.frac_fb_div) /
                                        (ref_div * post_div_best * 10));
  *result = out;
  return true;
}

bool compute_pll_legacy(const PllLimits& pll, uint32_t freq_khz, PllResult* result) {
  const uint64_t freq = uint64_t{freq_khz} * 1000;   // Hz
  if (freq == 0 || pll.reference_freq == 0) [[unlikely]] return false;
  // Step 1.
  uint64_t pll_out_min = (pll.flags & pll_flag::kIsLcd) ? pll.lcd_pll_out_min : pll.pll_out_min;
  const uint64_t pll_out_max = (pll.flags & pll_flag::kIsLcd) ? pll.lcd_pll_out_max : pll.pll_out_max;
  if (pll_out_min > 64800) pll_out_min = 64800;
  // Step 2.
  uint64_t min_ref_div = pll.min_ref_div, max_ref_div = pll.max_ref_div;
  if (pll.flags & pll_flag::kUseRefDiv) {
    min_ref_div = max_ref_div = pll.reference_div;
  } else {
    while (min_ref_div + 1 < max_ref_div) {
      const uint64_t mid = (min_ref_div + max_ref_div) / 2;
      const uint64_t pll_in = pll.reference_freq / mid;
      if (pll_in < pll.pll_in_min) max_ref_div = mid;
      else if (pll_in > pll.pll_in_max) min_ref_div = mid;
      else break;
    }
  }
  if (min_ref_div == 0) min_ref_div = 1;   // (a zero divider cannot be tried)
  // Step 3.
  uint64_t min_post_div = pll.min_post_div, max_post_div = pll.max_post_div;
  if (pll.flags & pll_flag::kUsePostDiv) min_post_div = max_post_div = pll.post_div;
  if (min_post_div == 0) min_post_div = 1;
  uint64_t min_frac = 0, max_frac = 0;
  if (pll.flags & pll_flag::kUseFracFbDiv) {
    min_frac = pll.min_frac_feedback_div;
    max_frac = pll.max_frac_feedback_div;
  }
  // Steps 4 and 5.
  const uint64_t best_vco = pll.best_vco;
  bool taken = false;
  uint64_t best_post_div = 1, best_ref_div = 1, best_fb_div = 1, best_frac = 0, best_freq = 0;
  uint64_t best_error = 0xffffffffull, best_vco_diff = 1;
  for (uint64_t post_div = max_post_div; post_div >= min_post_div; --post_div) {
    if ((pll.flags & pll_flag::kNoOddPostDiv) && (post_div & 1)) continue;
    if ((pll.flags & pll_flag::kLegacy) &&
        (post_div == 5 || post_div == 7 || post_div == 9 || post_div == 10 || post_div == 11 || post_div == 13 || post_div == 14 || post_div == 15)) {
      continue;
    }
    for (uint64_t ref_div = min_ref_div; ref_div <= max_ref_div; ++ref_div) {
      const uint64_t pll_in = pll.reference_freq / ref_div;
      if (pll_in < pll.pll_in_min || pll_in > pll.pll_in_max) continue;
      uint64_t min_fb = pll.min_feedback_div, max_fb = uint64_t{pll.max_feedback_div} + 1;
      uint64_t current = 0;
      while (min_fb < max_fb) {
        const uint64_t fb_div = (min_fb + max_fb) / 2;
        const uint64_t vco = div_nearest(uint64_t{pll.reference_freq} * fb_div, ref_div);
        if (vco < pll_out_min) {
          min_fb = fb_div + 1;
          continue;
        }
        if (vco > pll_out_max) {
          max_fb = fb_div;
          continue;
        }
        uint64_t lo_frac = min_frac, hi_frac = max_frac + 1;
        while (lo_frac < hi_frac) {
          const uint64_t frac = (lo_frac + hi_frac) / 2;
          current = div_nearest(uint64_t{pll.reference_freq} * 10000 * fb_div + uint64_t{pll.reference_freq} * 1000 * frac, ref_div * post_div);
          const uint64_t error = (pll.flags & pll_flag::kPreferClosestLower) ? (current > freq ? 0xffffffffull : freq - current)
                                                                             : absolute_difference(current, freq);
          const uint64_t vco_diff = absolute_difference(vco, best_vco);
          const bool better = best_vco == 0 ? error < best_error
                                            : ((best_error > 100 && error < best_error - 100) ||
                                               (absolute_difference(error, best_error) < 100 && vco_diff < best_vco_diff));
          bool take = better;
          if (!take && current == freq) {
            const uint32_t f = pll.flags;
            take = !taken || ((f & pll_flag::kPreferLowRefDiv) && ref_div < best_ref_div) || ((f & pll_flag::kPreferHighRefDiv) && ref_div > best_ref_div) ||
                   ((f & pll_flag::kPreferLowFbDiv) && fb_div < best_fb_div) || ((f & pll_flag::kPreferHighFbDiv) && fb_div > best_fb_div) ||
                   ((f & pll_flag::kPreferLowPostDiv) && post_div < best_post_div) || ((f & pll_flag::kPreferHighPostDiv) && post_div > best_post_div);
          }
          if (take) {
            taken = true;
            best_post_div = post_div, best_ref_div = ref_div, best_fb_div = fb_div, best_frac = frac;
            best_freq = current, best_error = error, best_vco_diff = vco_diff;
          }
          if (current < freq) lo_frac = frac + 1;
          else hi_frac = frac;
        }
        if (current < freq) min_fb = fb_div + 1;
        else max_fb = fb_div;
      }
    }
    if (post_div == 0) break;   // (unsigned loop guard)
  }
  if (!taken) [[unlikely]] return false;
  // Step 6.
  PllResult out;
  out.dot_clock = static_cast<uint32_t>(best_freq / 10000);
  out.fb_div = static_cast<uint32_t>(best_fb_div);
  out.frac_fb_div = static_cast<uint32_t>(best_frac);
  out.ref_div = static_cast<uint32_t>(best_ref_div);
  out.post_div = static_cast<uint32_t>(best_post_div);
  *result = out;
  return true;
}

bool legacy_post_div_code(uint32_t divider, uint32_t* code) {
  // Indexed by divider 0 to 16; 0xff where the legacy PLL has no such divider.
  static constexpr uint8_t kCodes[17] = {0xff, 0, 1, 4, 2, 0xff, 6, 0xff, 3, 0xff, 0xff, 0xff, 7, 0xff, 0xff, 0xff, 5};
  if (divider >= 17 || kCodes[divider] == 0xff) [[unlikely]] return false;
  *code = kCodes[divider];
  return true;
}

}  // namespace hardware::amd_radeon
