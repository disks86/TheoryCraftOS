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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPllCompute.hpp"
#include "Emulation/Wide.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

namespace {

constexpr uint32_t abs_diff(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }
constexpr uint64_t abs_diff64(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }
constexpr uint32_t floor_log2(uint64_t v) { return 63u - uint32_t(__builtin_clzll(v)); }   // v != 0

// a x b / c with a 128-bit product (no compiler runtime routine); false when c is 0 or the quotient does not fit 64 bits.
[[nodiscard]] bool mul_div(uint64_t a, uint64_t b, uint64_t c, uint64_t* out) {
  uint64_t hi = 0, lo = 0, remainder = 0;
  emulation::multiply_unsigned(a, b, &hi, &lo);
  return emulation::divide_unsigned(hi, lo, c, out, &remainder);
}

uint64_t isqrt64(uint64_t v) {
  uint64_t result = 0;
  uint64_t bit = uint64_t{1} << 62;
  while (bit > v) bit >>= 2;
  while (bit != 0) {
    if (v >= result + bit) {
      v -= result + bit;
      result = (result >> 1) + bit;
    } else {
      result >>= 1;
    }
    bit >>= 2;
  }
  return result;
}

// ---- 12.4.1
constexpr struct {
  uint32_t clock;
  uint8_t code;
} kSklDpRates[] = {{540000, 0}, {270000, 1}, {162000, 2}, {324000, 3}, {216000, 4}, {432000, 5}};
constexpr uint8_t kSklEvenDividers[] = {4, 6, 8, 10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36, 40, 42, 44, 48, 52, 54,
                                        56, 60, 64, 66, 68, 70, 72, 76, 78, 80, 84, 88, 90, 92, 96, 98};
constexpr uint8_t kSklOddDividers[] = {3, 5, 7, 9, 15, 21, 35};
constexpr uint64_t kSklCentral[3] = {8400000000ull, 9000000000ull, 9600000000ull};

struct SklSearch {
  uint64_t min_deviation = ~uint64_t{0};
  uint64_t central = 0, dco = 0;
  uint32_t p = 0;
};

// Tries one divider list; true once a deviation of 0 was found (nothing can beat it).
bool skl_try(ArrayView<const uint8_t> dividers, uint64_t afe, SklSearch* s) {
  for (const uint64_t central : kSklCentral) {
    for (const uint8_t p : dividers) {
      const uint64_t dco = p * afe;
      const uint64_t deviation = 10000 * abs_diff64(dco, central) / central;
      const bool accept = dco >= central ? deviation < 100 : deviation < 600;
      if (accept && deviation < s->min_deviation) {
        s->min_deviation = deviation;
        s->central = central;
        s->dco = dco;
        s->p = p;
      }
      if (s->min_deviation == 0) return true;
    }
  }
  return false;
}

bool skl_multipliers(uint32_t p, uint32_t* p0, uint32_t* p1, uint32_t* p2) {
  if (p % 2 == 0) {
    const uint32_t half = p / 2;
    if (half == 1 || half == 2 || half == 3 || half == 5) {
      *p0 = 2, *p1 = 1, *p2 = half;
    } else if (half % 2 == 0) {
      *p0 = 2, *p1 = half / 2, *p2 = 2;
    } else if (half % 3 == 0) {
      *p0 = 3, *p1 = half / 3, *p2 = 2;
    } else if (half % 7 == 0) {
      *p0 = 7, *p1 = half / 7, *p2 = 2;
    } else [[unlikely]] {
      return false;
    }
  } else if (p == 3 || p == 9) {
    *p0 = 3, *p1 = 1, *p2 = p / 3;
  } else if (p == 5 || p == 7) {
    *p0 = p, *p1 = 1, *p2 = 1;
  } else if (p == 15) {
    *p0 = 3, *p1 = 1, *p2 = 5;
  } else if (p == 21) {
    *p0 = 7, *p1 = 1, *p2 = 3;
  } else if (p == 35) {
    *p0 = 7, *p1 = 1, *p2 = 5;
  } else [[unlikely]] {
    return false;
  }
  return true;
}

constexpr uint32_t skl_k_code(uint32_t p2) { return p2 == 5 ? 0u : p2 == 2 ? 1u : p2 == 3 ? 2u : 3u; }
constexpr uint32_t skl_p_code(uint32_t p0) { return p0 == 1 ? 0u : p0 == 2 ? 1u : p0 == 3 ? 2u : 4u; }
constexpr uint32_t skl_central_code(uint64_t central) { return central == 9600000000ull ? 0u : central == 9000000000ull ? 1u : 3u; }

// ---- 12.4.2
constexpr struct {
  uint32_t clock;
  uint8_t p1, p2;
  uint32_t m2;
} kBxtDp[] = {
    {162000, 4, 2, 0x819999A}, {216000, 3, 2, 0x819999A}, {243000, 4, 1, 0x6133333}, {270000, 4, 1, 0x6C00000},
    {324000, 4, 1, 0x819999A}, {432000, 3, 1, 0x819999A}, {540000, 2, 1, 0x6C00000},
};
constexpr uint8_t kBxtP2[] = {20, 18, 16, 14, 12, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};

// ---- 12.4.3
struct ComboDp {
  uint32_t clock;
  uint16_t integer24, fraction24, integer19, fraction19;
  uint8_t p, k, qmode, q;
};
constexpr ComboDp kComboDp[] = {
    {162000, 0x151, 0x4000, 0x1A5, 0x7000, 5, 2, 0, 0}, {216000, 0x168, 0, 0x1C2, 0, 2, 2, 1, 2},
    {270000, 0x151, 0x4000, 0x1A5, 0x7000, 3, 2, 0, 0}, {324000, 0x151, 0x4000, 0x1A5, 0x7000, 5, 1, 0, 0},
    {432000, 0x168, 0, 0x1C2, 0, 2, 2, 0, 0},           {540000, 0x151, 0x4000, 0x1A5, 0x7000, 3, 1, 0, 0},
    {648000, 0x195, 0, 0x1FA, 0x2000, 3, 1, 0, 0},      {810000, 0x151, 0x4000, 0x1A5, 0x7000, 2, 1, 0, 0},
};
constexpr uint8_t kComboDividers[] = {2,  4,  6,  8,  10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36, 40, 42, 44, 48, 50, 52, 54, 56,
                                      60, 64, 66, 68, 70, 72, 76, 78, 80, 84, 88, 90, 92, 96, 98, 100, 102, 3, 5, 7, 9, 15, 21};
constexpr uint32_t combo_p_code(uint32_t p) { return p == 2 ? 1u : p == 3 ? 2u : p == 5 ? 4u : p == 7 ? 8u : 0u; }
constexpr uint32_t combo_k_code(uint32_t k) { return k == 1 ? 1u : k == 2 ? 2u : k == 3 ? 4u : 0u; }

void combo_registers(const DisplayInfo& info, ComboPllState* s) {
  const uint32_t fraction = combo_fraction_halved(info) ? (uint32_t(s->dco_fraction) + 1u) / 2u : s->dco_fraction;
  s->cfgcr0 = (fraction & 0x7FFFu) << 10 | (s->dco_integer & 0x3FFu);
  const uint32_t central = info.version >= 12 ? 0u : 3u;   // 12+: "normal crystal"; 11: 8400 MHz
  s->cfgcr1 = uint32_t(s->qdiv_ratio) << 10 | uint32_t(s->qdiv_mode & 1u) << 9 | combo_k_code(s->kdiv) << 6 | combo_p_code(s->pdiv) << 2 | central;
}

// ---- HDMI TMDS PLL (PllTables companion)
constexpr uint64_t kHdmiFreq[2][8] = {
    {2500000000ull, 3000000000ull, 3000000000ull, 3500000000ull, 3500000000ull, 4000000000ull, 4000000000ull, 5000000000ull},
    {4000000000ull, 4600000000ull, 4601000000ull, 5400000000ull, 5401000000ull, 6600000000ull, 6601000000ull, 8001000000ull}};
struct HdmiCurves {
  uint64_t refclk;
  uint32_t pre;
  uint64_t c0[2][8], c1[2][8], c2[2][8];
};
constexpr HdmiCurves kDg2Curves = {
    100000000ull, 1,
    {{34149871, 39803269, 36034544, 40601014, 35646940, 40016109, 35127987, 41889522},
     {70000000, 78770454, 70451838, 80427119, 70991400, 84230173, 72945921, 87064218}},
    {{85177000000000ull, 79385227160000ull, 95672603580000ull, 88857207160000ull, 109379790900000ull, 103528193900000ull,
      131941242400000ull, 117279000000000ull},
     {60255000000000ull, 55569000000000ull, 72036000000000ull, 69509000000000ull, 81785000000000ull, 731030000000000ull,
      96591000000000ull, 69077000000000ull}},
    {{2186930000ull, 2835287134ull, 2395395343ull, 2932270687ull, 2351887545ull, 2861031697ull, 2294149152ull, 3091730000ull},
     {4560000000ull, 5570000000ull, 4610000000ull, 5770000000ull, 4670000000ull, 6240000000ull, 4890000000ull, 6600000000ull}},
};
constexpr HdmiCurves kC10Curves = {
    38400000ull, 0,
    {{41174500, 48605500, 42973700, 49433100, 42408600, 47681900, 40297400, 49131400},
     {82056800, 94420700, 82323400, 96370600, 81273300, 98630100, 81728700, 99105700}},
    {{73300000000000ull, 66000000000000ull, 83100000000000ull, 75300000000000ull, 99700000000000ull, 92300000000000ull,
      125000000000000ull, 110000000000000ull},
     {53700000000000ull, 47700000000000ull, 62200000000000ull, 54400000000000ull, 75100000000000ull, 63400000000000ull,
      90600000000000ull, 76300000000000ull}},
    {{2415790000ull, 3136460000ull, 2581990000ull, 3222670000ull, 2529330000ull, 3042020000ull, 2336970000ull, 3191460000ull},
     {4808390000ull, 5994250000ull, 4832730000ull, 6193730000ull, 4737700000ull, 6428750000ull, 4779200000ull, 6479340000ull}},
};

// y1 + (y2 - y1)(x - x1) / (x2 - x1) along one curve segment, exact (the curves fall as well as rise).
bool interpolate(uint64_t x, uint64_t x1, uint64_t x2, uint64_t y1, uint64_t y2, uint64_t* out) {
  if (x2 <= x1) [[unlikely]] return false;
  const bool rising = y2 >= y1, right = x >= x1;
  uint64_t step = 0;
  if (!mul_div(rising ? y2 - y1 : y1 - y2, right ? x - x1 : x1 - x, x2 - x1, &step)) [[unlikely]] return false;
  const bool add = rising == right;
  if (!add && step > y1) [[unlikely]] return false;
  *out = add ? y1 + step : y1 - step;
  return true;
}

// ---- C10 / C20 / LT
constexpr uint32_t kHdmiFrlRates[] = {300000, 600000, 800000, 1000000, 1200000};

template <uint32_t N>
const pll_tables::RateEntry* find_rate(const pll_tables::RateEntry (&table)[N], uint32_t clock) {
  for (const pll_tables::RateEntry& e : table)
    if (e.clock == clock) return &e;
  return nullptr;
}

bool uhbr(uint32_t port_clock) { return port_clock >= 1000000; }

constexpr uint32_t be32(const uint8_t (&d)[4]) { return uint32_t(d[0]) << 24 | uint32_t(d[1]) << 16 | uint32_t(d[2]) << 8 | d[3]; }

}  // namespace

