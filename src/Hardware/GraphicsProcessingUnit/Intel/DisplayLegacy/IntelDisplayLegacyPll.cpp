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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTables.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t div_round(uint64_t value, uint64_t divisor) {
  return static_cast<uint32_t>((value + divisor / 2) / divisor);
}
constexpr uint32_t abs_diff(uint32_t a, uint32_t b) {
  return a > b ? a - b : b - a;
}
constexpr bool in(const PllRange& range, uint32_t value) {
  return value - range.min <= range.max - range.min;   // unsigned: one compare (range.min <= value <= range.max)
}

// Section 12.5 limit tables, in the order of PllTable.
constexpr PllLimits kLimits[] = {
    // dot                vco                   n        m          m1        m2       p          p1       dot limit  p2 slow/fast
    {{25000, 350000}, {908000, 1512000}, {2, 16}, {96, 140}, {18, 26}, {6, 16}, {4, 128}, {2, 33}, 165000, 4, 2},     // I8xxDac
    {{25000, 350000}, {908000, 1512000}, {2, 16}, {96, 140}, {18, 26}, {6, 16}, {4, 128}, {2, 33}, 165000, 4, 4},     // I8xxDvo
    {{25000, 350000}, {908000, 1512000}, {2, 16}, {96, 140}, {18, 26}, {6, 16}, {4, 128}, {1, 6}, 165000, 14, 7},     // I8xxLvds
    {{20000, 400000}, {1400000, 2800000}, {1, 6}, {70, 120}, {8, 18}, {3, 7}, {5, 80}, {1, 8}, 200000, 10, 5},        // I9xxSdvo
    {{20000, 400000}, {1400000, 2800000}, {1, 6}, {70, 120}, {8, 18}, {3, 7}, {7, 98}, {1, 8}, 112000, 14, 7},        // I9xxLvds
    {{25000, 270000}, {1750000, 3500000}, {1, 4}, {104, 138}, {17, 23}, {5, 11}, {10, 30}, {1, 3}, 270000, 10, 10},   // G4xSdvo
    {{22000, 400000}, {1750000, 3500000}, {1, 4}, {104, 138}, {16, 23}, {5, 11}, {5, 80}, {1, 8}, 165000, 10, 5},     // G4xHdmi
    {{20000, 115000}, {1750000, 3500000}, {1, 3}, {104, 138}, {17, 23}, {5, 11}, {28, 112}, {2, 8}, 0, 14, 14},       // G4xLvdsSingle
    {{80000, 224000}, {1750000, 3500000}, {1, 3}, {104, 138}, {17, 23}, {5, 11}, {14, 42}, {2, 6}, 0, 7, 7},          // G4xLvdsDual
    {{20000, 400000}, {1700000, 3500000}, {3, 6}, {2, 256}, {0, 0}, {0, 254}, {5, 80}, {1, 8}, 200000, 10, 5},        // PineviewSdvo
    {{20000, 400000}, {1700000, 3500000}, {3, 6}, {2, 256}, {0, 0}, {0, 254}, {7, 112}, {1, 8}, 112000, 14, 14},      // PineviewLvds
    {{25000, 350000}, {1760000, 3510000}, {1, 5}, {79, 127}, {12, 22}, {5, 9}, {5, 80}, {1, 8}, 225000, 10, 5},       // IlkDac
    {{25000, 350000}, {1760000, 3510000}, {1, 3}, {79, 118}, {12, 22}, {5, 9}, {28, 112}, {2, 8}, 225000, 14, 14},    // IlkLvdsSingle
    {{25000, 350000}, {1760000, 3510000}, {1, 3}, {79, 127}, {12, 22}, {5, 9}, {14, 56}, {2, 8}, 225000, 7, 7},       // IlkLvdsDual
    {{25000, 350000}, {1760000, 3510000}, {1, 2}, {79, 126}, {12, 22}, {5, 9}, {28, 112}, {2, 8}, 225000, 14, 14},    // IlkLvdsSingle100
    {{25000, 350000}, {1760000, 3510000}, {1, 3}, {79, 126}, {12, 22}, {5, 9}, {14, 42}, {2, 6}, 225000, 7, 7},       // IlkLvdsDual100
    // Valleyview and Cherryview: m and p are not checked; p2 runs from p2_fast down to p2_slow.
    {{25000, 270000}, {4000000, 6000000}, {1, 7}, {0, 0xFFFFFFFF}, {2, 3}, {11, 156}, {0, 0xFFFFFFFF}, {2, 3}, 0, 2, 20},
    {{25000, 540000}, {4800000, 6480000}, {1, 1}, {0, 0xFFFFFFFF}, {2, 2}, {24u << 22, 175u << 22}, {0, 0xFFFFFFFF}, {2, 4}, 0, 1, 14},
};
static_assert(sizeof(kLimits) / sizeof(kLimits[0]) == static_cast<uint32_t>(PllTable::Cherryview) + 1);

