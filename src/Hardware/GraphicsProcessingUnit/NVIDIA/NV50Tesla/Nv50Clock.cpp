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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Clock.hpp"

namespace hardware::nv_nv50 {

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kHclkm3Khz = 3 * kHclkKhz, kHclkm3d2Khz = 3 * kHclkKhz / 2;
constexpr uint32_t kHclkm4Khz = 4 * kHrefKhz, kHclkm2d3Khz = 2 * kHrefKhz / 3;
constexpr uint32_t kMcp77VdecAltKhz = 500000;
constexpr uint32_t kGt215HostKhz = 277000;

constexpr uint32_t bits(uint32_t value, uint32_t high, uint32_t low) { return (value >> low) & ((2u << (high - low)) - 1); }
constexpr uint32_t scale(uint64_t value, uint64_t mul, uint64_t div) {
  if (div == 0) return 0;
  const uint64_t r = value * mul / div;
  return r > kAllOnes ? 0 : static_cast<uint32_t>(r);
}

bool g80_or_gt200(uint16_t chipset) { return chipset == 0x50 || chipset == 0xa0; }
bool g84_to_g92(uint16_t chipset) { return chipset == 0x84 || chipset == 0x86 || chipset == 0x92; }

// ---- the nv50 tree (15.1) ----

// A reference PLL's output: (base x N / M) >> P.
uint32_t ref_pll(driver::IRegisterSpace& bar0, uint16_t chipset, uint32_t crystal, uint32_t id) {
  if (g80_or_gt200(chipset)) {
    const uint32_t coef = bar0.read32(kRefPllCoef + id * 0x0c);
    const uint64_t base = uint64_t{crystal} * ((coef & (1u << 24)) ? 2 : 4);
    const uint32_t p = bits(coef, 18, 16), n = bits(coef, 15, 8) + 1, m = bits(coef, 7, 0) + 1;
    return scale(base, n, m) >> p;
  }
  if (g84_to_g92(chipset)) {
    const uint32_t coef = bar0.read32(kRefPllCoef);
    const uint32_t p = bits(coef, 18, 16), n = bits(coef, 15, 8), m = bits(coef, 7, 0);
    return m == 0 ? 0 : scale(crystal, n, m) >> p;
  }
  const uint32_t coef = bar0.read32(kRefPllCoef + id * 0x28);
  const uint32_t p = bits(bar0.read32(0x00e824 + id * 0x28), 18, 16) + bits(coef, 18, 16);
  const uint32_t n = bits(coef, 15, 8), m = bits(coef, 7, 0);
  return m == 0 || p > 31 ? 0 : scale(crystal, n, m) >> p;
}

uint32_t dom6(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal, uint32_t mast) {
  if (g80_or_gt200(chip.chipset)) return nv50_clock_read_pll(chip, bar0, crystal, kRefPll) >> 2;
  switch (bits(mast, 27, 26)) {
    case 0: return kHrefKhz;
    case 2: return kHclkKhz;
    case 3: return kHclkm3Khz >> bits(bar0.read32(chip.clk_divs), 2, 0);
    default: return 0;
  }
}

uint32_t nv50_core(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal, uint32_t mast) {
  const uint32_t p = (mast & (1u << 20)) ? 0 : bits(bar0.read32(kPllNv), 18, 16);
  switch (bits(mast, 1, 0)) {
    case 0: return crystal >> p;
    case 1: return dom6(chip, bar0, crystal, mast);
    case 2: return nv50_clock_read_pll(chip, bar0, crystal, kPllS) >> p;
    default: return nv50_clock_read_pll(chip, bar0, crystal, kPllNv) >> p;
  }
}

uint32_t nv50_host(uint32_t mast) {
  switch (bits(mast, 29, 28)) {
    case 0: return kHrefKhz;
    case 2:
    case 3: return kHclkKhz;
    default: return 0;
  }
}

uint32_t nv50_memory(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal, uint32_t mast) {
  const uint32_t ctrl = bar0.read32(kPllM);
  const uint32_t p = bits(ctrl, 18, 16);
  if (ctrl & (1u << 9)) {   // bypass
    switch (bits(mast, 15, 14)) {
      case 0: return crystal >> p;
      case 2:
      case 3: return kHrefKhz >> p;
      default: return 0;
    }
  }
  return nv50_clock_read_pll(chip, bar0, crystal, kPllM) >> p;
}

uint32_t nv50_vdec(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal, uint32_t mast, uint32_t core, uint32_t memory) {
  if (chip.chipset == 0x50) return 0;   // G80 has no vdec domain
  const uint32_t p = bits(bar0.read32(chip.clk_divs), 10, 8);
  uint32_t source = 0;
  if (chip.chipset == 0x98) {
    switch (bits(mast, 11, 10)) {
      case 0: source = core; break;
      case 2: source = kHclkm3d2Khz; break;
      case 3: source = memory; break;
      default: return 0;
    }
  } else {
    switch (bits(mast, 11, 10)) {
      case 0: source = chip.chipset == 0xa0 ? core : crystal; break;
      case 2: source = nv50_clock_read_pll(chip, bar0, crystal, (mast & (1u << 24)) ? kPllNv : kPllX); break;
      case 3: source = core; break;
      default: return 0;
    }
  }
  return source >> p;
}

bool read_nv50_tree(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal, Nv50Clocks* out) {
  const uint32_t mast = bar0.read32(kClkMaster);
  Nv50Clocks c;
  c.dom6 = dom6(chip, bar0, crystal, mast);
  c.core = nv50_core(chip, bar0, crystal, mast);
  c.host = nv50_host(mast);
  const uint32_t sp = bits(bar0.read32(kPllS), 18, 16);
  switch (bits(mast, 5, 4)) {
    case 0: c.shader = ((mast & (1u << 7)) ? c.host : crystal) >> sp; break;
    case 2: c.shader = nv50_clock_read_pll(chip, bar0, crystal, kPllNv) >> sp; break;
    case 3: c.shader = nv50_clock_read_pll(chip, bar0, crystal, kPllS) >> sp; break;
    default: c.shader = 0; break;
  }
  c.memory = nv50_memory(chip, bar0, crystal, mast);
  c.vdec = nv50_vdec(chip, bar0, crystal, mast, c.core, c.memory);
  *out = c;
  return true;
}

// ---- MCP77/79 (15.1) ----

uint32_t mcp77_pll(driver::IRegisterSpace& bar0, uint32_t base) {
  const uint32_t ctrl = bar0.read32(base), coef = bar0.read32(base + 4);
  const uint32_t n = bits(coef, 15, 8), m = bits(coef, 7, 0);
  if ((ctrl & (1u << 31)) == 0 || m == 0) return 0;
  uint32_t post = 0;
  if (base == kPllNv) {
    post = bits(bar0.read32(kMcp77NvPost), 19, 16);   // an integer divider; 0 = the PLL is off (15.1 step 6 writes 0)
  } else {
    post = 1u << bits(bar0.read32(kMcp77SPost), 19, 16);
  }
  return post == 0 ? 0 : scale(kHrefKhz, n, m) / post;
}

bool read_mcp77_tree(driver::IRegisterSpace& bar0, uint32_t crystal, Nv50Clocks* out) {
  const uint32_t mast = bar0.read32(kClkMasterMcp77);
  Nv50Clocks c;
  const uint32_t cp = bits(bar0.read32(kPllNv), 18, 16);
  switch (bits(mast, 1, 0)) {
    case 0: c.core = crystal >> cp; break;
    case 2: c.core = kHclkm4Khz >> cp; break;
    case 3: c.core = mcp77_pll(bar0, kPllNv) >> cp; break;
    default: c.core = 0; break;
  }
  const uint32_t sp = bits(bar0.read32(kPllS), 18, 16);
  switch (bits(mast, 5, 4)) {
    case 0: c.shader = ((mast & (1u << 6)) ? kHrefKhz : crystal) >> sp; break;
    case 2: c.shader = mcp77_pll(bar0, kPllNv) >> sp; break;
    case 3: c.shader = mcp77_pll(bar0, kPllS) >> sp; break;
    default: c.shader = 0; break;
  }
  if (bits(mast, 25, 24) == 3 && (mast & (1u << 9))) {
    switch (bits(mast, 11, 10)) {
      case 0: c.cclk = kHrefKhz; break;
      case 1: c.cclk = kHclkm4Khz; break;
      case 2: c.cclk = kHclkm2d3Khz; break;
      default: c.cclk = 0; break;
    }
  } else {
    c.cclk = c.core;
  }
  switch (bits(mast, 19, 18)) {
    case 0: c.host = kHclkm2d3Khz; break;
    case 2: c.host = kHclkm4Khz; break;
    case 3: c.host = c.cclk; break;
    default: c.host = 0; break;   // "unknown" in the document
  }
  const uint32_t vp = bits(bar0.read32(kMcp77Vdec), 10, 8);
  c.vdec = ((mast & (1u << 22)) ? c.core : kMcp77VdecAltKhz) >> vp;
  c.memory = 0;   // system memory: no clock of its own
  *out = c;
  return true;
}

// ---- GT215 family and MCP89 (15.3) ----

struct Gt215Tree {
  driver::IRegisterSpace& bar0;
  uint32_t crystal;
  uint32_t reference;   // of the 0xe8xx PLLs