// ================================================================== 12.4.1

bool skl_dp_state(uint32_t port_clock, bool ssc, SklDpllState* out) {
  for (const auto& rate : kSklDpRates) {
    if (rate.clock == port_clock) {
      *out = SklDpllState{};
      out->link_rate = rate.code;
      out->ssc = ssc;
      return true;
    }
  }
  return false;
}

bool skl_hdmi_state(uint32_t port_clock, uint32_t reference_khz, SklDpllState* out) {
  if (port_clock == 0 || reference_khz < 1000 || reference_khz % 1000 != 0) [[unlikely]] return false;
  const uint64_t afe = uint64_t(port_clock) * 1000u * 5u;   // Hz
  SklSearch search;
  (void)skl_try(ArrayView<const uint8_t>(kSklEvenDividers), afe, &search);
  if (search.p == 0) (void)skl_try(ArrayView<const uint8_t>(kSklOddDividers), afe, &search);   // the odd list only without an even divider
  if (search.p == 0) [[unlikely]] return false;
  uint32_t p0 = 0, p1 = 0, p2 = 0;
  if (!skl_multipliers(search.p, &p0, &p1, &p2)) [[unlikely]] return false;
  const uint64_t dco = uint64_t(p0) * p1 * p2 * afe;
  const uint64_t ref_hz = uint64_t(reference_khz) * 1000u, ref_mhz = reference_khz / 1000u;
  const uint64_t integer = dco / ref_hz;
  const uint64_t fraction = (dco / ref_mhz - integer * 1000000u) * 0x8000u / 1000000u;
  if (integer > 0x1FFu || fraction > 0x7FFFu) [[unlikely]] return false;
  *out = SklDpllState{};
  out->hdmi = true;
  out->cfgcr1 = 1u << 31 | uint32_t(fraction) << 9 | uint32_t(integer);
  out->cfgcr2 = p1 << 8 | uint32_t(p1 != 1) << 7 | skl_k_code(p2) << 5 | skl_p_code(p0) << 2 | skl_central_code(search.central);
  return true;
}

uint32_t skl_port_clock(const SklDpllState& state, uint32_t reference_khz) {
  if (!state.hdmi) {
    for (const auto& rate : kSklDpRates)
      if (rate.code == state.link_rate) return rate.clock;
    return 0;
  }
  static constexpr uint8_t kP0[8] = {1, 2, 3, 0, 7, 0, 0, 0};
  static constexpr uint8_t kP2[4] = {5, 2, 3, 1};
  const uint32_t p0 = kP0[(state.cfgcr2 >> 2) & 7u], p2 = kP2[(state.cfgcr2 >> 5) & 3u];
  const uint32_t p1 = (state.cfgcr2 >> 7) & 1u ? (state.cfgcr2 >> 8) & 0xFFu : 1u;
  if (p0 == 0 || p1 == 0) return 0;
  const uint64_t dco = uint64_t(state.cfgcr1 & 0x1FFu) * reference_khz + (uint64_t((state.cfgcr1 >> 9) & 0x7FFFu) * reference_khz) / 0x8000u;
  return uint32_t(dco / (uint64_t(p0) * p1 * p2 * 5u));
}