// The next p2 of the Valleyview/Cherryview search: step 2 while above 10, then 1.
constexpr uint32_t next_p2_down(uint32_t p2) {
  return p2 - (p2 > 10 ? 2u : 1u);
}

Optional<PllDividers> search_i9xx(PllFormula formula, const PllLimits& limits, uint32_t target, uint32_t reference, uint32_t p2) {
  PllDividers best;
  uint32_t best_error = target;
  bool found = false;
  PllDividers clock;
  clock.p2 = p2;
  for (clock.m1 = limits.m1.min; clock.m1 <= limits.m1.max; ++clock.m1) {
    for (clock.m2 = limits.m2.min; clock.m2 <= limits.m2.max; ++clock.m2) {
      if (formula == PllFormula::I9xx && clock.m2 >= clock.m1) break;
      for (clock.n = limits.n.min; clock.n <= limits.n.max; ++clock.n) {
        for (clock.p1 = limits.p1.min; clock.p1 <= limits.p1.max; ++clock.p1) {
          if (!compute_pll(formula, reference, clock) || !pll_valid(formula, limits, clock)) continue;
          const uint32_t error = abs_diff(clock.dot, target);
          if (error < best_error) {
            best = clock;
            best_error = error;
            found = true;
          }
        }
      }
    }
  }
  if (!found) [[unlikely]] return {};
  return best;
}

Optional<PllDividers> search_g4x(const PllLimits& limits, uint32_t target, uint32_t reference, uint32_t p2) {
  PllDividers best;
  uint32_t allowed = (target >> 8) + (target >> 9);
  uint32_t max_n = limits.n.max;
  bool found = false;
  PllDividers clock;
  clock.p2 = p2;
  for (clock.n = limits.n.min; clock.n <= max_n; ++clock.n) {
    for (clock.m1 = limits.m1.max; clock.m1 >= limits.m1.min && clock.m1 != 0; --clock.m1) {
      for (clock.m2 = limits.m2.max; clock.m2 >= limits.m2.min && clock.m2 != 0; --clock.m2) {
        for (clock.p1 = limits.p1.max; clock.p1 >= limits.p1.min && clock.p1 != 0; --clock.p1) {
          if (!compute_pll(PllFormula::I9xx, reference, clock) || !pll_valid(PllFormula::I9xx, limits, clock)) continue;
          const uint32_t error = abs_diff(clock.dot, target);
          if (error < allowed) {
            best = clock;
            allowed = error;
            max_n = clock.n;   // smaller n is preferred from here on
            found = true;
          }
        }
      }
    }
  }
  if (!found) [[unlikely]] return {};
  return best;
}

// Valleyview (section 12.5). When a candidate is taken because it is within 100 ppm with a larger P, its error counts as 0 from then
// on, so that later candidates must again be within 100 ppm with a still larger P. The document leaves the stored error of that case
// open; this follows Linux display/intel_dpll.c (vlv_PLL_is_optimal).
Optional<PllDividers> search_vlv(const PllLimits& limits, uint32_t target, uint32_t reference) {
  PllDividers best;
  uint32_t best_ppm = 1000000;
  bool found = false;
  const uint32_t max_n = limits.n.max < reference / 19200 ? limits.n.max : reference / 19200;
  PllDividers clock;
  for (clock.n = limits.n.min; clock.n <= max_n; ++clock.n) {
    for (clock.p1 = limits.p1.max; clock.p1 >= limits.p1.min; --clock.p1) {
      for (clock.p2 = limits.p2_fast; clock.p2 >= limits.p2_slow; clock.p2 = next_p2_down(clock.p2)) {
        const uint32_t p = clock.p1 * clock.p2 * 5;
        for (clock.m1 = limits.m1.min; clock.m1 <= limits.m1.max; ++clock.m1) {
          clock.m2 = div_round(uint64_t{target} * p * clock.n, uint64_t{reference} * clock.m1);
          if (!compute_pll(PllFormula::Valleyview, reference, clock) || !pll_valid(PllFormula::Valleyview, limits, clock)) continue;
          uint32_t ppm = static_cast<uint32_t>(uint64_t{1000000} * abs_diff(target, clock.dot) / target);
          bool take = false;
          if (ppm < 100 && clock.p > best.p) {
            ppm = 0;
            take = true;
          } else {
            take = ppm + 10 < best_ppm;
          }
          if (take) {
            best = clock;
            best_ppm = ppm;
            found = true;
          }
        }
        if (clock.p2 == limits.p2_slow) break;
      }
      if (clock.p1 == limits.p1.min) break;
    }
  }
  if (!found) [[unlikely]] return {};
  return best;
}