  uint32_t pll(uint32_t base, uint32_t idx, uint32_t depth) {
    const bool reference_pll = base == kGt215RefPll0 || base == kGt215RefPll1;
    const uint32_t ctrl = bar0.read32(base), coef = bar0.read32(base + 4);
    if (ctrl & (1u << 3)) return reference_pll ? reference : source(idx + 0x10, depth + 1);   // bypassed
    if ((ctrl & 1u) == 0) return 0;
    const uint32_t m = bits(coef, 7, 0), n = bits(coef, 15, 8), p = reference_pll ? 1 : bits(coef, 21, 16);
    const uint32_t input = reference_pll ? reference : source(idx, depth + 1);
    return scale(input, n, uint64_t{m} * p);
  }
  uint32_t source(uint32_t idx, uint32_t depth = 0) {
    if (depth > 2) [[unlikely]] return 0;
    const uint32_t sctl = bar0.read32(kGt215Source + idx * 4);
    if ((sctl & (1u << 8)) == 0) return 0;
    if (sctl & (1u << 10)) return 108000;
    switch (bits(sctl, 13, 12)) {
      case 0: return (sctl & (1u << 9)) ? 0 : crystal;
      case 2: return (sctl & (1u << 6)) ? 108000 : 100000;
      case 3: {
        if ((sctl & 1u) == 0) return 0;
        uint32_t vco = 0;
        switch (bits(sctl, 5, 4)) {
          case 0: vco = crystal; break;
          case 2: vco = pll(kGt215RefPll0, 0, depth); break;
          case 3: vco = pll(kGt215RefPll1, 0, depth); break;
          default: return 0;
        }
        return scale(vco, 2, bits(sctl, 21, 16) + 2);
      }
      default: return 0;
    }
  }
};

bool read_gt215_tree(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal, Nv50Clocks* out) {
  uint32_t reference = crystal;
  if (chip.chipset == 0xaf) reference = scale(bar0.read32(kMcp89Ref), 1000, 1);
  Gt215Tree tree{bar0, crystal, reference};
  Nv50Clocks c;
  c.core = tree.pll(kGt215PllCore, 0x00, 0);
  c.shader = tree.pll(kGt215PllShader, 0x01, 0);
  c.memory = tree.pll(kGt215PllMemory, 0x02, 0);
  c.display = tree.source(0x20);
  c.vdec = tree.source(0x21);
  c.pmu = tree.source(0x25);
  switch (bits(bar0.read32(kClkMaster), 29, 28)) {
    case 0: c.host = tree.source(0x1d); break;
    case 2:
    case 3: c.host = kGt215HostKhz; break;
    default: c.host = 0; break;
  }
  *out = c;
  return true;
}

}  // namespace

