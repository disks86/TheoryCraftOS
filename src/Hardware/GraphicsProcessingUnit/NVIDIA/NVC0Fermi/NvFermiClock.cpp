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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClock.hpp"

namespace hardware::nv_fermi {
namespace {

constexpr uint32_t kDomainDivider = 0x137250;        // final divider, + idx*4
constexpr uint32_t kDomainSource = 0x137160;         // divider-path source select, + idx*4
constexpr uint32_t kDomainSourceDivider = 0x1371d0;  // divider-path source divider, + idx*4
constexpr uint32_t kPllSource = 0x137120, kPllSourceDivider = 0x137140;
constexpr uint32_t kMpllSourceSource = 0x137320, kMpllSourceDivider = 0x137330;
constexpr uint32_t kMemorySelect = 0x1373f0, kMemorySource = 0x137300, kMemorySourceDivider = 0x137310;
constexpr uint32_t kFixedCrystal = 27000, kFixed108 = 108000, kFixedHref = 100000;

uint32_t pll_frequency(uint64_t ref, uint32_t n, uint32_t m, uint32_t p) {
  if (m == 0 || p == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>(ref * n / m / p);
}

uint32_t abs_diff(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

}  // namespace

bool nvf_clock_domain_present(const NvFermiChip& chip, NvFermiClockDomain domain) {
  return !(domain == NvFermiClockDomain::Rop && chip.id == NvFermiChipId::Gf108);
}

uint32_t NvFermiClocks::khz(NvFermiClockDomain d) const {
  for (uint32_t i = 0; i < kNvfClockDomainCount; ++i) {
    if (kNvfClockDomains[i] == d) return domain_khz[i];
  }
  return 0;
}

uint32_t nvf_clock_read_div(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint8_t idx, uint32_t source_register, uint32_t control_register) {
  const uint32_t s = bar0.read32(source_register + idx * 4u);
  switch (s & 3u) {
    case 0: return (s & 0x30000u) == 0x30000u ? kFixed108 : crystal_khz;
    case 2: return kFixedHref;
    case 3: {
      const uint64_t vco = nvf_clock_read_pll(bar0, crystal_khz, (s & 0x100u) ? kNvfSppll1 : kNvfSppll0);
      if (idx > 2) return static_cast<uint32_t>(vco);
      const uint32_t ctl = bar0.read32(control_register + idx * 4u);
      uint32_t div = 2;
      if (ctl & 0x80000000u) div = (((s & 0x100u) ? ctl >> 8 : ctl) & 0x3fu) + 2;
      return static_cast<uint32_t>(vco * 2 / div);
    }
    default: return 0;   // source 1: none named in 15.2
  }
}

uint32_t nvf_clock_read_pll(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t pll) {
  uint64_t ref = 0;
  bool sppll = false;
  switch (pll) {
    case kNvfSppll0:
    case kNvfSppll1: ref = crystal_khz; sppll = true; break;
    case kNvfMpll: break;   // reference read below, only when the MPLL is on
    case kNvfMpllSource: break;
    case 0x137000:
    case 0x137020:
    case 0x137040:
    case 0x1370e0: break;
    default: return 0;
  }
  const uint32_t ctrl = bar0.read32(pll);
  if ((ctrl & 1u) == 0) return 0;   // (a PLL that is off is a normal state: no hint)
  const uint32_t coef = bar0.read32(pll + 4);
  const uint32_t n = (coef >> 8) & 0xffu, m = coef & 0xffu;
  const uint32_t p = sppll ? 1u : (coef >> 16) & 0x3fu;
  if (pll == kNvfMpll) {
    ref = nvf_clock_read_pll(bar0, crystal_khz, kNvfMpllSource);
  } else if (pll == kNvfMpllSource) {
    ref = nvf_clock_read_div(bar0, crystal_khz, 0, kMpllSourceSource, kMpllSourceDivider);
  } else if (!sppll) {
    ref = nvf_clock_read_div(bar0, crystal_khz, static_cast<uint8_t>((pll - 0x137000u) / 0x20u), kPllSource, kPllSourceDivider);
  }
  return pll_frequency(ref, n, m, p);
}

uint32_t nvf_clock_read_domain(driver::IRegisterSpace& bar0, uint32_t crystal_khz, NvFermiClockDomain domain) {
  const uint8_t idx = nvf_clock_index(domain);
  const uint32_t sctl = bar0.read32(kDomainDivider + idx * 4u);
  uint64_t clk = 0;
  uint32_t div = 2;
  if (bar0.read32(kNvfClockSelect) & (1u << idx)) {
    clk = nvf_clock_read_pll(bar0, crystal_khz, nvf_clock_pll_register(domain));
    div = ((sctl >> 8) & 0x3fu) + 2;
  } else {
    clk = nvf_clock_read_div(bar0, crystal_khz, idx, kDomainSource, kDomainSourceDivider);
    div = (sctl & 0x3fu) + 2;
  }
  return (sctl & 0x80000000u) ? static_cast<uint32_t>(clk * 2 / div) : static_cast<uint32_t>(clk);
}

uint32_t nvf_clock_read_memory(driver::IRegisterSpace& bar0, uint32_t crystal_khz) {
  if (bar0.read32(kMemorySelect) & 2u) return nvf_clock_read_pll(bar0, crystal_khz, kNvfMpll);
  return nvf_clock_read_div(bar0, crystal_khz, 0, kMemorySource, kMemorySourceDivider);
}

NvFermiStatus nvf_clock_read_all(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, NvFermiClocks* out) {
  *out = NvFermiClocks{};
  if (crystal_khz == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  if (bar0.read32(kNvfClockSelect) == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  for (uint32_t i = 0; i < kNvfClockDomainCount; ++i) {
    if (!nvf_clock_domain_present(chip, kNvfClockDomains[i])) continue;
    out->domain_khz[i] = nvf_clock_read_domain(bar0, crystal_khz, kNvfClockDomains[i]);
  }
  out->memory_khz = nvf_clock_read_memory(bar0, crystal_khz);
  out->core_khz = out->khz(NvFermiClockDomain::Gpc) / 2;
  return NvFermiStatus::Ok;
}

uint32_t nvf_clock_divide(uint32_t source_khz, uint32_t target_khz, uint32_t* register_value) {
  *register_value = 0;
  if (target_khz == 0) [[unlikely]] return 0;
  uint64_t div = uint64_t{source_khz} * 2 / target_khz;
  div = div > 65 ? 65 : div;
  div = div < 2 ? 2 : div;
  *register_value = static_cast<uint32_t>(div - 2);
  return static_cast<uint32_t>(uint64_t{source_khz} * 2 / div);
}

NvFermiStatus nvf_clock_calc(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, NvFermiClockDomain domain,
                             uint32_t target_khz, const nv_vbios::NvVbiosPllLimits* limits, const NvFermiClockSetting* hub06,
                             NvFermiClockSetting* out) {
  *out = NvFermiClockSetting{};
  out->domain = domain;
  out->target_khz = target_khz;
  if (target_khz == 0 || crystal_khz == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  if (!nvf_clock_domain_present(chip, domain)) [[unlikely]] return NvFermiStatus::Unsupported;
  const uint8_t idx = nvf_clock_index(domain);

  // (a) A fixed source, or SPPLL0 with a source divider, then the final divider. From domain 7 up stage 0 writes nothing, so the
  // divider path keeps the source it has.
  uint32_t source = 0, source_divider = 0, source_khz = 0;
  if (idx < 7) {
    if (target_khz == kFixedCrystal || target_khz == kFixed108) {
      source = target_khz == kFixed108 ? 0x30000u : 0u;
      source_khz = target_khz;
    } else if (target_khz == kFixedHref) {
      source = 2;
      source_khz = target_khz;
    } else {
      source = 3;   // bit 8 clear: SPPLL0
      const uint32_t vco = nvf_clock_read_pll(bar0, crystal_khz, kNvfSppll0);
      uint32_t d = 0;
      source_khz = vco != 0 ? nvf_clock_divide(vco, target_khz, &d) : 0;
      source_divider = d != 0 ? (0x80000000u | d << 8 | d) : 0u;
    }
  } else {
    source_khz = nvf_clock_read_div(bar0, crystal_khz, idx, kDomainSource, kDomainSourceDivider);
  }
  uint32_t d1 = 0;
  const uint32_t clk0 = source_khz != 0 ? nvf_clock_divide(source_khz, target_khz, &d1) : 0;

  // (b) The PLL path, when it may be used and the dividers miss the target.
  uint32_t pll_khz = 0, coefficients = 0, d1p = 0, clk1 = 0;
  if (clk0 != target_khz && (kNvfClockPllPathMask & (1u << idx)) != 0) {
    if (nvf_clock_domain_has_pll(domain)) {
      if (limits != nullptr) {
        nv_vbios::NvVbiosPllLimits l = *limits;
        l.ref_khz = nvf_clock_read_div(bar0, crystal_khz, idx, kPllSource, kPllSourceDivider);
        nv_vbios::NvVbiosPllCoefficients c;
        const uint32_t r = l.ref_khz != 0 ? nv_vbios::pll_calc_gt215(l, target_khz, false, &c) : 0;
        if (r != 0 && c.p <= 0x3f && c.n1 <= 0xff && c.m1 <= 0xff) {
          pll_khz = r;
          coefficients = c.p << 16 | c.n1 << 8 | c.m1;
        }
      }
    } else if (hub06 != nullptr) {
      pll_khz = hub06->pll_path ? hub06->pll_khz : 0;
    } else {
      pll_khz = nvf_clock_read_pll(bar0, crystal_khz, nvf_clock_pll_register(domain));
    }
    if (pll_khz != 0) clk1 = nvf_clock_divide(pll_khz, target_khz, &d1p);
  }

  if (clk0 == 0 && clk1 == 0) [[unlikely]] return NvFermiStatus::DeviceError;
  if (clk0 != 0 && (clk1 == 0 || abs_diff(target_khz, clk0) <= abs_diff(target_khz, clk1))) {
    out->khz = clk0;
    out->source = source;
    out->source_divider = source_divider;
    out->final_divider = d1 != 0 ? (0x80000000u | d1) : 0u;
    return NvFermiStatus::Ok;
  }
  out->khz = clk1;
  out->pll_path = true;
  out->pll_khz = pll_khz;
  out->coefficients = nvf_clock_domain_has_pll(domain) ? coefficients : 0u;
  out->final_divider = d1p != 0 ? (0x80000000u | d1p << 8) : 0u;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_clock_program(driver::IRegisterSpace& bar0, driver::ITimeSource& time, ArrayView<const NvFermiClockSetting> settings) {
  if (settings.empty()) [[unlikely]] return NvFermiStatus::BadArgument;
  uint32_t seen = 0;
  const NvFermiClockSetting* hub06 = nullptr;
  for (const NvFermiClockSetting& s : settings) {
    const uint32_t bit = 1u << nvf_clock_index(s.domain);
    if ((seen & bit) != 0) [[unlikely]] return NvFermiStatus::BadArgument;
    // A domain with its own PLL on the PLL path needs coefficients; one without may not carry any.
    if (nvf_clock_domain_has_pll(s.domain) ? (s.pll_path && s.coefficients == 0) : s.coefficients != 0) [[unlikely]] {
      return NvFermiStatus::BadArgument;
    }
    seen |= bit;
    if (s.domain == NvFermiClockDomain::Hub06) hub06 = &s;
  }
  // HUB01, COPY and VDEC run from HUB06's PLL on their PLL path; stage 2 turns that PLL off when HUB06 moves to its dividers.
  if (hub06 != nullptr && !hub06->pll_path) {
    const uint32_t select = bar0.read32(kNvfClockSelect);
    constexpr NvFermiClockDomain kOnHub06[] = {NvFermiClockDomain::Hub01, NvFermiClockDomain::Copy, NvFermiClockDomain::Vdec};
    for (NvFermiClockDomain d : kOnHub06) {
      const uint32_t bit = 1u << nvf_clock_index(d);
      bool wants_pll = (seen & bit) == 0 && (select & bit) != 0;
      for (const NvFermiClockSetting& s : settings) wants_pll |= s.domain == d && s.pll_path;
      if (wants_pll) [[unlikely]] return NvFermiStatus::BadArgument;
    }
  }

  // Stage 0: the divider-path sources.
  for (const NvFermiClockSetting& s : settings) {
    const uint8_t idx = nvf_clock_index(s.domain);
    if (idx < 7 && !s.pll_path) {
      bar0.update32(kDomainSourceDivider + idx * 4u, 0x80003f3fu, s.source_divider);
      bar0.write32(kDomainSource + idx * 4u, s.source);
    }
  }
  // Stage 1: every domain onto its divider path.
  for (const NvFermiClockSetting& s : settings) {
    const uint32_t bit = 1u << nvf_clock_index(s.domain);
    bar0.update32(kNvfClockSelect, bit, 0);
    if (!bar0.poll32(kNvfClockSelect, bit, 0, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
  }
  // Stage 2: the domains' own PLLs off, then those in use reprogrammed, locked and put in sync mode.
  for (const NvFermiClockSetting& s : settings) {
    if (!nvf_clock_domain_has_pll(s.domain)) continue;
    const uint32_t pll = nvf_clock_pll_register(s.domain);
    bar0.update32(pll, 4, 0);
    bar0.update32(pll, 1, 0);
    if (s.coefficients == 0) continue;
    bar0.write32(pll + 4, s.coefficients);
    bar0.update32(pll, 1, 1);
    bar0.update32(pll, 0x10, 0);
    if (!bar0.poll32(pll, 0x00020000u, 0x00020000u, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
    bar0.update32(pll, 0x10, 0x10);
    bar0.update32(pll, 4, 4);
  }
  // Stage 3: the PLL path where it was chosen.
  for (const NvFermiClockSetting& s : settings) {
    if (!s.pll_path) continue;
    const uint32_t bit = 1u << nvf_clock_index(s.domain);
    bar0.update32(kNvfClockSelect, bit, bit);
    if (!bar0.poll32(kNvfClockSelect, bit, bit, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
  }
  // Stage 4: the final dividers (the 0x3f3f mask of 15.2 leaves bit 31 as it is).
  for (const NvFermiClockSetting& s : settings) {
    bar0.update32(kDomainDivider + nvf_clock_index(s.domain) * 4u, 0x3f3fu, s.final_divider);
  }
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