Optional<PllDividers> search_chv(const PllLimits& limits, uint32_t target, uint32_t reference) {
  PllDividers best;
  bool found = false;
  PllDividers clock;
  clock.n = 1;
  clock.m1 = 2;
  for (clock.p1 = limits.p1.max; clock.p1 >= limits.p1.min; --clock.p1) {
    for (clock.p2 = limits.p2_fast; clock.p2 >= limits.p2_slow; clock.p2 = next_p2_down(clock.p2)) {
      const uint64_t p = uint64_t{clock.p1} * clock.p2 * 5;
      const uint64_t numerator = (uint64_t{target} * p * clock.n) << 22;
      const uint64_t denominator = uint64_t{reference} * clock.m1;
      const uint64_t m2 = (numerator + denominator / 2) / denominator;
      if (m2 <= 0xFFFFFFFFull) {
        clock.m2 = static_cast<uint32_t>(m2);
        if (compute_pll(PllFormula::Cherryview, reference, clock) && pll_valid(PllFormula::Cherryview, limits, clock) && clock.p > best.p) {
          best = clock;
          found = true;
        }
      }
      if (clock.p2 == limits.p2_slow) break;
    }
    if (clock.p1 == limits.p1.min) break;
  }
  if (!found) [[unlikely]] return {};
  return best;
}

uint32_t one_hot(uint32_t value) {
  return 1u << (value - 1);
}

// Position of the single set bit plus one (1 for bit 0); 0 if the value is not one-hot.
uint32_t from_one_hot(uint32_t value) {
  if (value == 0 || (value & (value - 1)) != 0) [[unlikely]] return 0;
  return static_cast<uint32_t>(__builtin_ctz(value)) + 1;
}

bool has_dpll_md(Platform platform) {
  return is_gen4(platform) || is_vlv_or_chv(platform);
}

}  // namespace

PllFormula pll_formula(Platform platform) {
  if (platform == Platform::Pineview) return PllFormula::Pineview;
  if (platform == Platform::Valleyview) return PllFormula::Valleyview;
  if (platform == Platform::Cherryview) return PllFormula::Cherryview;
  return PllFormula::I9xx;
}

bool compute_pll(PllFormula formula, uint32_t reference, PllDividers& d) {
  uint64_t divisor = 0;
  switch (formula) {
    case PllFormula::I9xx:
      d.m = 5 * (d.m1 + 2) + (d.m2 + 2);
      d.p = d.p1 * d.p2;
      divisor = uint64_t{d.n} + 2;
      break;
    case PllFormula::Pineview:
      d.m = d.m2 + 2;
      d.p = d.p1 * d.p2;
      divisor = d.n;
      break;
    case PllFormula::Valleyview:
      d.m = d.m1 * d.m2;
      d.p = d.p1 * d.p2 * 5;
      divisor = d.n;
      break;
    case PllFormula::Cherryview: {
      // m2 carries 22 fraction bits, so M is m1 * m2 (fixed point) and the VCO divides by n << 22.
      const uint64_t m = uint64_t{d.m1} * d.m2;
      d.m = static_cast<uint32_t>(m > 0xFFFFFFFFull ? 0xFFFFFFFFull : m);
      d.p = d.p1 * d.p2 * 5;
      if (d.n == 0 || d.p == 0) [[unlikely]] return false;
      const uint64_t vco = (uint64_t{reference} * m + (uint64_t{d.n} << 21)) / (uint64_t{d.n} << 22);
      d.vco = static_cast<uint32_t>(vco > 0xFFFFFFFFull ? 0xFFFFFFFFull : vco);
      d.dot = div_round(d.vco, d.p);
      return true;
    }
  }
  if (divisor == 0 || d.p == 0) [[unlikely]] return false;
  const uint64_t vco = (uint64_t{reference} * d.m + divisor / 2) / divisor;
  d.vco = static_cast<uint32_t>(vco > 0xFFFFFFFFull ? 0xFFFFFFFFull : vco);
  d.dot = div_round(d.vco, d.p);
  return true;
}