SklDpllState skl_state_from_registers(uint32_t ctrl1_bits, uint32_t cfgcr1, uint32_t cfgcr2) {
  SklDpllState s;
  s.hdmi = (ctrl1_bits >> 5) & 1u;
  s.ssc = (ctrl1_bits >> 4) & 1u;
  if (s.hdmi) {
    s.cfgcr1 = cfgcr1;
    s.cfgcr2 = cfgcr2;
  } else {
    s.link_rate = uint8_t((ctrl1_bits >> 1) & 7u);
  }
  return s;
}

// ================================================================== 12.4.2

bool bxt_clocks(BxtPllState* s) {
  if (s->n == 0 || s->p1 == 0 || s->p2 == 0 || s->m1 == 0) [[unlikely]] return false;
  const uint64_t numerator = uint64_t(kBxtReferenceKhz) * s->m1 * s->m2, denominator = uint64_t(s->n) << 22;
  const uint64_t vco = (numerator + denominator / 2) / denominator;
  const uint64_t divider = uint64_t(s->p1) * s->p2 * 5u;
  s->vco_khz = uint32_t(vco);
  s->port_clock = uint32_t((vco + divider / 2) / divider);
  return true;
}

bool bxt_loop_parameters(BxtPllState* s) {
  const uint32_t vco = s->vco_khz;
  if (vco >= 6200000 && vco <= 6700000) {
    s->prop_coef = 4, s->int_coef = 9, s->gain_ctl = 3, s->target_cnt = 8;
  } else if (vco == 5400000) {
    s->prop_coef = 3, s->int_coef = 8, s->gain_ctl = 1, s->target_cnt = 9;
  } else if (vco >= 4800000 && vco < 6200000) {
    s->prop_coef = 5, s->int_coef = 11, s->gain_ctl = 3, s->target_cnt = 9;
  } else [[unlikely]] {
    return false;
  }
  const uint32_t clock = s->port_clock;
  s->lanestagger = clock > 270000 ? 0x18 : clock > 135000 ? 0x0D : clock > 67000 ? 0x07 : clock > 33000 ? 0x04 : 0x02;
  return true;
}

bool bxt_dp_state(uint32_t port_clock, BxtPllState* out) {
  for (const auto& rate : kBxtDp) {
    if (rate.clock != port_clock) continue;
    BxtPllState s;
    s.p1 = rate.p1, s.p2 = rate.p2, s.m2 = rate.m2;
    if (!bxt_clocks(&s) || !bxt_loop_parameters(&s)) [[unlikely]] return false;
    *out = s;
    return true;
  }
  return false;
}

bool bxt_hdmi_state(uint32_t port_clock, BxtPllState* out) {
  if (port_clock == 0) [[unlikely]] return false;
  BxtPllState best;
  uint32_t best_p = 0;
  uint64_t best_error = ~uint64_t{0};
  bool found = false;
  for (uint8_t p1 = 4; p1 >= 2; --p1) {
    for (const uint8_t p2 : kBxtP2) {
      BxtPllState c;
      c.p1 = p1, c.p2 = p2;
      const uint64_t numerator = (uint64_t(port_clock) * p1 * p2 * 5u) << 22, denominator = uint64_t(kBxtReferenceKhz) * 2u;
      const uint64_t m2 = (numerator + denominator / 2) / denominator;
      if (m2 < (uint64_t{2} << 22) || m2 > (uint64_t{255} << 22)) continue;
      c.m2 = uint32_t(m2);
      if (!bxt_clocks(&c)) continue;
      if (c.vco_khz < 4800000 || c.vco_khz > 6700000 || c.port_clock < 25000 || c.port_clock > 594000) continue;
      const uint64_t error_ppm = 1000000u * uint64_t(abs_diff(port_clock, c.port_clock)) / port_clock;
      const uint32_t p = uint32_t(p1) * p2;
      if (error_ppm < 100 && p > best_p) {
        best_error = 0;
      } else if (error_ppm + 10 < best_error) {
        best_error = error_ppm;
      } else {
        continue;
      }
      best = c, best_p = p, found = true;
    }
  }
  if (!found || !bxt_loop_parameters(&best)) [[unlikely]] return false;
  *out = best;
  return true;
}

// ================================================================== 12.4.3

bool combo_fraction_halved(const DisplayInfo& info) {
  const bool platform = (info.platform == Platform::ElkhartLake && info.stepping.code() >= step('B', 0).code()) || info.version >= 12;
  return platform && info.reference_khz == 38400;
}

bool combo_dp_state(const DisplayInfo& info, uint32_t port_clock, ComboPllState* out) {
  const bool ref24 = info.reference_khz == 24000;
  if (!ref24 && info.reference_khz != 19200 && info.reference_khz != 38400) [[unlikely]] return false;
  for (const ComboDp& rate : kComboDp) {
    if (rate.clock != port_clock) continue;
    ComboPllState s;
    s.dco_integer = ref24 ? rate.integer24 : rate.integer19;
    s.dco_fraction = ref24 ? rate.fraction24 : rate.fraction19;
    s.pdiv = rate.p, s.kdiv = rate.k, s.qdiv_mode = rate.qmode, s.qdiv_ratio = rate.q;
    combo_registers(info, &s);
    *out = s;
    return true;
  }
  return false;
}

bool combo_hdmi_state(const DisplayInfo& info, uint32_t port_clock, ComboPllState* out) {
  const uint32_t ref = combo_reference_khz(info.reference_khz);
  if (ref != 24000 && ref != 19200) [[unlikely]] return false;
  const uint64_t afe = uint64_t(port_clock) * 5u;
  uint64_t best_centrality = ~uint64_t{0}, best_dco = 0;
  uint32_t best = 0;
  for (const uint8_t d : kComboDividers) {
    const uint64_t dco = afe * d;
    if (dco < 7998000u || dco > 10000000u) continue;
    const uint64_t centrality = abs_diff64(dco, 8999000u);
    if (centrality < best_centrality) best_centrality = centrality, best = d, best_dco = dco;
  }
  if (best == 0) [[unlikely]] return false;
  ComboPllState s;
  uint32_t p = 0, q = 1, k = 1;
  if (best % 2 == 0) {
    if (best == 2) p = 2, q = 1, k = 1;
    else if (best % 4 == 0) p = 2, q = best / 4, k = 2;
    else if (best % 6 == 0) p = 3, q = best / 6, k = 2;
    else if (best % 5 == 0) p = 5, q = best / 10, k = 2;
    else if (best % 14 == 0) p = 7, q = best / 14, k = 2;
  } else if (best == 3 || best == 5 || best == 7) {
    p = best, q = 1, k = 1;
  } else {
    p = best / 3, q = 1, k = 3;   // 9, 15, 21
  }
  if (p == 0 || q > 0xFF) [[unlikely]] return false;
  const uint64_t value = (best_dco << 15) / ref;
  if ((value >> 15) > 0x3FFu) [[unlikely]] return false;
  s.dco_integer = uint16_t(value >> 15);
  s.dco_fraction = uint16_t(value & 0x7FFFu);
  s.pdiv = uint8_t(p), s.kdiv = uint8_t(k), s.qdiv_ratio = uint8_t(q), s.qdiv_mode = q != 1;
  combo_registers(info, &s);
  *out = s;
  return true;
}