const char* nv50_clock_status_name(Nv50ClockStatus status) {
  switch (status) {
    case Nv50ClockStatus::Ok: return "ok";
    case Nv50ClockStatus::Unsupported: return "clocks: not supported on this chip";
    case Nv50ClockStatus::NoSolution: return "clocks: no PLL setting for the requested clock";
    case Nv50ClockStatus::BadArgument: return "clocks: bad argument";
    case Nv50ClockStatus::ScriptFailed: return "clocks: the HWSQ script failed";
    case Nv50ClockStatus::DeviceLost: return "clocks: device does not answer";
    case Nv50ClockStatus::Timeout: return "clocks: the engines did not halt in time";
    case Nv50ClockStatus::LockFailed: return "clocks: a PLL did not lock";
  }
  return "?";
}

uint32_t nv50_clock_pll_reference(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t base) {
  const uint32_t mast = bar0.read32(kClkMaster);
  uint32_t href_bit = 0, id = 0;
  switch (base) {
    case kPllNv: href_bit = 21; break;
    case kPllS: href_bit = 22; break;
    case kPllM: href_bit = 16; break;
    case kPllX: href_bit = 25; break;
    case kRefPll: return crystal_khz;   // the reference PLL itself runs from the crystal (an assumption: see the status file)
    default: return 0;
  }
  if (mast & (1u << href_bit)) return kHrefKhz;
  const uint16_t chipset = chip.chipset;
  if (g80_or_gt200(chipset)) {
    const uint32_t select = bar0.read32(kClkRefG80);
    if (base == kPllM) id = (select >> 3) & 1;
    else if (base != kPllX) id = (select >> 2) & 1;
    return ref_pll(bar0, chipset, crystal_khz, id);
  }
  if (g84_to_g92(chipset)) return ref_pll(bar0, chipset, crystal_khz, 0);
  // G94, G96, G98: 0 = reference PLL 1, 1 = crystal, 2 = href, 3 = reference PLL 0.
  const uint32_t sel_reg = bar0.read32(kClkRefSelect);
  uint32_t select = 3;
  if (base == kPllS) select = bits(sel_reg, 1, 0);
  else if (base == kPllM) select = bits(sel_reg, 3, 2);
  else if (base == kPllNv) select = bits(sel_reg, 12, 11);
  switch (select) {
    case 0: return ref_pll(bar0, chipset, crystal_khz, 1);
    case 1: return crystal_khz;
    case 2: return kHrefKhz;
    default: return ref_pll(bar0, chipset, crystal_khz, 0);
  }
}