const PllLimits& pll_limits(PllTable table) {
  return kLimits[static_cast<uint32_t>(table)];
}

PllTable select_pll_table(Platform platform, PllOutput output, bool lvds_dual_link, bool lvds_ssc_100mhz) {
  const bool lvds = output == PllOutput::Lvds;
  if (is_gen2(platform)) {
    if (lvds) return PllTable::I8xxLvds;
    return output == PllOutput::Dvo ? PllTable::I8xxDvo : PllTable::I8xxDac;
  }
  if (platform == Platform::Pineview) return lvds ? PllTable::PineviewLvds : PllTable::PineviewSdvo;
  if (is_g4x(platform)) {
    if (lvds) return lvds_dual_link ? PllTable::G4xLvdsDual : PllTable::G4xLvdsSingle;
    if (output == PllOutput::Hdmi || output == PllOutput::Analog) return PllTable::G4xHdmi;
    if (output == PllOutput::Sdvo) return PllTable::G4xSdvo;
    return PllTable::I9xxSdvo;
  }
  if (platform == Platform::Ironlake || platform == Platform::SandyBridge || platform == Platform::IvyBridge) {
    if (!lvds) return PllTable::IlkDac;
    if (lvds_ssc_100mhz) return lvds_dual_link ? PllTable::IlkLvdsDual100 : PllTable::IlkLvdsSingle100;
    return lvds_dual_link ? PllTable::IlkLvdsDual : PllTable::IlkLvdsSingle;
  }
  if (platform == Platform::Valleyview) return PllTable::Valleyview;
  if (platform == Platform::Cherryview) return PllTable::Cherryview;
  return lvds ? PllTable::I9xxLvds : PllTable::I9xxSdvo;   // Gen3 and i965
}

uint32_t select_p2(const PllLimits& limits, uint32_t target, bool lvds, bool lvds_dual_link) {
  if (lvds) return lvds_dual_link ? limits.p2_fast : limits.p2_slow;
  return target < limits.dot_limit ? limits.p2_slow : limits.p2_fast;
}

bool pll_valid(PllFormula formula, const PllLimits& limits, const PllDividers& d) {
  const bool lp = formula == PllFormula::Valleyview || formula == PllFormula::Cherryview;
  bool ok = in(limits.n, d.n) & in(limits.p1, d.p1) & in(limits.m1, d.m1) & in(limits.m2, d.m2);
  if (formula == PllFormula::I9xx) ok = ok & (d.m1 > d.m2);
  if (!lp) ok = ok & in(limits.p, d.p) & in(limits.m, d.m);
  return ok & in(limits.vco, d.vco) & in(limits.dot, d.dot);
}

Optional<PllDividers> find_pll(Platform platform, PllTable table, uint32_t target, uint32_t reference, bool lvds, bool lvds_dual_link) {
  if (target == 0 || reference == 0) [[unlikely]] return {};
  const PllLimits& limits = pll_limits(table);
  const PllFormula formula = pll_formula(platform);
  if (formula == PllFormula::Valleyview) return search_vlv(limits, target, reference);
  if (formula == PllFormula::Cherryview) return search_chv(limits, target, reference);
  const uint32_t p2 = select_p2(limits, target, lvds, lvds_dual_link);
  if (is_g4x(platform) || platform == Platform::Ironlake || platform == Platform::SandyBridge || platform == Platform::IvyBridge)
    return search_g4x(limits, target, reference, p2);
  return search_i9xx(formula, limits, target, reference, p2);
}