bool combo_tbt_state(const DisplayInfo& info, ComboPllState* out) {
  const bool ref24 = info.reference_khz == 24000;
  if (!ref24 && info.reference_khz != 19200 && info.reference_khz != 38400) [[unlikely]] return false;
  ComboPllState s;
  if (info.version >= 12) {   // the dividers are unused
    s.dco_integer = ref24 ? 0x43 : 0x54;
    s.dco_fraction = ref24 ? 0x4000 : 0x3000;
  } else {
    s.dco_integer = ref24 ? 0x151 : 0x1A5;
    s.dco_fraction = ref24 ? 0x4000 : 0x7000;
    s.pdiv = 5, s.kdiv = 1;
  }
  combo_registers(info, &s);
  *out = s;
  return true;
}

uint32_t combo_port_clock(const DisplayInfo& info, uint32_t cfgcr0, uint32_t cfgcr1) {
  const uint32_t pcode = (cfgcr1 >> 2) & 0xFu, kcode = (cfgcr1 >> 6) & 7u;
  const uint32_t p = pcode == 1 ? 2u : pcode == 2 ? 3u : pcode == 4 ? 5u : pcode == 8 ? 7u : 0u;
  const uint32_t k = kcode == 1 ? 1u : kcode == 2 ? 2u : kcode == 4 ? 3u : 0u;
  const uint32_t q = (cfgcr1 >> 9) & 1u ? (cfgcr1 >> 10) & 0xFFu : 1u;
  if (p == 0 || k == 0 || q == 0) return 0;
  const uint32_t ref = combo_reference_khz(info.reference_khz);
  uint64_t fraction = (cfgcr0 >> 10) & 0x7FFFu;
  if (combo_fraction_halved(info)) fraction *= 2;
  const uint64_t dco = uint64_t(cfgcr0 & 0x3FFu) * ref + fraction * ref / 0x8000u;
  return uint32_t(dco / (uint64_t(p) * q * k * 5u));
}

// ================================================================== 12.4.4

bool tc_pll_state(bool dekel, uint32_t reference_khz, uint32_t port_clock, bool hdmi, int afc_startup, TcPllState* out) {
  uint32_t iref_ndiv = 0, iref_trim = 0, iref_pulse_w = 0;
  switch (reference_khz) {
    case 19200: iref_ndiv = 1, iref_trim = 28, iref_pulse_w = 1; break;
    case 24000: iref_ndiv = 1, iref_trim = 25, iref_pulse_w = 2; break;
    case 38400: iref_ndiv = 2, iref_trim = 28, iref_pulse_w = 1; break;
    default: [[unlikely]] return false;
  }
  static constexpr uint8_t kDiv1[4] = {7, 5, 3, 2};
  uint32_t div1 = 0, div2 = 0;
  uint64_t dco = 0;
  for (const uint8_t d1 : kDiv1) {
    for (uint32_t d2 = 10; d2 >= 1 && div1 == 0; --d2) {
      const uint64_t candidate = uint64_t(d1) * d2 * port_clock * 5u;
      const bool hit = hdmi ? candidate >= 7992000u && candidate <= 10000000u : candidate == 8100000u;
      if (hit) div1 = d1, div2 = d2, dco = candidate;
    }
    if (div1 != 0) break;
  }
  if (div1 == 0) [[unlikely]] return false;
  const uint32_t hsdiv = div1 == 2 ? 0u : div1 == 3 ? 1u : div1 == 5 ? 2u : 3u;
  const uint32_t a_divratio = div2 >= 2 ? (hdmi ? 5u : 10u) : 5u;
  const uint32_t tlinedrv = div2 >= 2 ? (dekel ? 1u : 2u) : 0u;
  const uint32_t inputsel = hdmi ? 1u : 0u;

  uint32_t m1 = 2;
  uint64_t m2_int = dco / (uint64_t(reference_khz) * m1);
  if (m2_int > 255) {
    if (dekel) [[unlikely]] return false;
    m1 = 4;
    m2_int = dco / (uint64_t(reference_khz) * m1);
  }
  if (m2_int > 255) [[unlikely]] return false;
  const uint64_t m2_rem = dco % (uint64_t(reference_khz) * m1);
  const uint64_t m2_frac = (m2_rem << 22) / (uint64_t(reference_khz) * m1);
  const uint32_t tdc_targetcnt = uint32_t((2000000000ull / (132ull * reference_khz) + 5) / 10);
  const uint32_t feedfwgain = m2_rem > 0 ? uint32_t(uint64_t(m1) * 100000000ull / (dco * 3 / 10)) : 0u;
  const uint32_t prop_coeff = dco >= 9000000u ? 5u : 4u, int_coeff = dco >= 9000000u ? 10u : 8u;
  constexpr uint32_t kSscStepsize = 0, kSscSteplen = 0, kSscStepnum = 4;

  TcPllState s;
  s.dekel = dekel, s.hdmi = hdmi;
  s.div1 = uint8_t(div1), s.div2 = uint8_t(div2), s.m1 = uint8_t(m1);
  s.m2_int = uint32_t(m2_int), s.m2_frac = uint32_t(m2_frac), s.m2_rem = uint32_t(m2_rem);
  s.dco_khz = uint32_t(dco);
  s.refclkin = 1u << 8;                     // OD_2_MUX = 1, [10:8]
  s.coreclkctl1 = a_divratio << 8;          // A_DIVRATIO [15:8]
  s.hsclkctl = inputsel << 16 | tlinedrv << 14 | hsdiv << 12 | div2 << 8;
  if (!dekel) {
    s.div0 = (m2_rem > 0 ? 1u << 30 : 0u) | uint32_t(m2_frac) << 8 | uint32_t(m2_int);
    s.div1_reg = iref_ndiv << 16 | 1u << 12 /* DITHER_DIV_2 */ | 1u << 4 /* NDIVRATIO 1 */ | m1;
    s.lf = tdc_targetcnt << 24 | 1u << 20 /* AFCCNTSEL_512 */ | 1u << 16 /* GAINCTRL 1 */ | int_coeff << 8 | prop_coeff;
    s.frac_lock = 1u << 18 | 1u << 16 | 10u << 11 | 1u << 10 | feedfwgain | (m2_rem > 0 ? 1u << 8 : 0u);
    s.ssc = 2u << 26 /* SSC_TYPE 2 */ | kSscSteplen << 16 | kSscStepnum << 10 | 1u << 9 /* FLLEN */ | kSscStepsize;
    s.bias = 3u << 30 | 0x3Fu << 24 | 10u << 16 | 1u << 15 | 12u << 8 | 4u << 5 | iref_trim;
    s.tdc_coldst_bias = 1u << 16 /* COLDSTART */ | 1u << 27 /* IREFINT_EN */ | iref_pulse_w << 17 | 1u << 2 /* TDCOVCCORR_EN */ | 3u;
    s.div0_mask = s.div1_mask = s.ssc_mask = ~0u;
    s.bias_mask = reference_khz == 38400 ? 0u : ~0u;
    s.tdc_mask = reference_khz == 38400 ? 1u << 16 : ~0u;
  } else {
    s.div0 = int_coeff << 16 | prop_coeff << 12 | m1 << 8 | uint32_t(m2_int);
    s.div0_mask = 0x1FFFFFu;
    if (afc_startup >= 0) {
      s.div0 |= (uint32_t(afc_startup) & 7u) << 25;
      s.div0_mask |= 7u << 25;
    }
    s.div1_reg = iref_trim << 16 | tdc_targetcnt;
    s.div1_mask = 0x1Fu << 16 | 0xFFu;
    s.ssc = iref_ndiv << 29 | kSscSteplen << 16 | kSscStepnum << 11;   // SSC_EN [9] clear
    s.ssc_mask = 7u << 29 | 0xFFu << 16 | 7u << 11 | 1u << 9;
    s.bias = (m2_frac > 0 ? 1u << 30 : 0u) | uint32_t(m2_frac) << 8;
    s.bias_mask = 1u << 30 | 0x3FFFFFu << 8;
    s.tdc_coldst_bias = kSscStepsize << 8 | feedfwgain;
    s.tdc_mask = 0xFFFFu;
  }
  *out = s;
  return true;
}