uint32_t nv50_clock_read_pll(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t base) {
  const uint32_t mast = bar0.read32(kClkMaster);
  if (base == kPllNv && (mast & (1u << 20)) && chip.chipset != 0xa0) return dom6(chip, bar0, crystal_khz, mast);
  const uint32_t ctrl = bar0.read32(base), coef = bar0.read32(base + 4);
  const uint32_t m1 = bits(coef, 7, 0), n1 = bits(coef, 15, 8);
  if ((ctrl & (1u << 31)) == 0 || m1 == 0) return 0;
  const uint32_t ref = nv50_clock_pll_reference(chip, bar0, crystal_khz, base);
  uint32_t out = scale(ref, n1, m1);
  if ((ctrl & 0x40000100u) == 0x40000000u) {
    const uint32_t n2 = bits(coef, 31, 24), m2 = bits(coef, 23, 16);
    out = m2 == 0 ? 0 : scale(out, n2, m2);
  }
  return out;
}

bool nv50_clock_read(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, Nv50Clocks* out) {
  if (out == nullptr || crystal_khz == 0) [[unlikely]] return false;
  if (bar0.read32(kBoot0) == kAllOnes) [[unlikely]] return false;
  switch (chip.clocks) {
    case Nv50ClockFamily::Nv50: return read_nv50_tree(chip, bar0, crystal_khz, out);
    case Nv50ClockFamily::Mcp77: return read_mcp77_tree(bar0, crystal_khz, out);
    case Nv50ClockFamily::Gt215: return read_gt215_tree(chip, bar0, crystal_khz, out);
  }
  return false;
}

