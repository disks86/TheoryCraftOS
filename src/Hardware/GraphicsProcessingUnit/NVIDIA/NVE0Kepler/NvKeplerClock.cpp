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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerClock.hpp"

namespace hardware::nv_kepler {

namespace {

using S = NvKeplerStatus;
constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t k108MHz = 108000, k100MHz = 100000, k27MHz = 27000;
constexpr uint32_t kPllEnable = 1u << 0, kPllBit2 = 1u << 2, kPllBit4 = 1u << 4, kPllLock = 1u << 17;
constexpr uint32_t kSourceVcoB = 1u << 8, kSourcePll7 = 1u << 30, kDividerOn = 1u << 31;

// A register read that remembers whether anything came back all ones.
struct Reader {
  driver::IRegisterSpace& bar0;
  bool lost = false;
  uint32_t operator()(uint32_t offset) {
    const uint32_t value = bar0.read32(offset);
    lost |= value == kAllOnes;
    return value;
  }
};

uint32_t vco(Reader& rd, uint32_t crystal_khz, uint32_t pll);

// The PLL formula of 15.1: (ref * N + ((fN + 4096) * ref >> 13)) / (M * P), with fN a 16-bit field (the sum is taken in 16 bits, as the
// field is; see the status file). P forced to 1 for the two VCOs.
uint32_t pll_output(uint64_t ref, uint32_t coef, bool has_fn, uint32_t fn, uint32_t p) {
  const uint32_t n = (coef >> 8) & 0xff, m = coef & 0xff;
  if (m == 0 || p == 0) return 0;
  uint64_t out = ref * n;
  if (has_fn) out += (uint64_t{static_cast<uint16_t>(fn + 4096)} * ref) >> 13;
  return static_cast<uint32_t>(out / (uint64_t{m} * p));
}

// 15.1 "divider read".
uint32_t divider(Reader& rd, uint32_t crystal_khz, uint32_t source, uint32_t div) {
  const uint32_t s = rd(source);
  switch (s & 0x3) {
    case 0: return ((s >> 16) & 0x3) == 3 ? k108MHz : crystal_khz;
    case 2: return k100MHz;
    case 3: {
      const uint32_t v = vco(rd, crystal_khz, (s & kSourceVcoB) ? kNvKeplerVcoB : kNvKeplerVcoA);
      const uint32_t d = rd(div);
      return (d & kDividerOn) ? static_cast<uint32_t>(2ull * v / ((d & 0x3f) + 2)) : v;
    }
    default: return 0;   // source 1: not described
  }
}

uint32_t pll(Reader& rd, uint32_t crystal_khz, uint32_t base) {
  const uint32_t control = rd(base);
  if ((control & kPllEnable) == 0) return 0;
  const uint32_t coef = rd(base + 4);
  uint32_t p = (coef >> 16) & 0x3f;
  uint64_t ref = 0;
  bool has_fn = false;
  uint32_t fn = 0;
  if (base == kNvKeplerVcoA || base == kNvKeplerVcoB) {
    ref = crystal_khz;
    p = 1;
  } else if (base == kNvKeplerMemRefPll) {
    ref = divider(rd, crystal_khz, kNvKeplerMemRefSource, kNvKeplerMemRefDivider);
    has_fn = true;
    fn = rd(kNvKeplerMemRefPll + 0x10) >> 16;
  } else if (base == kNvKeplerMemPll) {
    ref = pll(rd, crystal_khz, kNvKeplerMemRefPll);
    p = (coef & (1u << 28)) ? 2 : 1;
  } else {
    const uint32_t idx = (base - kNvKeplerDomainPll) / 0x20;
    ref = divider(rd, crystal_khz, kNvKeplerPllRefSource + idx * 4, kNvKeplerPllRefDivider + idx * 4);
  }
  return pll_output(ref, coef, has_fn, fn, p);
}

uint32_t vco(Reader& rd, uint32_t crystal_khz, uint32_t base) { return pll(rd, crystal_khz, base); }

uint32_t domain(Reader& rd, uint32_t crystal_khz, uint32_t idx) {
  uint32_t in = 0;
  bool pll_path = false;
  const uint32_t source = kNvKeplerDomainSource + idx * 4, div = kNvKeplerDomainDivider + idx * 4;
  if (idx < 7) {
    if (rd(kNvKeplerPllSelect) & (1u << idx)) {
      in = pll(rd, crystal_khz, kNvKeplerDomainPll + idx * 0x20);
      pll_path = true;
    } else {
      in = divider(rd, crystal_khz, source, div);
    }
  } else {
    const uint32_t s = rd(source);
    if ((s & 0x3) == 3 && (s & kSourceVcoB)) {
      in = (s & kSourcePll7) ? pll(rd, crystal_khz, kNvKeplerDomainPll + 7 * 0x20) : divider(rd, crystal_khz, source, div);
      pll_path = true;
    } else {
      in = divider(rd, crystal_khz, source, div);
    }
  }
  const uint32_t post = rd(kNvKeplerPostDivider + idx * 4);
  if ((post & kDividerOn) == 0) return in;
  const uint32_t field = pll_path ? (post >> 8) & 0x3f : post & 0x3f;
  return static_cast<uint32_t>(2ull * in / (field + 2));
}

S finish(const Reader& rd, uint32_t value, uint32_t* khz) {
  if (rd.lost) [[unlikely]] return S::DeviceLost;
  *khz = value;
  return S::Ok;
}

// 15.1 "choosing", step 1: div = min(2 * ref / f, 65), at least 2; the register field is div - 2; the output 2 * ref / div.
uint32_t calc_div(uint32_t ref, uint32_t khz, uint32_t* field) {
  uint64_t div = khz == 0 ? 65 : (2ull * ref) / khz;
  div = div > 65 ? 65 : div;
  div = div < 2 ? 2 : div;
  *field = static_cast<uint32_t>(div - 2);
  return static_cast<uint32_t>((2ull * ref) / div);
}

uint32_t distance(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

// The PLL search of 15.1 step 2. 0 when the limits give nothing.
uint32_t calc_pll(const nv_vbios::NvVbiosPllLimits& l, uint32_t ref, uint32_t khz, uint32_t* coef) {
  *coef = 0;
  if (ref == 0 || khz == 0) [[unlikely]] return 0;
  uint32_t p = l.vco1_max / khz;
  const uint32_t p_min = l.p_min == 0 ? 1 : l.p_min, p_max = l.p_max < p_min ? p_min : l.p_max;
  p = p < p_min ? p_min : p;
  p = p > p_max ? p_max : p;
  uint64_t low_m = l.vco1_in_max == 0 ? 1 : (uint64_t{ref} + l.vco1_in_max) / l.vco1_in_max;
  low_m = low_m < l.m1_min ? l.m1_min : low_m;
  low_m = low_m == 0 ? 1 : low_m;
  uint64_t high_m = l.vco1_in_min == 0 ? l.m1_max : (uint64_t{ref} + l.vco1_in_min) / l.vco1_in_min;
  high_m = high_m > l.m1_max ? l.m1_max : high_m;
  uint32_t best = 0, best_error = 0xffffffffu;
  for (uint64_t m = low_m; m <= high_m; ++m) {
    const uint64_t n = (uint64_t{khz} * p * m + ref / 2) / ref;
    if (n < l.n1_min) continue;
    if (n > l.n1_max) break;
    const uint32_t out = static_cast<uint32_t>(uint64_t{ref} * n / (m * p));
    const uint32_t error = distance(out, khz);
    if (error < best_error) {
      best_error = error;
      best = out;
      *coef = (p << 16) | static_cast<uint32_t>(n << 8) | static_cast<uint32_t>(m);
    }
  }
  return best;
}

// Polls `offset` until (value & mask) == want, up to 2 s.
S wait_for(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t offset, uint32_t mask, uint32_t want) {
  const uint64_t deadline = time.now_us() + kNvKeplerWaitUs;
  for (;;) {
    const uint32_t value = bar0.read32(offset);
    if (value == kAllOnes) [[unlikely]] return S::DeviceLost;
    if ((value & mask) == want) return S::Ok;
    if (time.now_us() >= deadline) [[unlikely]] return S::Timeout;
    time.delay_us(kNvKeplerPollIntervalUs);
  }
}

}  // namespace

// --- Reading -----------------------------------------------------------------------------------------------------------------------------

NvKeplerStatus nvk_clk_read_vco(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t source, uint32_t* khz) {
  Reader rd{bar0};
  const uint32_t value = vco(rd, crystal_khz, (rd(source) & kSourceVcoB) ? kNvKeplerVcoB : kNvKeplerVcoA);
  return finish(rd, value, khz);
}

NvKeplerStatus nvk_clk_read_divider(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t source, uint32_t div, uint32_t* khz) {
  Reader rd{bar0};
  const uint32_t value = divider(rd, crystal_khz, source, div);
  return finish(rd, value, khz);
}

NvKeplerStatus nvk_clk_read_pll(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t base, uint32_t* khz) {
  Reader rd{bar0};
  const uint32_t value = pll(rd, crystal_khz, base);
  return finish(rd, value, khz);
}

NvKeplerStatus nvk_clk_read_index(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t index, uint32_t* khz) {
  if (index >= kNvKeplerClockIndices) [[unlikely]] return S::BadArgument;
  Reader rd{bar0};
  const uint32_t value = domain(rd, crystal_khz, index);
  return finish(rd, value, khz);
}

NvKeplerStatus nvk_clk_read(driver::IRegisterSpace& bar0, uint32_t crystal_khz, NvKeplerClockDomain which, uint32_t* khz) {
  if (which >= NvKeplerClockDomain::Count) [[unlikely]] return S::BadArgument;
  if (which != NvKeplerClockDomain::Mem) return nvk_clk_read_index(bar0, crystal_khz, nvk_clock_domain(which).index, khz);
  // Memory: 0x1373f4 bits 3:0 = 1 selects PLL 0x132020, 2 selects PLL 0x132000.
  Reader rd{bar0};
  const uint32_t select = rd(kNvKeplerMemSelect) & 0xf;
  uint32_t value = 0;
  if (select == 1) value = pll(rd, crystal_khz, kNvKeplerMemRefPll);
  else if (select == 2) value = pll(rd, crystal_khz, kNvKeplerMemPll);
  return finish(rd, value, khz);
}

// --- Choosing ----------------------------------------------------------------------------------------------------------------------------

void nvk_clk_pll_limits(const NvKeplerVbios& vbios, NvKeplerPllLimitSet* out) {
  *out = NvKeplerPllLimitSet{};
  if (!vbios.loaded()) return;
  for (uint32_t idx = 0; idx < 8; ++idx) {
    const uint32_t reg = kNvKeplerDomainPll + idx * 0x20;
    out->present[idx] = nv_vbios::find_pll_limits(vbios.rom(), vbios.pll_limits_pointer(), vbios.pll_context(), false, reg,
                                                  &out->limits[idx]) == nv_vbios::NvVbiosTableStatus::Ok;
  }
}

NvKeplerStatus nvk_clk_calc(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t idx, uint32_t khz, uint32_t hubk06_khz,
                            const NvKeplerPllLimitSet& limits, NvKeplerClockSetting* out) {
  *out = NvKeplerClockSetting{};
  if (idx >= kNvKeplerClockIndices) [[unlikely]] return S::BadArgument;
  if (khz == 0) return S::Ok;   // not part of the level
  Reader rd{bar0};

  // Step 1, the divider path: the source (27 / 108 / 100 MHz exactly, else a VCO divided down for idx < 7), then a post-divider.
  uint32_t dsrc = 0, ddiv = 0, source_khz = 0;
  switch (khz) {
    case k27MHz: source_khz = khz; break;
    case k108MHz: dsrc = 0x00030000; source_khz = khz; break;
    case k100MHz: dsrc = 2; source_khz = khz; break;
    default: {
      // The VCO the current source register names; the written source keeps that VCO (bit 8), so the result matches the computation.
      const uint32_t current = rd(kNvKeplerDomainSource + idx * 4);
      dsrc = 3 | (current & kSourceVcoB);
      const uint32_t v = vco(rd, crystal_khz, (current & kSourceVcoB) ? kNvKeplerVcoB : kNvKeplerVcoA);
      source_khz = idx < 7 ? calc_div(v, khz, &ddiv) : v;
      break;
    }
  }
  uint32_t div_d = 0;
  const uint32_t clk0 = calc_div(source_khz, khz, &div_d);

  // Step 2, the PLL path.
  uint32_t clk1 = 0, coef = 0, div_p = 0;
  if (clk0 != khz && (kNvKeplerPllPathDomains >> idx) & 1u) {
    uint32_t pll_khz = 0;
    if (idx <= 7) {
      if (limits.present[idx]) {
        const uint32_t ref = divider(rd, crystal_khz, kNvKeplerPllRefSource + idx * 4, kNvKeplerPllRefDivider + idx * 4);
        pll_khz = calc_pll(limits.limits[idx], ref, khz, &coef);
      }
    } else {
      pll_khz = hubk06_khz;
    }
    if (pll_khz != 0) clk1 = calc_div(pll_khz, khz, &div_p);
  }
  if (rd.lost) [[unlikely]] return S::DeviceLost;

  // Step 3, the closer one (the divider path on a tie, and whenever the PLL path gave nothing).
  if (clk1 == 0 || distance(khz, clk0) <= distance(khz, clk1)) {
    out->khz = clk0;
    out->dsrc = dsrc;
    out->ddiv = ddiv != 0 ? kDividerOn | ddiv : 0;
    out->mdiv = div_d != 0 ? kDividerOn | div_d : 0;
    out->ssel = 0;
    out->coef = 0;
  } else {
    out->khz = clk1;
    out->dsrc = 0x40000100;
    out->ddiv = 0;
    out->mdiv = div_p != 0 ? kDividerOn | (div_p << 8) : 0;
    out->ssel = 1u << idx;
    out->coef = coef;
  }
  return S::Ok;
}

NvKeplerStatus nvk_clk_calc_level(driver::IRegisterSpace& bar0, uint32_t crystal_khz, const uint32_t (&khz)[kNvKeplerClockIndices],
                                  const NvKeplerPllLimitSet& limits, NvKeplerClockLevel* out) {
  *out = NvKeplerClockLevel{};
  // hubk06 (7) first: the domains above 7 take its frequency as their PLL-path input.
  S status = nvk_clk_calc(bar0, crystal_khz, 7, khz[7], 0, limits, &out->index[7]);
  if (status != S::Ok) [[unlikely]] return status;
  for (uint32_t idx = 0; idx < kNvKeplerClockIndices; ++idx) {
    if (idx == 7) continue;
    status = nvk_clk_calc(bar0, crystal_khz, idx, khz[idx], khz[7], limits, &out->index[idx]);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

NvKeplerStatus nvk_clk_level_from_pstate(const nv_vbios::NvVbiosPstate& pstate, uint32_t (&khz)[kNvKeplerClockIndices], uint32_t* mem_khz) {
  for (uint32_t& k : khz) k = 0;
  *mem_khz = 0;
  if (pstate.domain_count == 0) [[unlikely]] return S::BadFirmware;
  for (const NvKeplerClockDomainInfo& d : kNvKeplerClockDomainTable) {
    const uint32_t value = d.position < pstate.domain_count ? pstate.domain_khz[d.position] : 0;
    if (d.domain == NvKeplerClockDomain::Mem) *mem_khz = value;
    else khz[d.index] = value;
  }
  return S::Ok;
}

// --- Programming -------------------------------------------------------------------------------------------------------------------------

NvKeplerStatus nvk_clk_program(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerClockLevel& level) {
  for (uint32_t stage = 0; stage < 7; ++stage) {
    const uint32_t mask = kNvKeplerClockStageMasks[stage];
    for (uint32_t idx = 0; idx < kNvKeplerClockIndices; ++idx) {
      const NvKeplerClockSetting& c = level.index[idx];
      if (((mask >> idx) & 1u) == 0 || c.khz == 0) continue;
      const uint32_t bit = 1u << idx;
      const uint32_t source = kNvKeplerDomainSource + idx * 4;
      S status = S::Ok;
      switch (stage) {
        case 0:   // the divider-path settings of domains without a PLL
          if (c.ssel == 0) {
            bar0.update32(kNvKeplerDomainDivider + idx * 4, 0x8000003fu, c.ddiv);
            bar0.write32(source, c.dsrc);
          }
          break;
        case 1:   // switch to the divider path
          bar0.update32(kNvKeplerPllSelect, bit, 0);
          status = wait_for(bar0, time, kNvKeplerPllSelect, bit, 0);
          break;
        case 2:
          bar0.update32(source, kSourceVcoB, 0);
          break;
        case 3: {   // the domain PLL
          const uint32_t base = kNvKeplerDomainPll + idx * 0x20;
          bar0.update32(base, kPllBit2, 0);
          bar0.update32(base, kPllEnable, 0);
          if (c.coef != 0) {
            bar0.write32(base + 4, c.coef);
            bar0.update32(base, kPllEnable, kPllEnable);
            bar0.update32(base, kPllBit4, 0);
            status = wait_for(bar0, time, base, kPllLock, kPllLock);
            if (status != S::Ok) [[unlikely]] return status;
            bar0.update32(base, kPllBit4, kPllBit4);
            bar0.update32(base, kPllBit2, kPllBit2);
          }
          break;
        }
        case 4: {   // the final post-divider: the field cleared, mdiv (with its enable bit 31) ORed in
          const uint32_t post = kNvKeplerPostDivider + idx * 4;
          bar0.write32(post, (bar0.read32(post) & ~(c.ssel ? 0x3f00u : 0x3fu)) | c.mdiv);
          break;
        }
        case 5:
          if (c.ssel) {
            bar0.update32(kNvKeplerPllSelect, bit, bit);
            status = wait_for(bar0, time, kNvKeplerPllSelect, bit, bit);
          }
          break;
        case 6:
          if (c.ssel) {
            bar0.update32(source, kSourcePll7, kSourcePll7);
            bar0.update32(source, kSourceVcoB, kSourceVcoB);
          }
          break;
        default: break;
      }
      if (status != S::Ok) [[unlikely]] return status;
    }
  }
  return S::Ok;
}

}  // namespace hardware::nv_kepler