uint32_t tc_pll_port_clock(const TcPllState& s, uint32_t reference_khz) {
  static constexpr uint8_t kDiv1[4] = {2, 3, 5, 7};
  const uint32_t div1 = kDiv1[(s.hsclkctl >> 12) & 3u], div2 = (s.hsclkctl >> 8) & 0xFu;
  uint32_t m1 = 0, m2_int = 0, m2_frac = 0;
  if (s.dekel) {
    m1 = (s.div0 >> 8) & 0xFu;
    m2_int = s.div0 & 0xFFu;
    m2_frac = (s.bias >> 30) & 1u ? (s.bias >> 8) & 0x3FFFFFu : 0u;
  } else {
    m1 = s.div1_reg & 0xFu;
    m2_int = s.div0 & 0xFFu;
    m2_frac = (s.div0 >> 30) & 1u ? (s.div0 >> 8) & 0x3FFFFFu : 0u;
  }
  if (m1 == 0 || div2 == 0) return 0;
  const uint64_t feedback = (uint64_t(m2_int) << 22) + m2_frac;
  const uint64_t clock = ((uint64_t(m1) * reference_khz * feedback) >> 22) / (5u * div1 * div2);
  return uint32_t(clock);
}

// ================================================================== HDMI TMDS (DG2 MPLLB, C10)

bool hdmi_tmds_params(HdmiPllPhy phy, uint32_t clock_khz, HdmiPllParams* out) {
  const HdmiCurves& curves = phy == HdmiPllPhy::Dg2Mpllb ? kDg2Curves : kC10Curves;
  if (clock_khz == 0) [[unlikely]] return false;
  const uint64_t datarate = uint64_t(clock_khz) * 10000u;
  const uint64_t ref = curves.refclk >> curves.pre;
  HdmiPllParams p;
  uint64_t steps = 0;
  if (datarate <= 9999999800ull) {
    p.v2i = 2;
    steps = 9999999800ull / datarate;
  } else {
    p.v2i = 3;
    steps = 16000000000ull / datarate;
  }
  if (steps == 0) [[unlikely]] return false;
  p.tx_clk_div = floor_log2(steps);
  const uint64_t vco = (datarate << p.tx_clk_div) >> 1;
  const uint64_t integer = vco / ref, remainder = vco % ref;
  if (integer < 16 || (integer - 16) * 2 > 0xFFFu) [[unlikely]] return false;
  const uint64_t frac32 = (remainder << 32) / ref;
  p.fracn_quot = uint32_t(frac32 >> 16);
  const uint32_t r = uint32_t(frac32 & 0xFFFFu);
  p.fracn_rem = r - (r >> 15);
  p.fracn_den = 0xFFFF;
  p.fracn_en = p.fracn_quot != 0 || p.fracn_rem != 0;
  p.pmix_en = p.fracn_en;
  p.multiplier = uint32_t(integer - 16) * 2;

  const uint32_t c = p.v2i - 2;
  uint32_t a = 0;
  for (uint32_t i = 0; i < 8; i += 2) {
    if (vco <= kHdmiFreq[c][i + 1]) {
      a = i;
      p.freq_vco = 3 - a / 2;
      break;
    }
  }
  const uint64_t x1 = kHdmiFreq[c][a], x2 = kHdmiFreq[c][a + 1];
  uint64_t k0 = 0, k1 = 0, k2 = 0;   // k1 is curve1 itself (the companion's k1 is curve1 / 100)
  if (!interpolate(vco, x1, x2, curves.c0[c][a], curves.c0[c][a + 1], &k0) ||
      !interpolate(vco, x1, x2, curves.c1[c][a], curves.c1[c][a + 1], &k1) ||
      !interpolate(vco, x1, x2, curves.c2[c][a], curves.c2[c][a + 1], &k2) || k0 == 0 || k1 == 0 || k2 == 0) [[unlikely]]
    return false;
  // Steps 7-9 at full precision (see the status file): with ratio = vco x 10^12 / ref, k1' = curve1 / 100, s1 = k2 (4 - v2i) / 16000
  // and s2 = 100 s1, cp_int = 112008301 (ratio / 10^5) 10^9 / (k0 k1') / s1 and cp_prop = 1.460281 sqrt(2 cp_int k0 ratio / (11 k1' s2)),
  // both rounded to the nearest code.
  const uint64_t gain = k2 * (4 - p.v2i);
  uint64_t x = 0;
  if (!mul_div(112008301ull * 16000ull, vco, ref, &x) || !mul_div(x, 1000000000ull, k0, &x) || !mul_div(x, 1000000000ull, k1, &x) ||
      !mul_div(x, 1000u, gain, &x)) [[unlikely]]
    return false;
  const uint64_t cp_int = (x + 500) / 1000;
  p.cp_int = uint32_t(cp_int < 1 ? 1 : cp_int > 127 ? 127 : cp_int);
  uint64_t y = 0;
  if (!mul_div(uint64_t(p.cp_int) * k0, vco, ref, &y) || !mul_div(y, 32000ull * 1000000000000ull, k1, &y) ||
      !mul_div(y, 1000000u, 11u * gain, &y)) [[unlikely]]
    return false;
  const uint64_t cp_prop = (isqrt64(y) * 1460281u / 1000000u + 500) / 1000;
  p.cp_prop = uint32_t(cp_prop < 1 ? 1 : cp_prop > 127 ? 127 : cp_prop);
  *out = p;
  return true;
}

// ================================================================== 12.4.5