// ---- I2 ----

Nv50PllSolution nv50_pll_search(const Nv50PllLimits& limits, uint32_t ref_khz, uint32_t khz) {
  Nv50PllSolution best;
  if (ref_khz == 0 || khz == 0 || limits.m_min == 0 || limits.m_min > limits.m_max || limits.p_min > limits.p_max ||
      limits.p_max > 7) [[unlikely]] {
    return best;
  }
  const uint64_t clk = khz;
  uint64_t vco_min = limits.vco_min, vco_max = limits.vco_max;
  // Step 1: a clock too low for the VCO even at the largest P lowers the VCO range (by maxP, not 2^maxP, as the document says); one
  // just above the maximum raises it.
  if ((clk << limits.p_max) < vco_min) {
    vco_min = clk * limits.p_max;
    vco_max = 2 * clk * limits.p_max;
  }
  if (clk + clk / 200 > vco_max) vco_max = clk + clk / 200;
  uint64_t best_delta = ~uint64_t{0};
  for (uint32_t p = limits.p_min; p <= limits.p_max; ++p) {
    const uint64_t clk_p = clk << p;
    if (clk_p < vco_min) continue;
    if (clk_p > vco_max) break;
    for (uint32_t m = limits.m_min; m <= limits.m_max; ++m) {
      const uint64_t in = ref_khz / m;
      if (in < limits.in_min) return best;
      if (in > limits.in_max) continue;
      const uint64_t n = (clk_p * m + ref_khz / 2) / ref_khz;
      if (n < limits.n_min) continue;
      if (n > limits.n_max) break;
      const uint64_t div = uint64_t{1} << p;
      const uint64_t actual = ((n * ref_khz + div / 2) / div + m / 2) / m;
      const uint64_t delta = actual > clk ? actual - clk : clk - actual;
      if (delta < best_delta) {
        best_delta = delta;
        best = {static_cast<uint32_t>(n), m, p, static_cast<uint32_t>(actual)};
        if (delta == 0) return best;
      }
    }
  }
  return best;
}

namespace {

// The closest of `source >> P` for P = 0..7 (15.1 step 2 "a power-of-two divider").
void closest_divided(uint32_t source, uint32_t target, uint8_t select, uint32_t* best_delta, uint8_t* best_select, uint8_t* best_p,
                     uint32_t* best_khz, uint32_t max_p) {
  for (uint32_t p = 0; p <= max_p; ++p) {
    const uint32_t khz = source >> p;
    const uint32_t delta = khz > target ? khz - target : target - khz;
    if (delta < *best_delta) {
      *best_delta = delta;
      *best_select = select;
      *best_p = static_cast<uint8_t>(p);
      *best_khz = khz;
    }
  }
}

}  // namespace

