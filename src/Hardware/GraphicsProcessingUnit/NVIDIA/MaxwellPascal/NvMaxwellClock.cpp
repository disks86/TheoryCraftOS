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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellClock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"

namespace hardware::nv_maxwell {

namespace vb = nv_vbios;

namespace {

constexpr uint32_t kPllEnable = 1u << 0, kPllBit2 = 1u << 2, kPllBit4 = 1u << 4, kPllLock = 1u << 17;
constexpr uint32_t kPostEnable = 0x80000000u;
constexpr uint32_t kSourceVcoB = 1u << 8, kSourcePll7 = 1u << 30;
constexpr uint32_t kPllPathSource = kSourcePll7 | kSourceVcoB;   // 0x40000100

// Reads with the first dead or PRI-error value remembered (it reads as 0 for the arithmetic, and the caller returns the status).
struct Reader {
  driver::IRegisterSpace& bar0;
  uint32_t crystal_khz;
  NvMaxwellStatus status = NvMaxwellStatus::Ok;

  uint32_t rd(uint32_t offset) {
    const uint32_t value = bar0.read32(offset);
    const NvMaxwellStatus s = nvmaxwell_check_read(value);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] {
      if (status == NvMaxwellStatus::Ok) status = s;
      return 0;
    }
    return value;
  }
};

// A u64 result as kHz; values past 32 bits are no frequency a register can describe.
bool narrow(uint64_t khz, uint32_t* out) {
  if (khz > UINT32_MAX) [[unlikely]] return false;
  *out = static_cast<uint32_t>(khz);
  return true;
}

bool is_domain_pll(uint32_t pll, uint32_t* index) {
  if (pll < kNvMaxwellDomainPll || ((pll - kNvMaxwellDomainPll) & 0x1f) != 0) return false;
  const uint32_t i = (pll - kNvMaxwellDomainPll) / 0x20;
  if (i >= 8 || (kNvMaxwellPllDomains & (1u << i)) == 0) return false;
  *index = i;
  return true;
}

uint64_t read_pll(Reader& r, uint32_t pll, bool* known);

// The divider read of 15.1 for a source word already read.
uint64_t divider_from(Reader& r, uint32_t source, uint32_t divider_reg) {
  switch (source & 3) {
    case 0: return ((source >> 16) & 3) == 3 ? kNvMaxwellFixed108Khz : r.crystal_khz;
    case 2: return kNvMaxwellFixed100Khz;
    case 3: {
      bool known = true;
      const uint64_t vco = read_pll(r, (source & kSourceVcoB) ? kNvMaxwellVcoB : kNvMaxwellVcoA, &known);
      const uint32_t d = r.rd(divider_reg);
      if (d & 0x80000000u) return 2 * vco / ((d & 0x3f) + 2);
      return vco;
    }
    default: return 0;   // S bits 1:0 = 1: a source 15.1 does not describe
  }
}

uint64_t divider(Reader& r, uint32_t source_reg, uint32_t divider_reg) { return divider_from(r, r.rd(source_reg), divider_reg); }

uint64_t read_pll(Reader& r, uint32_t pll, bool* known) {
  uint32_t index = 0;
  const bool vco = pll == kNvMaxwellVcoA || pll == kNvMaxwellVcoB;
  const bool domain = is_domain_pll(pll, &index);
  if (!vco && !domain && pll != kNvMaxwellMemRefPll && pll != kNvMaxwellMemPll) [[unlikely]] {
    *known = false;
    return 0;
  }
  const uint32_t control = r.rd(pll);
  if ((control & kPllEnable) == 0) return 0;
  const uint32_t coef = r.rd(pll + 4);
  const uint64_t n = (coef >> 8) & 0xff, m = coef & 0xff;
  uint64_t p = (coef >> 16) & 0x3f;
  uint64_t ref = 0;
  if (vco) {
    ref = r.crystal_khz;
    p = 1;   // the P field is not used on these
  } else if (pll == kNvMaxwellMemRefPll) {
    ref = divider(r, kNvMaxwellMemRefSource, kNvMaxwellMemRefDivider);
    const uint32_t fraction = r.rd(kNvMaxwellMemRefFraction) >> 16;
    // fN is a 16-bit field: the sum is taken in 16 bits as the field holds it (15.1, Output).
    const uint64_t fn = static_cast<uint16_t>(fraction + 4096u);
    if (m * p == 0) return 0;
    return (ref * n + ((fn * ref) >> 13)) / (m * p);
  } else if (pll == kNvMaxwellMemPll) {
    ref = read_pll(r, kNvMaxwellMemRefPll, known);
    p = (coef & (1u << 28)) ? 2 : 1;
  } else {
    ref = divider(r, kNvMaxwellPllRefSource + index * 4, kNvMaxwellPllRefDivider + index * 4);
  }
  if (m * p == 0) return 0;
  return ref * n / (m * p);
}

// The final post-divider (15.1 domain clock step 3).
uint64_t post_divide(uint64_t in, uint32_t post, bool pll_path) {
  if ((post & kPostEnable) == 0) return in;
  const uint32_t field = pll_path ? (post >> 8) & 0x3f : post & 0x3f;
  return 2 * in / (field + 2);
}

uint64_t read_index(Reader& r, uint32_t index) {
  const uint32_t source_reg = kNvMaxwellDomainSource + index * 4, divider_reg = kNvMaxwellDomainDivider + index * 4;
  uint64_t in = 0;
  bool pll_path = false;
  if (index < 7) {
    if (r.rd(kNvMaxwellPllSelect) & (1u << index)) {
      pll_path = true;
      bool known = true;
      in = read_pll(r, nvmaxwell_domain_pll(index), &known);   // domains 3..6 have no PLL: 0 kHz
    } else {
      in = divider(r, source_reg, divider_reg);
    }
  } else {
    const uint32_t source = r.rd(source_reg);
    if ((source & 3) == 3 && (source & kSourceVcoB)) {
      pll_path = true;
      bool known = true;
      in = (source & kSourcePll7) ? read_pll(r, nvmaxwell_domain_pll(7), &known) : divider_from(r, source, divider_reg);
    } else {
      in = divider_from(r, source, divider_reg);
    }
  }
  return post_divide(in, r.rd(kNvMaxwellPostDivider + index * 4), pll_path);
}

NvMaxwellStatus finish(Reader& r, uint64_t value, uint32_t* khz) {
  if (r.status != NvMaxwellStatus::Ok) [[unlikely]] return r.status;
  if (!narrow(value, khz)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return NvMaxwellStatus::Ok;
}

uint32_t distance(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

}  // namespace

// --- Reading -----------------------------------------------------------------------------------------------------------------------------

NvMaxwellStatus nvmaxwell_clk_read_divider(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t source_reg, uint32_t divider_reg,
                                           uint32_t* khz) {
  if (!khz) [[unlikely]] return NvMaxwellStatus::BadArgument;
  Reader r{bar0, crystal_khz};
  return finish(r, divider(r, source_reg, divider_reg), khz);
}

NvMaxwellStatus nvmaxwell_clk_read_pll(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t pll, uint32_t* khz) {
  if (!khz) [[unlikely]] return NvMaxwellStatus::BadArgument;
  Reader r{bar0, crystal_khz};
  bool known = true;
  const uint64_t value = read_pll(r, pll, &known);
  if (!known) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return finish(r, value, khz);
}

NvMaxwellStatus nvmaxwell_clk_read_index(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t index, uint32_t* khz) {
  if (!khz || index >= kNvMaxwellClockIndices) [[unlikely]] return NvMaxwellStatus::BadArgument;
  Reader r{bar0, crystal_khz};
  return finish(r, read_index(r, index), khz);
}

NvMaxwellStatus nvmaxwell_clk_read_mem(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t* khz) {
  if (!khz) [[unlikely]] return NvMaxwellStatus::BadArgument;
  Reader r{bar0, crystal_khz};
  const uint32_t select = r.rd(kNvMaxwellMemSelect) & 0xf;
  bool known = true;
  uint64_t value = 0;
  if (select == 1) value = read_pll(r, kNvMaxwellMemRefPll, &known);
  else if (select == 2) value = read_pll(r, kNvMaxwellMemPll, &known);
  return finish(r, value, khz);
}

NvMaxwellStatus nvmaxwell_clk_read(driver::IRegisterSpace& bar0, uint32_t crystal_khz, NvMaxwellClockDomain domain, uint32_t* khz) {
  if (domain >= NvMaxwellClockDomain::Count) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (domain == NvMaxwellClockDomain::Mem) return nvmaxwell_clk_read_mem(bar0, crystal_khz, khz);
  return nvmaxwell_clk_read_index(bar0, crystal_khz, nvmaxwell_clock_domain(domain).index, khz);
}

// --- Choosing ----------------------------------------------------------------------------------------------------------------------------

NvMaxwellPllLimit nvmaxwell_clk_pll_limit(const vb::NvVbiosPllLimits& limits) {
  NvMaxwellPllLimit l;
  l.present = true;
  l.vco_min = limits.vco1_min;
  l.vco_max = limits.vco1_max;
  l.in_min = limits.vco1_in_min;
  l.in_max = limits.vco1_in_max;
  l.m_min = limits.m1_min;
  l.m_max = limits.m1_max;
  l.n_min = limits.n1_min;
  l.n_max = limits.n1_max;
  l.p_min = limits.p_min;
  l.p_max = limits.p_max;
  return l;
}

void nvmaxwell_clk_pll_limits(const vb::NvVbiosRom& rom, uint32_t bit_pointer, const vb::NvVbiosPllContext& context,
                              NvMaxwellPllLimitSet* out) {
  if (!out) [[unlikely]] return;
  *out = NvMaxwellPllLimitSet{};
  for (uint32_t index = 0; index < 8; ++index) {
    if ((kNvMaxwellPllDomains & (1u << index)) == 0) continue;
    vb::NvVbiosPllLimits limits;
    if (vb::find_pll_limits(rom, bit_pointer, context, false, nvmaxwell_domain_pll(index), &limits) != vb::NvVbiosTableStatus::Ok) continue;
    out->pll[index] = nvmaxwell_clk_pll_limit(limits);
  }
}

uint32_t nvmaxwell_clk_pll_search(const NvMaxwellPllLimit& limit, uint32_t ref_khz, uint32_t khz, uint32_t* coef) {
  if (!coef || !limit.present || ref_khz == 0 || khz == 0) [[unlikely]] return 0;
  uint32_t p = limit.vco_max / khz;
  p = p < limit.p_min ? limit.p_min : p;
  p = p > limit.p_max ? limit.p_max : p;
  if (p == 0 || p > 0x3f) [[unlikely]] return 0;   // the P field is bits 21:16
  const uint64_t ref = ref_khz;
  uint64_t low_m = limit.in_max ? (ref + limit.in_max) / limit.in_max : 1;
  uint64_t high_m = limit.in_min ? (ref + limit.in_min) / limit.in_min : limit.m_max;
  low_m = low_m < limit.m_min ? limit.m_min : low_m;
  low_m = low_m < 1 ? 1 : low_m;
  high_m = high_m > limit.m_max ? limit.m_max : high_m;
  uint32_t best = 0, best_coef = 0, best_error = UINT32_MAX;
  bool found = false;
  for (uint64_t m = low_m; m <= high_m; ++m) {
    const uint64_t n = (uint64_t{khz} * p * m + ref / 2) / ref;
    if (n < limit.n_min) continue;
    if (n > limit.n_max) break;
    const uint64_t out = ref * n / (m * p);
    if (out > UINT32_MAX) [[unlikely]] continue;
    const uint32_t error = distance(static_cast<uint32_t>(out), khz);
    if (!found || error < best_error) {
      found = true;
      best_error = error;
      best = static_cast<uint32_t>(out);
      best_coef = p << 16 | static_cast<uint32_t>(n) << 8 | static_cast<uint32_t>(m);
    }
  }
  if (!found) return 0;
  *coef = best_coef;
  return best;
}

uint32_t nvmaxwell_clk_divide(uint32_t ref_khz, uint32_t khz, uint32_t* field) {
  if (!field || khz == 0) [[unlikely]] return 0;
  uint64_t div = 2 * uint64_t{ref_khz} / khz;
  div = div > 65 ? 65 : div;
  div = div < 2 ? 2 : div;
  *field = static_cast<uint32_t>(div - 2);
  return static_cast<uint32_t>(2 * uint64_t{ref_khz} / div);
}

NvMaxwellStatus nvmaxwell_clk_calc(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t index, uint32_t khz, uint32_t pll7_khz,
                                   const NvMaxwellPllLimitSet& limits, NvMaxwellClockSetting* out) {
  if (!out || index >= kNvMaxwellClockIndices) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *out = NvMaxwellClockSetting{};
  if (khz == 0) return NvMaxwellStatus::Ok;
  Reader r{bar0, crystal_khz};
  const uint32_t source_reg = kNvMaxwellDomainSource + index * 4, divider_reg = kNvMaxwellDomainDivider + index * 4;

  // Divider path (step 1).
  uint32_t dsrc = 0, ddiv_field = 0, mdiv_field = 0, high_source = 0;
  uint64_t source_khz = 0;
  if (index < 7) {
    if (khz == crystal_khz) {
      source_khz = crystal_khz;
    } else if (khz == kNvMaxwellFixed108Khz) {
      dsrc = 0x00030000;
      source_khz = kNvMaxwellFixed108Khz;
    } else if (khz == kNvMaxwellFixed100Khz) {
      dsrc = 2;
      source_khz = kNvMaxwellFixed100Khz;
    } else {
      const uint32_t current = r.rd(source_reg);
      bool known = true;
      const uint64_t vco = read_pll(r, (current & kSourceVcoB) ? kNvMaxwellVcoB : kNvMaxwellVcoA, &known);
      dsrc = 3 | (current & kSourceVcoB);
      uint32_t narrow_vco = 0;
      if (!narrow(vco, &narrow_vco)) [[unlikely]] return NvMaxwellStatus::BadArgument;
      source_khz = nvmaxwell_clk_divide(narrow_vco, khz, &ddiv_field);
    }
  } else {
    // Domains 7..15: no stage writes their source or source divider; stage 3 clears bit 8 of the source.
    high_source = r.rd(source_reg);
    source_khz = divider_from(r, high_source & ~kSourceVcoB, divider_reg);
  }
  uint32_t narrow_source = 0;
  if (!narrow(source_khz, &narrow_source)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  // Domains 0..6 keep the post-divider they have (stage 5 is for 7..15 only): their result goes through it as it stands.
  const uint32_t post = index < 7 ? r.rd(kNvMaxwellPostDivider + index * 4) : 0;
  uint32_t divider_khz = 0;
  if (index < 7) {
    if (!narrow(post_divide(narrow_source, post, false), &divider_khz)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  } else {
    divider_khz = nvmaxwell_clk_divide(narrow_source, khz, &mdiv_field);
  }

  // PLL path (step 2).
  uint32_t pll_khz = 0, pll_out = 0, coef = 0, pll_field = 0;
  // Domains 7..15 reach their PLL path through stage 7, which sets only bits 30 and 8: the path exists only when the source already
  // reads bits 1:0 = 3 (the reading of 15.1 takes the PLL path for bits 1:0 = 3 with bit 8 alone).
  const bool pll_reachable = index < 7 || (high_source & 3) == 3;
  if (divider_khz != khz && pll_reachable && (kNvMaxwellPllPathDomains & (1u << index)) != 0) {
    if (index <= 7) {
      if (limits.pll[index].present) {
        const uint64_t ref = divider(r, kNvMaxwellPllRefSource + index * 4, kNvMaxwellPllRefDivider + index * 4);
        uint32_t narrow_ref = 0;
        if (!narrow(ref, &narrow_ref)) [[unlikely]] return NvMaxwellStatus::BadArgument;
        pll_out = nvmaxwell_clk_pll_search(limits.pll[index], narrow_ref, khz, &coef);
      }
    } else {
      pll_out = pll7_khz;
    }
    if (pll_out != 0) {
      if (index < 7) {
        if (!narrow(post_divide(pll_out, post, true), &pll_khz)) [[unlikely]] return NvMaxwellStatus::BadArgument;
      } else {
        pll_khz = nvmaxwell_clk_divide(pll_out, khz, &pll_field);
      }
    }
  }
  if (r.status != NvMaxwellStatus::Ok) [[unlikely]] return r.status;

  // Step 3: the closer one, the divider path on a tie.
  if (pll_khz != 0 && distance(pll_khz, khz) < distance(divider_khz, khz)) {
    out->khz = pll_khz;
    out->ssel = 1u << index;
    out->dsrc = kPllPathSource;
    out->coef = coef;
    out->pll_khz = coef ? pll_out : 0;
    out->mdiv = (index >= 7 && pll_field) ? kPostEnable | pll_field << 8 : 0;
  } else {
    out->khz = divider_khz;
    out->dsrc = dsrc;
    out->ddiv = ddiv_field ? 0x80000000u | ddiv_field : 0;
    out->mdiv = (index >= 7 && mdiv_field) ? kPostEnable | mdiv_field : 0;
  }
  if (out->khz == 0) [[unlikely]] return NvMaxwellStatus::Unsupported;   // neither path gives a clock (a source that does not run)
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_clk_calc_level(driver::IRegisterSpace& bar0, uint32_t crystal_khz, const uint32_t (&khz)[kNvMaxwellClockIndices],
                                         const NvMaxwellPllLimitSet& limits, NvMaxwellClockLevel* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *out = NvMaxwellClockLevel{};
  // Only the domains of the table of 15.1 have a documented clock: a frequency for any other index is refused.
  uint32_t documented = 0;
  for (const NvMaxwellClockDomainInfo& d : kNvMaxwellClockDomainTable)
    if (d.index != kNvMaxwellMemIndex) documented |= 1u << d.index;
  for (uint32_t index = 0; index < kNvMaxwellClockIndices; ++index)
    if (khz[index] != 0 && (documented & (1u << index)) == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;

  NvMaxwellStatus s = nvmaxwell_clk_calc(bar0, crystal_khz, 7, khz[7], 0, limits, &out->index[7]);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  // What PLL 0x1370e0 gives after the level: its new setting, off when hubk06 goes to the divider path (stage 4 disables it), or as it is.
  uint32_t pll7 = 0;
  if (khz[7] != 0) {
    pll7 = out->index[7].pll_khz;
  } else {
    s = nvmaxwell_clk_read_pll(bar0, crystal_khz, nvmaxwell_domain_pll(7), &pll7);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  for (uint32_t index = 0; index < kNvMaxwellClockIndices; ++index) {
    if (index == 7) continue;
    s = nvmaxwell_clk_calc(bar0, crystal_khz, index, khz[index], pll7, limits, &out->index[index]);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  return NvMaxwellStatus::Ok;
}

// --- Programming -------------------------------------------------------------------------------------------------------------------------

namespace {

NvMaxwellStatus program_stage(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t stage, uint32_t index,
                              const NvMaxwellClockSetting& s) {
  const uint32_t bit = 1u << index;
  const uint32_t source_reg = kNvMaxwellDomainSource + index * 4;
  NvMaxwellStatus st = NvMaxwellStatus::Ok;
  switch (stage) {
    case 0:   // step 1: the divider path's source divider and source
      if (s.ssel) return NvMaxwellStatus::Ok;
      st = nvmaxwell_update(bar0, kNvMaxwellDomainDivider + index * 4, 0x8000003f, s.ddiv);
      if (st != NvMaxwellStatus::Ok) [[unlikely]] return st;
      bar0.write32(source_reg, s.dsrc);
      return NvMaxwellStatus::Ok;
    case 1:   // step 2: the domain to its divider
      st = nvmaxwell_update(bar0, kNvMaxwellPllSelect, bit, 0);
      if (st != NvMaxwellStatus::Ok) [[unlikely]] return st;
      return nvmaxwell_poll(bar0, time, kNvMaxwellPllSelect, bit, 0);
    case 2:   // step 3
      return nvmaxwell_update(bar0, source_reg, kSourceVcoB, 0);
    case 3: {   // step 4: the domain PLL
      if ((kNvMaxwellPllDomains & bit) == 0) return NvMaxwellStatus::Ok;
      const uint32_t pll = nvmaxwell_domain_pll(index);
      st = nvmaxwell_update(bar0, pll, kPllBit2, 0);
      if (st == NvMaxwellStatus::Ok) st = nvmaxwell_update(bar0, pll, kPllEnable, 0);
      if (st != NvMaxwellStatus::Ok || s.coef == 0) return st;
      bar0.write32(pll + 4, s.coef);
      st = nvmaxwell_update(bar0, pll, kPllEnable, kPllEnable);
      if (st == NvMaxwellStatus::Ok) st = nvmaxwell_update(bar0, pll, kPllBit4, 0);
      if (st == NvMaxwellStatus::Ok) st = nvmaxwell_poll(bar0, time, pll, kPllLock, kPllLock);
      if (st == NvMaxwellStatus::Ok) st = nvmaxwell_update(bar0, pll, kPllBit4, kPllBit4);
      if (st == NvMaxwellStatus::Ok) st = nvmaxwell_update(bar0, pll, kPllBit2, kPllBit2);
      return st;
    }
    case 4:   // step 5: the post-divider (with its enable bit, so that the field written is the one in use)
      return nvmaxwell_update(bar0, kNvMaxwellPostDivider + index * 4, s.ssel ? 0x80003f00u : 0x8000003fu, s.mdiv);
    case 5:   // step 6
      if (!s.ssel) return NvMaxwellStatus::Ok;
      st = nvmaxwell_update(bar0, kNvMaxwellPllSelect, bit, bit);
      if (st != NvMaxwellStatus::Ok) [[unlikely]] return st;
      return nvmaxwell_poll(bar0, time, kNvMaxwellPllSelect, bit, bit);
    default:   // step 7
      if (!s.ssel) return NvMaxwellStatus::Ok;
      return nvmaxwell_update(bar0, source_reg, kPllPathSource, kPllPathSource);
  }
}

}  // namespace

NvMaxwellStatus nvmaxwell_clk_program(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellClockLevel& level) {
  for (uint32_t stage = 0; stage < 7; ++stage) {
    const uint32_t mask = kNvMaxwellClockStageMasks[stage];
    for (uint32_t index = 0; index < kNvMaxwellClockIndices; ++index) {
      const NvMaxwellClockSetting& s = level.index[index];
      if ((mask & (1u << index)) == 0 || s.khz == 0) continue;
      const NvMaxwellStatus st = program_stage(bar0, time, stage, index, s);
      if (st != NvMaxwellStatus::Ok) [[unlikely]] return st;
    }
  }
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