bool snps_state(PllOutput output, uint32_t port_clock, bool ref_38_4, bool ssc, pll_tables::SnpsState* out) {
  using namespace pll_tables;
  const SnpsState* found = nullptr;
  if (output == PllOutput::Hdmi) {
    if (ref_38_4) [[unlikely]] return false;   // HDMI runs from the 100 MHz reference
    for (const uint16_t i : kDg2HdmiTables)
      if (kSnpsStates[i].clock == port_clock) found = &kSnpsStates[i];
    if (found == nullptr) {
      HdmiPllParams p;
      if (!hdmi_tmds_params(HdmiPllPhy::Dg2Mpllb, port_clock, &p)) [[unlikely]] return false;
      SnpsState s{};
      s.clock = port_clock;
      s.ref_control = 3u << 27;
      s.cp = p.cp_int << 25 | 64u << 17 | p.cp_prop << 9 | 124u << 1;
      s.div = 1u << 29 | p.v2i << 26 | p.freq_vco << 24 | p.pmix_en << 10 | p.tx_clk_div << 5;
      s.div2 = 1u << 15 | 1u << 12 | p.multiplier;
      s.fracn1 = p.fracn_en << 31 | 1u << 30 | p.fracn_den;
      s.fracn2 = p.fracn_rem << 16 | p.fracn_quot;
      s.sscen = 1u << 30;
      s.sscstep = 0;
      *out = s;
      return true;
    }
    *out = *found;
    return true;
  }
  if (output != PllOutput::Dp && output != PllOutput::Edp) [[unlikely]] return false;
  const bool is_uhbr = uhbr(port_clock);
  if (output == PllOutput::Edp && (ref_38_4 || is_uhbr)) [[unlikely]] return false;
  if (ref_38_4 || (ssc && !is_uhbr)) {
    // The PRM tables: 38.4 MHz for TC1 in DP-alt mode (UHBR always with SSC), or the SSC column of a 100 MHz 8b/10b rate.
    const bool want_ssc = ssc || is_uhbr;
    for (const SnpsPrmEntry& e : kSnpsPrmStates)   // eDP may use the DP columns; DP never the eDP-only rates
      if (e.clock == port_clock && e.ref_38_4 == ref_38_4 && e.ssc == want_ssc && (output == PllOutput::Edp || !e.edp)) found = &e.state;
  } else {
    const ArrayView<const uint16_t> table = output == PllOutput::Edp ? ArrayView<const uint16_t>(kDg2EdpTables) : ArrayView<const uint16_t>(kDg2Dp100Tables);
    for (const uint16_t i : table)
      if (kSnpsStates[i].clock == port_clock) found = &kSnpsStates[i];
  }
  if (found == nullptr) return false;
  SnpsState s = *found;
  constexpr uint32_t kDp2Mode = 1u << 9, kShimDiv32 = 1u << 0;
  s.div = is_uhbr ? s.div | kDp2Mode | kShimDiv32 : s.div & ~(kDp2Mode | kShimDiv32);
  *out = s;
  return true;
}

uint32_t snps_port_clock(const pll_tables::SnpsState& s, bool ref_38_4) {
  const uint32_t ref_div = (s.div2 >> 12) & 7u;
  if (ref_div == 0) return 0;
  const uint64_t ref = uint64_t(ref_38_4 ? 38400u : 100000u) >> (ref_div - 1);
  const uint64_t multiplier = ((s.div2 & 0xFFFu) >> 1) + 16;
  const uint32_t tx_clk_div = (s.div >> 5) & 7u;
  const bool fracn = (s.fracn1 >> 31) & 1u;
  const uint64_t quot = fracn ? s.fracn2 & 0xFFFFu : 0u, rem = fracn ? s.fracn2 >> 16 : 0u, den = fracn ? s.fracn1 & 0xFFFFu : 1u;
  if (den == 0) return 0;
  const uint64_t numerator = ref * ((multiplier << 16) + quot) + (ref * rem + den / 2) / den;
  const uint64_t denominator = 10ull << (tx_clk_div + 16);
  return uint32_t((numerator + denominator / 2) / denominator);
}

// ================================================================== 12.4.6 C10

bool c10_state(PllOutput output, uint32_t port_clock, pll_tables::C10State* out) {
  using namespace pll_tables;
  const RateEntry* e = nullptr;
  switch (output) {
    case PllOutput::Dp: e = find_rate(kMtlC10DpTables, port_clock); break;
    case PllOutput::Edp: e = find_rate(kMtlC10EdpTables, port_clock); break;
    case PllOutput::Hdmi: e = find_rate(kMtlC10HdmiTables, port_clock); break;
    default: [[unlikely]] return false;   // C10 has no FRL and no DSI
  }
  if (e != nullptr) {
    *out = kC10States[e->state];
    return true;
  }
  if (output != PllOutput::Hdmi) return false;
  HdmiPllParams p;
  if (!hdmi_tmds_params(HdmiPllPhy::C10, port_clock, &p)) [[unlikely]] return false;
  constexpr uint32_t kCpIntGs = 30, kCpPropGs = 28;
  C10State s{};
  s.tx = 0x10;
  s.cmn = 0x01;
  s.pll[0] = uint8_t(1u << 2 | (p.fracn_en ? 1u << 4 : 0u) | (p.pmix_en ? 1u << 5 : 0u) | p.freq_vco << 6);
  s.pll[2] = uint8_t(p.multiplier & 0xFFu);
  s.pll[3] = uint8_t((p.multiplier >> 8) & 0xFu);
  s.pll[8] = uint8_t(1u << 5);   // SSC up-spread
  s.pll[9] = uint8_t(p.fracn_den & 0xFFu), s.pll[10] = uint8_t(p.fracn_den >> 8);
  s.pll[11] = uint8_t(p.fracn_quot & 0xFFu), s.pll[12] = uint8_t(p.fracn_quot >> 8);
  s.pll[13] = uint8_t(p.fracn_rem & 0xFFu), s.pll[14] = uint8_t(p.fracn_rem >> 8);
  s.pll[15] = uint8_t((p.tx_clk_div & 7u) | 1u << 3);   // HDMI divider 1
  s.pll[16] = uint8_t((p.cp_int & 0x7Fu) | (kCpIntGs & 1u) << 7);
  s.pll[17] = uint8_t((kCpIntGs >> 1) & 0x3Fu) | uint8_t((p.cp_prop & 3u) << 6);
  s.pll[18] = uint8_t((p.cp_prop >> 2) & 0x1Fu) | uint8_t((kCpPropGs & 7u) << 5);
  s.pll[19] = uint8_t((kCpPropGs >> 3) & 0xFu) | uint8_t(p.v2i << 4);
  *out = s;
  return true;
}

uint32_t c10_port_clock(const pll_tables::C10State& s) {
  const uint64_t multiplier = ((uint32_t(s.pll[3] & 0xFu) << 8 | s.pll[2]) >> 1) + 16;
  const bool fracn = (s.pll[0] >> 4) & 1u;
  const uint64_t quot = fracn ? uint32_t(s.pll[12]) << 8 | s.pll[11] : 0u;
  const uint64_t rem = fracn ? uint32_t(s.pll[14]) << 8 | s.pll[13] : 0u;
  const uint64_t den = fracn ? uint32_t(s.pll[10]) << 8 | s.pll[9] : 1u;
  if (den == 0) return 0;
  const uint32_t tx_clk_div = s.pll[15] & 7u, hdmi_div = (s.pll[15] >> 3) & 7u;
  const uint64_t numerator = 38400u * ((multiplier << 16) + quot) + (38400u * rem + den / 2) / den;
  const uint64_t denominator = 10ull << (tx_clk_div + 16);
  const uint64_t clock = (numerator + denominator / 2) / denominator;
  return uint32_t(hdmi_div != 0 ? clock * 2 : clock);
}

// ================================================================== 12.4.6 C20

bool is_hdmi_frl_rate(uint32_t port_clock) {
  for (const uint32_t rate : kHdmiFrlRates)
    if (rate == port_clock) return true;
  return false;
}