Optional<PllDividers> dp_fixed_pll(Platform platform, uint32_t link_khz, uint32_t reference) {
  if (link_khz != 162000 && link_khz != 270000) [[unlikely]] return {};
  const bool low = link_khz == 162000;
  PllDividers d;
  if (is_g4x(platform)) {
    d = low ? PllDividers{2, 23, 8, 2, 10} : PllDividers{1, 14, 2, 1, 10};
  } else if (platform == Platform::Ironlake || platform == Platform::SandyBridge || platform == Platform::IvyBridge) {
    d = low ? PllDividers{1, 12, 9, 2, 10} : PllDividers{2, 14, 8, 1, 10};
  } else if (platform == Platform::Valleyview) {
    d = low ? PllDividers{5, 3, 81, 3, 2} : PllDividers{1, 2, 27, 2, 2};
  } else if (platform == Platform::Cherryview) {
    d = low ? PllDividers{1, 2, 0x819999A, 4, 2} : PllDividers{1, 2, 0x6C00000, 4, 1};
  } else {
    return {};
  }
  if (!compute_pll(pll_formula(platform), reference, d)) [[unlikely]] return {};
  return d;
}

Optional<PllDividers> sdvo_tv_pll(uint32_t dot_khz) {
  PllDividers d;
  if (dot_khz >= 100000 && dot_khz <= 140499) {
    d = PllDividers{3, 16, 8, 2, 10};
  } else if (dot_khz >= 140500 && dot_khz <= 200000) {
    d = PllDividers{6, 12, 8, 1, 10};
  } else {
    return {};
  }
  d.m = 5 * (d.m1 + 2) + (d.m2 + 2);
  d.p = d.p1 * d.p2;
  d.dot = dot_khz;   // the SDVO TV clock input drives the PLL; the dividers are fixed
  return d;
}

uint32_t encode_fp(const Chip& chip, const PllDividers& d, const DpllConfig& config) {
  if (chip.platform == Platform::Pineview) return ((1u << d.n) & 0xFF) << 16 | (d.m2 & 0xFF);
  uint32_t fp = (d.n & 0x3F) << 16 | (d.m1 & 0x3F) << 8 | (d.m2 & 0x3F);
  const Platform p = chip.platform;
  if (p == Platform::Ironlake || p == Platform::SandyBridge || p == Platform::IvyBridge) {
    uint32_t factor = 21;
    if (config.output == PllOutput::Lvds && (config.lvds_ssc_100mhz || (chip.pch == Pch::IbexPeak && config.lvds_dual_link))) factor = 25;
    else if (config.reference == PllReference::SdvoTvClock) factor = 20;
    const uint32_t m = 5 * (d.m1 + 2) + (d.m2 + 2);
    if (m < factor * d.n) fp |= reg::kFpCbTune;
  }
  return fp;
}

uint32_t vlv_chv_dpll(Platform platform, uint8_t pipe, bool dsi) {
  uint32_t dpll = reg::kDpllRefClkEnableVlv | reg::kDpllVgaModeDis;
  dpll |= platform == Platform::Cherryview ? reg::kDpllSscRefClkChv : reg::kDpllIntegratedRefClkVlv;
  if (pipe != 0) dpll |= reg::kDpllIntegratedCriClkVlv;
  if (!dsi) {
    dpll |= reg::kDpllVcoEnable;
    if (platform == Platform::Valleyview) dpll |= reg::kDpllExtBufferEnableVlv;
  }
  return dpll;
}