Nv50ClockStatus nv50_clock_plan(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, const Nv50PllLimits& nvpll,
                                const Nv50PllLimits& spll, const Nv50ClockTarget& target, Nv50ClockPlan* plan) {
  if (plan == nullptr || crystal_khz == 0) [[unlikely]] return Nv50ClockStatus::BadArgument;
  if (chip.clocks != Nv50ClockFamily::Nv50) [[unlikely]] return Nv50ClockStatus::Unsupported;
  if (bar0.read32(kBoot0) == kAllOnes) [[unlikely]] return Nv50ClockStatus::DeviceLost;
  if (target.vdec != 0 && chip.chipset == 0x50) [[unlikely]] return Nv50ClockStatus::Unsupported;
  Nv50ClockPlan p;
  uint32_t core_khz = 0;
  if (target.core != 0) {
    const uint32_t shader = target.shader != 0 ? target.shader : 2 * target.core;
    // 16: the shader runs at least twice the core.
    if (shader < 2 * target.core) [[unlikely]] return Nv50ClockStatus::NoSolution;
    p.core = nv50_pll_search(nvpll, nv50_clock_pll_reference(chip, bar0, crystal_khz, kPllNv), target.core);
    if (p.core.khz == 0) [[unlikely]] return Nv50ClockStatus::NoSolution;
    core_khz = p.core.khz;
    if (shader == 2 * target.core && p.core.p > 0) {
      p.shader_from_core = true;
    } else {
      p.shader = nv50_pll_search(spll, nv50_clock_pll_reference(chip, bar0, crystal_khz, kPllS), shader);
      if (p.shader.khz == 0) [[unlikely]] return Nv50ClockStatus::NoSolution;
    }
  } else {
    Nv50Clocks now;
    if (!nv50_clock_read(chip, bar0, crystal_khz, &now)) [[unlikely]] return Nv50ClockStatus::DeviceLost;
    core_khz = now.core;
  }
  const uint32_t mast = bar0.read32(kClkMaster);
  if (target.vdec != 0) {
    uint32_t best = kAllOnes;
    p.vdec = true;
    closest_divided(core_khz, target.vdec, 3, &best, &p.vdec_source, &p.vdec_divider, &p.vdec_khz, 7);
    uint32_t alternative = kHclkm3d2Khz;
    if (chip.chipset != 0x98) {
      // Source 2: XPLL, or NVPLL when 0xc040 bit 24 is set (then at the new core PLL rate).
      if (mast & (1u << 24)) alternative = target.core != 0 ? p.core.khz << p.core.p : nv50_clock_read_pll(chip, bar0, crystal_khz, kPllNv);
      else alternative = nv50_clock_read_pll(chip, bar0, crystal_khz, kPllX);
    }
    if (alternative != 0) closest_divided(alternative, target.vdec, 2, &best, &p.vdec_source, &p.vdec_divider, &p.vdec_khz, 7);
  }
  if (target.dom6 != 0) {
    if (g80_or_gt200(chip.chipset)) [[unlikely]] return Nv50ClockStatus::Unsupported;   // dom6 is the reference PLL there
    uint32_t best = kAllOnes;
    p.dom6 = true;
    closest_divided(kHrefKhz, target.dom6, 0, &best, &p.dom6_source, &p.dom6_divider, &p.dom6_khz, 0);
    closest_divided(kHclkKhz, target.dom6, 2, &best, &p.dom6_source, &p.dom6_divider, &p.dom6_khz, 0);
    closest_divided(kHclkm3Khz, target.dom6, 3, &best, &p.dom6_source, &p.dom6_divider, &p.dom6_khz, 7);
  }
  *plan = p;
  return Nv50ClockStatus::Ok;
}