bool c20_state(const DisplayInfo& info, const C20Variant& variant, PllOutput output, uint32_t port_clock, pll_tables::C20State* out) {
  using namespace pll_tables;
  const bool battlemage = info.version == 14 && info.release == 1;
  const RateEntry* e = nullptr;
  switch (output) {
    case PllOutput::Dp:
      e = info.version >= 30 ? find_rate(kXe3lpdC20DpEdpTables, port_clock)
          : battlemage       ? find_rate(kXe2hpdC20DpTables, port_clock)
                             : find_rate(kMtlC20DpTables, port_clock);
      break;
    case PllOutput::Edp:
      e = info.edp_on_type_c ? find_rate(kXe3lpdC20DpEdpTables, port_clock)
          : battlemage       ? find_rate(kXe2hpdC20EdpTables, port_clock)
          : info.version >= 30 ? find_rate(kXe3lpdC20DpEdpTables, port_clock)
                               : find_rate(kMtlC20DpTables, port_clock);
      break;
    case PllOutput::Hdmi:
      if (is_hdmi_frl_rate(port_clock)) {   // a TMDS clock equal to an FRL rate: never the FRL state
        if (port_clock > 600000) [[unlikely]] return false;
        return c20_hdmi_compute(info, variant, port_clock, out);
      }
      e = find_rate(kMtlC20HdmiTables, port_clock);
      if (e == nullptr) return c20_hdmi_compute(info, variant, port_clock, out);
      break;
    case PllOutput::HdmiFrl:
      if (!is_hdmi_frl_rate(port_clock)) [[unlikely]] return false;
      e = find_rate(kMtlC20HdmiTables, port_clock);
      break;
    default: [[unlikely]] return false;
  }
  if (e == nullptr) return false;
  *out = kC20States[e->state];
  return true;
}

bool c20_hdmi_compute(const DisplayInfo& info, const C20Variant& variant, uint32_t clock_khz, pll_tables::C20State* out) {
  if (clock_khz < 25175 || clock_khz > 600000) [[unlikely]] return false;
  const uint64_t datarate = uint64_t(clock_khz) * 10000u;
  const uint32_t tx_clk_div = floor_log2(9999999999ull / datarate);
  const uint32_t vco_shift = floor_log2(4999999999ull * 256u / datarate);
  const uint64_t vco = (datarate << vco_shift) >> 8;
  const uint64_t m = (vco << 28) / (38400000u >> 4);
  const uint64_t multiplier = 2 * (m >> 32);
  if (multiplier > 0xFFFu) [[unlikely]] return false;
  const uint32_t fracn_quot = uint32_t((m >> 16) & 0xFFFFu), fracn_rem = uint32_t(m & 0xFFFFu);
  const uint64_t div_multiplier_raw = (vco * 16 + datarate / 2) / datarate;
  const uint32_t div_multiplier = uint32_t(div_multiplier_raw > 255 ? 255 : div_multiplier_raw);
  const uint32_t freq_vco = vco <= 3000000000ull ? 3u : vco <= 3500000000ull ? 2u : vco <= 4000000000ull ? 1u : 0u;
  const bool battlemage = info.version == 14 && info.release == 1;
  uint32_t misc = 7, termination = 2;
  if (info.version >= 20) misc = 5, termination = 4;
  else if (battlemage) misc = 0;
  else if (variant.mtl_u_or_arl_s) misc = 3;
  pll_tables::C20State s{};
  s.tx[0] = 0xBE88;
  s.tx[1] = uint16_t(misc | 8u << 8 | 1u << 12 | termination << 13);
  s.tx[2] = 0;
  s.cmn[0] = 0x0500, s.cmn[1] = 0x0005, s.cmn[2] = 0, s.cmn[3] = 0;
  s.mpllb = true;
  s.pll[0] = uint16_t(tx_clk_div << 13 | uint32_t(multiplier));
  s.pll[1] = uint16_t(31u << 10 | 1u << 8 | div_multiplier);
  s.pll[2] = uint16_t(freq_vco << 14 | 20u << 7 | 6u);
  s.pll[3] = uint16_t(2u << 14 | 30u << 7 | 28u);
  s.pll[4] = s.pll[5] = 0;
  s.pll[6] = uint16_t(1u << 13 | 1u << 9);
  s.pll[7] = 0xFFFF;
  s.pll[8] = uint16_t(fracn_quot);
  s.pll[9] = uint16_t(fracn_rem);
  s.pll[10] = 1;
  *out = s;
  return true;
}

uint32_t c20_port_clock(const pll_tables::C20State& s) {
  uint32_t multiplier = 0, tx_clk_div = 0, ref_div = 0, fb_div4 = 0, rate_mult = 0;
  bool fracn = false;
  uint64_t den = 0, quot = 0, rem = 0;
  if (s.mpllb) {
    multiplier = s.pll[0] & 0xFFFu;
    tx_clk_div = (s.pll[0] >> 13) & 7u;
    fracn = (s.pll[6] >> 13) & 1u;
    ref_div = (s.pll[6] >> 10) & 7u;
    den = s.pll[7], quot = s.pll[8], rem = s.pll[9];
    rate_mult = 1;
  } else {
    multiplier = s.pll[0] & 0xFFFu;
    tx_clk_div = (s.pll[1] >> 8) & 7u;
    fracn = (s.pll[6] >> 14) & 1u;
    ref_div = (s.pll[6] >> 10) & 7u;
    fb_div4 = (s.pll[0] >> 13) & 1u;
    den = s.pll[7], quot = s.pll[8], rem = s.pll[9];
    rate_mult = 2;
  }
  uint64_t frac = 0;
  if (fracn) {
    if (den == 0) return 0;
    frac = quot + (rem + den / 2) / den;
  }
  const uint64_t ref_num = 38400ull << (1 + fb_div4), ref_den = uint64_t{1} << ref_div;
  const uint64_t ref = (ref_num + ref_den / 2) / ref_den;
  const uint64_t product = (ref * ((uint64_t(multiplier) << 15) + frac)) >> 17;
  const uint64_t vco = (product + 5) / 10;
  const uint32_t tx_rate = s.tx[0] & 7u;
  return uint32_t(((vco << rate_mult) >> tx_clk_div) >> tx_rate);
}

uint8_t c20_dp_rate_code(uint32_t port_clock) {
  static constexpr uint32_t kRates[13] = {162000, 270000, 540000, 810000, 216000, 243000, 324000, 432000, 1000000, 1350000, 2000000, 648000, 675000};
  for (uint32_t i = 0; i < 13; ++i)
    if (kRates[i] == port_clock) return uint8_t(i);
  return 0xFF;
}

// ================================================================== 12.4.6 LT

namespace {
constexpr uint32_t kLtRates[12] = {162000, 270000, 540000, 810000, 216000, 243000, 324000, 432000, 1000000, 1350000, 2000000, 675000};
}

uint8_t lt_dp_rate_code(uint32_t port_clock) {
  for (uint32_t i = 0; i < 12; ++i)
    if (kLtRates[i] == port_clock) return uint8_t(i);
  return 0xFF;
}

uint32_t lt_dp_rate_clock(uint8_t code) { return code < 12 ? kLtRates[code] : 0u; }

bool lt_state(PllOutput output, uint32_t port_clock, pll_tables::LtState* out) {
  using namespace pll_tables;
  const RateEntry* e = nullptr;
  switch (output) {
    case PllOutput::Dp: e = find_rate(kXe3plpdLtDpTables, port_clock); break;
    case PllOutput::Edp: e = find_rate(kXe3plpdLtEdpTables, port_clock); break;
    case PllOutput::Hdmi:
      e = find_rate(kXe3plpdLtHdmiTables, port_clock);
      if (e == nullptr) return lt_hdmi_compute(port_clock, out);
      break;
    default: [[unlikely]] return false;   // no FRL or DSI state is documented for the LT PHY
  }
  if (e == nullptr) return false;
  *out = kLtStates[e->state];
  return true;
}