Optional<DpllRegisters> encode_dpll(const Chip& chip, const PllDividers& d, const DpllConfig& config) {
  const Platform p = chip.platform;
  const uint32_t multiplier = config.pixel_multiplier;
  if (multiplier == 0 || multiplier > 16) [[unlikely]] return {};
  DpllRegisters out;
  out.has_dpll_md = has_dpll_md(p);
  if (out.has_dpll_md) out.dpll_md = (multiplier - 1) << 8;
  if (is_vlv_or_chv(p)) {
    out.dpll = vlv_chv_dpll(p, config.pipe, config.output == PllOutput::Dsi);
    return out;
  }
  out.fp0 = encode_fp(chip, d, config);
  out.fp1 = config.reduced ? encode_fp(chip, *config.reduced, config) : out.fp0;
  const PllDividers& reduced = config.reduced ? *config.reduced : d;
  const bool lvds = config.output == PllOutput::Lvds;
  uint32_t dpll = reg::kDpllVcoEnable;
  uint32_t reference = 0;
  if (config.reference == PllReference::SdvoTvClock) reference = reg::kPllRefInputTvclkinbc;
  else if (config.reference == PllReference::LvdsSsc) reference = 3u << 13;   // PLLB_REF_INPUT_SPREADSPECTRUMIN
  dpll |= reference;

  if (is_gen2(p)) {
    dpll |= reg::kDpllVgaModeDis;
    if (lvds) {
      if (d.p1 < 1 || d.p1 > 6) [[unlikely]] return {};
      dpll |= one_hot(d.p1) << 16;
    } else {
      if (d.p1 < 2 || d.p1 > 33) [[unlikely]] return {};
      if (d.p2 != 2 && d.p2 != 4) [[unlikely]] return {};
      dpll |= d.p1 == 2 ? reg::kPllP1DivideByTwo : (d.p1 - 2) << 16;
      if (d.p2 == 4) dpll |= reg::kPllP2DivideBy4;
    }
    if (p == Platform::I830 || config.output == PllOutput::Dvo) dpll |= reg::kDpllDvo2XMode;
    out.dpll = dpll;
    return out;
  }

  const bool pch = is_pch_split(p);
  const bool high_speed = config.output == PllOutput::Sdvo || config.output == PllOutput::Hdmi || config.output == PllOutput::DisplayPort ||
                          (p == Platform::IvyBridge && config.output == PllOutput::Analog && config.ivb_vga_high_speed);
  if (high_speed) dpll |= reg::kDpllSdvoHighSpeed;
  if (!pch) dpll |= reg::kDpllVgaModeDis;
  dpll |= lvds ? reg::kDpllbModeLvds : reg::kDpllbModeDacSerial;
  if (lvds) {
    if (d.p2 != 7 && d.p2 != 14) [[unlikely]] return {};
    if (d.p2 == 7) dpll |= 1u << 24;
  } else {
    if (d.p2 != 5 && d.p2 != 10) [[unlikely]] return {};
    if (d.p2 == 5) dpll |= reg::kDpllDacSerialP2ClockDiv5;
  }
  if (p == Platform::Pineview) {
    if (d.p1 < 1 || d.p1 > 9) [[unlikely]] return {};
    dpll |= one_hot(d.p1) << 15;
  } else {
    if (d.p1 < 1 || d.p1 > 8) [[unlikely]] return {};
    dpll |= one_hot(d.p1) << 16;
  }
  if (is_gen4(p)) dpll |= 6u << 9;   // PLL_LOAD_PULSE_PHASE (Gen4 and G4x)
  if (pch) dpll |= (multiplier - 1) << 9;
  if (is_g4x(p) || pch) {
    if (reduced.p1 < 1 || reduced.p1 > 8) [[unlikely]] return {};
    dpll |= one_hot(reduced.p1);
  }
  if (p == Platform::I945G || p == Platform::I945GM || p == Platform::G33 || p == Platform::Pineview) dpll |= (multiplier - 1) << 4;
  out.dpll = dpll;
  return out;
}

Optional<PllDividers> decode_dpll(const Chip& chip, uint32_t fp, uint32_t dpll, bool lvds, bool lvds_dual_link) {
  const Platform p = chip.platform;
  if (is_vlv_or_chv(p) || is_ddi(p)) [[unlikely]] return {};
  if ((dpll & reg::kDpllVcoEnable) == 0) [[unlikely]] return {};
  PllDividers d;
  if (p == Platform::Pineview) {
    d.n = from_one_hot((fp >> 16) & 0xFF);
    if (d.n == 0) [[unlikely]] return {};
    d.n -= 1;
    d.m1 = 0;
    d.m2 = fp & 0xFF;
  } else {
    d.n = (fp >> 16) & 0x3F;
    d.m1 = (fp >> 8) & 0x3F;
    d.m2 = fp & 0x3F;
  }
  if (is_gen2(p)) {
    if (lvds) {
      d.p1 = from_one_hot((dpll >> 16) & 0x3F);
      d.p2 = lvds_dual_link ? 7 : 14;
    } else {
      d.p1 = (dpll & reg::kPllP1DivideByTwo) ? 2 : ((dpll >> 16) & 0x1F) + 2;
      d.p2 = (dpll & reg::kPllP2DivideBy4) ? 4 : 2;
    }
  } else {
    d.p1 = p == Platform::Pineview ? from_one_hot((dpll >> 15) & 0x1FF) : from_one_hot((dpll >> 16) & 0xFF);
    const bool div_short = (dpll & (1u << 24)) != 0;
    d.p2 = lvds ? (div_short ? 7 : 14) : (div_short ? 5 : 10);
  }
  if (d.p1 == 0) [[unlikely]] return {};
  return d;
}

// --- WRPLL (section 12.9)