Nv50ClockStatus nv50_clock_script(const Nv50Chip& chip, driver::IRegisterSpace& bar0, const Nv50ClockPlan& plan, Nv50HwsqScript* script) {
  if (script == nullptr) [[unlikely]] return Nv50ClockStatus::BadArgument;
  if (chip.clocks != Nv50ClockFamily::Nv50) [[unlikely]] return Nv50ClockStatus::Unsupported;
  const uint32_t mast = bar0.read32(kClkMaster);
  if (mast == kAllOnes && bar0.read32(kBoot0) == kAllOnes) [[unlikely]] return Nv50ClockStatus::DeviceLost;
  Nv50HwsqScript& s = *script;
  const uint32_t tracked[] = {kClkMaster, chip.clk_divs, kPllNv, kPllNv + 4, kPllS, kPllS + 4};
  for (uint32_t reg : tracked) {
    if (!s.track(reg, bar0.read32(reg))) [[unlikely]] return Nv50ClockStatus::ScriptFailed;
  }
  // Step 1: freeze PFIFO, wait 8 us, pause memory and wait until it is.
  s.write(kFifoFreeze, 1);
  s.wait_us(8);
  s.pause_memory();
  // Step 2: vdec and dom6 through their safe sources.
  if (plan.vdec) {
    s.mask(kClkMaster, 0x00000c00u, 0);
    s.mask(chip.clk_divs, 0x00000700u, uint32_t{plan.vdec_divider} << 8);
    s.mask(kClkMaster, 0x00000c00u, uint32_t{plan.vdec_source} << 10);
  }
  if (plan.dom6) {
    s.mask(kClkMaster, 0x0c000000u, 0);
    s.mask(chip.clk_divs, 0x00000007u, plan.dom6_divider);
    s.mask(kClkMaster, 0x0c000000u, uint32_t{plan.dom6_source} << 26);
  }
  if (plan.core.khz != 0) {
    // Step 3: core and shader off their PLLs.
    if (chip.chipset == 0x50 || chip.chipset == 0x84 || chip.chipset == 0x86) s.mask(kClkMaster, 0x001000b0u, 0x00100080u);
    else s.mask(kClkMaster, 0x000000b3u, 0x00000081u);
    // Step 4: NVPLL.
    const uint32_t p = plan.core.p;
    s.mask(kPllNv, 0xc03f0100u, 0x80000000u | p << 19 | p << 16);
    s.mask(kPllNv + 4, 0x0000ffffu, plan.core.n << 8 | plan.core.m);
    // Step 5: the shader from NVPLL at twice the core, or from SPLL.
    if (plan.shader_from_core) {
      s.mask(kPllS, 0xc03f0100u, (p - 1) << 19 | (p - 1) << 16);
      s.mask(kClkMaster, 0x00100033u, 0x00000023u);
    } else {
      const uint32_t sp = plan.shader.p;
      s.mask(kPllS, 0xc03f0100u, 0x80000000u | sp << 19 | sp << 16);
      s.mask(kPllS + 4, 0x0000ffffu, plan.shader.n << 8 | plan.shader.m);
      s.mask(kClkMaster, 0x00100033u, 0x00000033u);
    }
  }
  // Step 6: resume memory, thaw PFIFO.
  s.resume_memory();
  s.write(kFifoFreeze, 0);
  return s.finish() == Nv50HwsqStatus::Ok ? Nv50ClockStatus::Ok : Nv50ClockStatus::ScriptFailed;
}

Nv50ClockStatus nv50_clock_set(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t crystal_khz,
                               const Nv50PllLimits& nvpll, const Nv50PllLimits& spll, const Nv50ClockTarget& target, Nv50ClockPlan* plan) {
  Nv50ClockPlan local;
  Nv50ClockStatus status = nv50_clock_plan(chip, bar0, crystal_khz, nvpll, spll, target, &local);
  if (status != Nv50ClockStatus::Ok) [[unlikely]] return status;
  if (plan != nullptr) *plan = local;
  Nv50HwsqScript script;
  status = nv50_clock_script(chip, bar0, local, &script);
  if (status != Nv50ClockStatus::Ok) [[unlikely]] return status;
  const Nv50HwsqStatus ran = nv50_hwsq_run(chip, bar0, time, script);
  if (ran == Nv50HwsqStatus::DeviceLost) [[unlikely]] return Nv50ClockStatus::DeviceLost;
  return ran == Nv50HwsqStatus::Ok ? Nv50ClockStatus::Ok : Nv50ClockStatus::ScriptFailed;
}

}  // namespace hardware::nv_nv50