bool lt_hdmi_compute(uint32_t clock_khz, pll_tables::LtState* out) {
  constexpr uint64_t kRef = 38400;   // kHz
  if (clock_khz == 0) [[unlikely]] return false;
  // Step 1: the loop count and target DCO.
  uint64_t target_dco = 0;   // MHz, Q32
  uint32_t loop_cnt = 0;
  static constexpr struct {
    uint32_t low, high;
  } kRanges[2] = {{11850, 16200}, {10000, 12000}};
  for (uint32_t pass = 0; pass < 5 && loop_cnt == 0; ++pass) {
    const uint64_t ppm_limit = pass == 2 ? 2 : 1;
    for (const auto& range : kRanges) {
      for (uint32_t y = 2; y <= 254 && loop_cnt == 0; y += 2) {
        const uint64_t val = uint64_t(y) * clock_khz / 200;
        if (val == 0) continue;
        const uint64_t m2div = ((val << 32) / kRef) * 500;
        const uint64_t approximation = m2div * kRef / 500;
        const uint64_t integer = approximation >> 32;
        const uint64_t ppm = abs_diff64(integer, val) / val;
        if (integer >= range.low && integer <= range.high && ppm < ppm_limit) {
          const uint64_t scale = (uint64_t{1} << 32) / 100;
          target_dco = (approximation + scale - 1) / scale * scale;
          loop_cnt = y;
        }
      }
      if (loop_cnt != 0) break;
    }
  }
  if (loop_cnt == 0) return false;   // the clock is not supported
  // Step 2.
  const uint64_t m2div = target_dco / kRef * 1000;
  if ((m2div >> 32) > 511) [[unlikely]] return false;
  const uint32_t m2_int = uint32_t(m2div >> 32), m2_frac = uint32_t(m2div & 0xFFFFFFFFu);
  const uint32_t frac_en = m2_frac != 0;
  // Step 3.
  const uint64_t tdc_res = frac_en ? 70 : 36;
  const uint32_t tdc_fine = tdc_res > 50;
  const uint64_t t0 = tdc_res * 40 * 11;
  const uint64_t tdc_raw = tdc_res < 50 ? ((40000000ull + t0) * 500) / (t0 * kRef) : (80000000ull + t0 * kRef / 1000) / (t0 * kRef / 1000);
  const uint32_t tdc_target = uint32_t(tdc_raw / 2);
  const uint64_t dco_tdc = (target_dco * tdc_res) >> 32;
  if (frac_en && dco_tdc == 0) [[unlikely]] return false;
  const uint32_t feedfwd_gain = frac_en ? uint32_t(10000000ull / dco_tdc) : 0u;
  // Step 4.
  const uint32_t dco = uint32_t(target_dco >> 32);
  const bool high = dco >= 11850;
  const uint32_t prop_coeff = high ? 3 : 4, int_coeff = high ? 7 : 8, ana_cfg = high ? 8 : 6;
  const uint32_t dco_12g = !high;
  const uint32_t d7 = dco > 12960 ? 10 : 8, d8 = loop_cnt / 2, d4 = 2 * d8, d1 = 2, d3 = 5, postdiv = 9, d6 = 40;
  // Step 5.
  const uint32_t values[13] = {
      38u << 17 | 1u << 9 | 1u << 4,                                            // reg4
      d4 << 21 | d3 << 18 | d1 << 15 | m2_int << 5,                             // reg3
      m2_frac,                                                                  // reg5
      d7 << 24 | postdiv << 15 | d8 << 7 | d6,                                  // reg57
      frac_en << 31 | 1u << 30 | frac_en << 29 | frac_en << 28 | tdc_fine << 27 | 2u << 24 | (feedfwd_gain & 0xFFu) << 16 | int_coeff << 12 |
          prop_coeff << 8 | (tdc_target & 0xFFu),                               // lf
      2u << 30 | 15u << 16 | 1u << 15 | 1u << 14 | 1u << 12 | 2u << 10 | 1u << 8 | (tdc_fine ? 5u : 11u) << 4 | (tdc_fine ? 3u : 5u),   // tdc
      1u << 31 | ana_cfg << 24,                                                 // ssc
      1u << 24 | 1u << 23 | 32u << 16 | 1u << 8,                                // bias2
      1u << 30 | 11u << 24,                                                     // bias_trim
      39u << 24 | 8u << 21,                                                     // dco_med
      2u << 19 | (dco_12g ? 4u : 3u) << 16 | 5u << 11 | (dco_12g ? 2u : 1u) << 8 | 2u << 3 | (dco_12g ? 4u : 3u),   // dco_fine
      0,                                                                        // ssc_inj
      0,                                                                        // surv_bonus
  };
  // Step 6.
  static constexpr uint16_t kAddress[13] = {0x8510, 0x850C, 0x8514, 0x85E4, 0x860C, 0x8610, 0x8614, 0x8618, 0x8648, 0x8640, 0x864C, 0x8624, 0x8644};
  const bool type0 = clock_khz == 2500 || clock_khz == 10000 || clock_khz == 20000 || dco_12g;
  pll_tables::LtState s{};
  s.config[0] = 0x84;
  s.config[1] = 0x2D;
  s.config[2] = 0;
  for (uint32_t i = 0; i < 13; ++i) {
    s.group[i].address = uint16_t(kAddress[i] + (type0 ? 0u : 0x200u));
    s.group[i].data[0] = uint8_t(values[i] >> 24);
    s.group[i].data[1] = uint8_t(values[i] >> 16);
    s.group[i].data[2] = uint8_t(values[i] >> 8);
    s.group[i].data[3] = uint8_t(values[i]);
  }
  *out = s;
  return true;
}

uint32_t lt_port_clock(const pll_tables::LtState& s) {
  const uint32_t mode = s.config[0] & 7u;
  if (mode == 3) return lt_dp_rate_clock(uint8_t((s.config[0] >> 3) & 0xFu));
  if (mode != 4) return 0;   // HDMI FRL (5) has no documented read-out
  uint32_t reg3 = 0, reg5 = 0, reg57 = 0;
  bool have3 = false, have5 = false, have57 = false;
  for (const pll_tables::LtGroup& g : s.group) {
    const uint16_t base = uint16_t(g.address & ~0x200u);
    if (base == 0x850C) reg3 = be32(g.data), have3 = true;
    else if (base == 0x8514) reg5 = be32(g.data), have5 = true;
    else if (base == 0x85E4) reg57 = be32(g.data), have57 = true;
  }
  const uint32_t d8 = (reg57 >> 7) & 0xFFu, m2_int = (reg3 >> 5) & 0x3FFu;
  if (!have3 || !have5 || !have57 || d8 == 0) return 0;
  const uint64_t clock = (uint64_t(m2_int) * 38400u + ((uint64_t(reg5) * 38400u) >> 32)) / (uint64_t(d8) * 10u);
  return uint32_t(clock);
}

uint32_t cx0_symbol_clock(PllOutput output, uint32_t port_clock) {
  switch (output) {
    case PllOutput::Dp:
    case PllOutput::Edp: return uhbr(port_clock) ? uint32_t((uint64_t(port_clock) * 10 + 16) / 32) : port_clock;
    case PllOutput::HdmiFrl: return uint32_t((uint64_t(port_clock) * 10 + 9) / 18);
    default: return port_clock;
  }
}

}  // namespace hardware::intel_display_skl