uint32_t wrpll_budget_ppm(uint64_t clock_hz) {
  for (const tables::WrpllBudget& entry : tables::kWrpllBudgets) {
    if (entry.clock_hz == clock_hz) return entry.ppm;
  }
  return tables::kWrpllDefaultBudget;
}

Optional<WrpllDividers> find_wrpll(uint64_t clock_hz) {
  const uint64_t freq2k = clock_hz / 100;
  if (freq2k == 0) [[unlikely]] return {};
  if (freq2k == 5400000) return WrpllDividers{2, 2, 1};   // 540 MHz: bypasses the VCO
  constexpr uint64_t kLc = 2700;
  const uint64_t budget = wrpll_budget_ppm(clock_hz);
  WrpllDividers best;
  for (uint64_t r2 = kLc * 2 / 400 + 1; r2 <= kLc * 2 / 48; ++r2) {
    for (uint64_t n2 = 2400 * r2 / kLc + 1; n2 <= 4800 * r2 / kLc; ++n2) {
      for (uint64_t p = 2; p <= 64; p += 2) {
        const uint64_t lhs = freq2k * p * r2, rhs = kLc * 2000 * n2;
        const uint64_t diff = lhs > rhs ? lhs - rhs : rhs - lhs;
        if (best.p == 0) {
          best = {static_cast<uint32_t>(r2), static_cast<uint32_t>(n2), static_cast<uint32_t>(p)};
          continue;
        }
        const uint64_t blhs = freq2k * best.p * best.r2, brhs = kLc * 2000 * best.n2;
        const uint64_t best_diff = blhs > brhs ? blhs - brhs : brhs - blhs;
        const bool within = freq2k * budget * p * r2 >= 1000000 * diff;
        const bool best_within = freq2k * budget * best.p * best.r2 >= 1000000 * best_diff;
        bool take = false;
        if (!within && !best_within) take = uint64_t{best.p} * best.r2 * diff < p * r2 * best_diff;
        else if (within && !best_within) take = true;
        else if (within && best_within) take = n2 * best.r2 * best.r2 > best.n2 * r2 * r2;
        if (take) best = {static_cast<uint32_t>(r2), static_cast<uint32_t>(n2), static_cast<uint32_t>(p)};
      }
    }
  }
  if (best.p == 0) [[unlikely]] return {};
  return best;
}

uint32_t encode_wrpll(const WrpllDividers& d) {
  return 1u << 31 | 3u << 28 | (d.n2 & 0xFF) << 16 | (d.p & 0x3F) << 8 | (d.r2 & 0xFF);
}

uint32_t wrpll_clock_khz(const WrpllDividers& d, uint32_t reference_khz) {
  if (d.p == 0 || d.r2 == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>((uint64_t{reference_khz} * d.n2 / 10) / (uint64_t{d.p} * d.r2) * 2);
}

// --- iCLKIP (section 12.10)

Optional<IclkipDividers> find_iclkip(uint32_t clock_khz) {
  constexpr uint64_t kVirtualRoot = 172800ull * 1000;
  if (clock_khz == 0) [[unlikely]] return {};
  for (uint32_t auxdiv = 0; auxdiv <= 1; ++auxdiv) {
    const uint64_t divisor = (kVirtualRoot + ((uint64_t{clock_khz} << auxdiv) / 2)) / (uint64_t{clock_khz} << auxdiv);
    if (divisor / 64 < 2) [[unlikely]] return {};   // the clock is above what the interpolator can make
    const uint64_t divsel = divisor / 64 - 2;
    if (divsel <= 0x7F) return IclkipDividers{static_cast<uint32_t>(divsel), static_cast<uint32_t>(divisor % 64), auxdiv};
  }
  return {};
}

uint32_t iclkip_clock_khz(const IclkipDividers& d) {
  const uint32_t divisor = (d.divsel + 2) * 64 + d.phaseinc;
  return (172800u * 1000u / divisor) >> d.auxdiv;
}

uint32_t encode_iclkip_divintphase(const IclkipDividers& d, uint32_t old_value) {
  uint32_t value = old_value;
  value &= ~(0x7Fu << 1);
  value |= (d.divsel & 0x7F) << 1;
  value &= ~(0x7Fu << 8);
  value |= (d.phaseinc & 0x7F) << 8;
  value &= ~(1u << 15);   // DIR
  value |= 1u;            // PROPAGATE
  return value;
}

}  // namespace hardware::intel_display_legacy
