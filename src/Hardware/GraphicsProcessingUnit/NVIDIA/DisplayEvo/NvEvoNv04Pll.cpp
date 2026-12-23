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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Pll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

namespace {

constexpr uint32_t kPowerCtrl1 = 0x001584;   // a 4-bit field per PRAMDAC PLL, 1 while it changes (NV30NV40.md "Writing a PLL")
constexpr uint32_t kCurieClockSource = 0x00c040;
constexpr uint32_t kKeepHigh = 0xfff80000u;   // the first register's bits above log2P

constexpr bool is_pixel(NvEvoNv04PllId id) { return id == NvEvoNv04PllId::Vpll1 || id == NvEvoNv04PllId::Vpll2; }

// The POWERCTRL_1 field shift of a PLL, or -1 when the chip has none for it.
int power_shift(const NvEvoNv04Config& config, NvEvoNv04PllId id) {
  const uint32_t cs = config.chipset;
  if (cs < 0x17 || cs == 0x1a || cs == 0x20) return -1;
  if (is_pixel(id) && (cs < 0x32 || cs > 0x34)) return -1;
  constexpr int kShift[4] = {0, 4, 8, 12};
  return kShift[static_cast<uint32_t>(id) & 3u];
}

// The Curie 0x00c040 bits cleared while a high-register PLL changes.
constexpr uint32_t curie_source_mask(NvEvoNv04PllId id) {
  constexpr uint32_t kMask[4] = {0x3u << 20, 0x3u << 22, 0x3u << 16, 0x3u << 18};
  return kMask[static_cast<uint32_t>(id) & 3u];
}

}  // namespace

NvEvoNv04PllRegisters nv_evo_nv04_pll_read(driver::IRegisterSpace& bar0, const NvEvoNv04Config& config, NvEvoNv04PllId id) {
  NvEvoNv04PllRegisters regs;
  regs.coeff = bar0.read32(nv_evo_nv04_pll_register(id));
  if (config.pll == NvEvoNv04PllForm::TwoRegister) regs.coeff_b = bar0.read32(nv_evo_nv04_pll_register_b(id));
  if (nv_evo_nv04_has_580(config)) regs.r580 = bar0.read32(nv04::k580);
  return regs;
}

NvEvoNv04PllCoeffs nv_evo_nv04_pll_decode(const NvEvoNv04Config& config, NvEvoNv04PllId id, const NvEvoNv04PllRegisters& regs) {
  const uint32_t v = regs.coeff;
  NvEvoNv04PllCoeffs c;
  c.m1 = static_cast<uint8_t>(v);
  c.n1 = static_cast<uint8_t>(v >> 8);
  c.log2p = static_cast<uint8_t>((v >> 16) & 7u);
  const bool forced_single = nv_evo_nv04_has_580(config) && (regs.r580 & nv_evo_nv04_pll_single_flag(id)) != 0;
  switch (config.pll) {
    case NvEvoNv04PllForm::Single: break;
    case NvEvoNv04PllForm::Folded:
      c.m1 = static_cast<uint8_t>(v & 0xfu);
      if ((v & 0x80u) != 0) {
        c.m2 = static_cast<uint8_t>((v >> 4) & 7u);
        c.n2 = static_cast<uint8_t>(((v >> 21) & 0x18u) | ((v >> 19) & 7u));
        c.two_stage = true;
      }
      break;
    case NvEvoNv04PllForm::TwoRegister:
      if ((regs.coeff_b & 0x80000000u) != 0 && !forced_single) {
        c.m2 = static_cast<uint8_t>(regs.coeff_b);
        c.n2 = static_cast<uint8_t>(regs.coeff_b >> 8);
        c.two_stage = true;
      }
      break;
  }
  return c;
}

uint32_t nv_evo_nv04_pll_khz(const NvEvoNv04PllCoeffs& c, uint32_t refclk_khz) {
  if (c.m1 == 0 || c.m2 == 0) return 0;
  const uint64_t f = uint64_t{refclk_khz} * c.n1 * c.n2 / (uint64_t{c.m1} * c.m2);
  return static_cast<uint32_t>(f >> c.log2p);
}

NvEvoStatus nv_evo_nv04_pll_encode(const NvEvoNv04Config& config, NvEvoNv04PllId id, const NvEvoNv04PllCoeffs& c, const NvEvoNv04PllRegisters& old,
                                   NvEvoNv04PllRegisters& out) {
  if (c.log2p > 7) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool second = c.two_stage && c.n2 != c.m2;
  NvEvoNv04PllRegisters r = old;
  r.coeff = (old.coeff & kKeepHigh) | uint32_t{c.log2p} << 16 | uint32_t{c.n1} << 8 | c.m1;
  switch (config.pll) {
    case NvEvoNv04PllForm::Single:
      if (second) [[unlikely]] return NvEvoStatus::BadArgument;
      break;
    case NvEvoNv04PllForm::Folded:
      if (c.m1 > 0xf) [[unlikely]] return NvEvoStatus::BadArgument;
      if (second) {
        if (c.m2 > 7 || c.n2 > 0x1f) [[unlikely]] return NvEvoStatus::BadArgument;
        r.coeff = (r.coeff & 0xfcc7ffffu) | (uint32_t{c.n2} & 0x18u) << 21 | (uint32_t{c.n2} & 7u) << 19 | 0x80u | (uint32_t{c.m2} & 7u) << 4;
      }
      break;
    case NvEvoNv04PllForm::TwoRegister: {
      const uint32_t flag = nv_evo_nv04_pll_single_flag(id);
      const uint8_t n2 = second ? c.n2 : 1, m2 = second ? c.m2 : 1;
      r.coeff_b = (old.coeff_b & 0x7fff0000u) | 0x80000000u | uint32_t{n2} << 8 | m2;
      if (config.chipset > 0x40 && flag != 0) {
        // Curie pixel PLLs: 0x680580 holds the one-stage flag, and a one-stage setting ORs 0x11f into the second register.
        r.r580 = second ? old.r580 & ~flag : old.r580 | flag;
        if (!second) r.coeff_b |= 0x11fu;
      }
      break;
    }
  }
  out = r;
  return NvEvoStatus::Ok;
}

void nv_evo_nv04_pll_write(driver::IRegisterSpace& bar0, const NvEvoNv04Config& config, NvEvoNv04PllId id, const NvEvoNv04PllRegisters& regs) {
  const NvEvoNv04PllRegisters now = nv_evo_nv04_pll_read(bar0, config, id);
  const bool two = config.pll == NvEvoNv04PllForm::TwoRegister;
  const bool has580 = nv_evo_nv04_has_580(config);
  const bool same580 = !has580 || now.r580 == regs.r580;
  if (now.coeff == regs.coeff && (!two || now.coeff_b == regs.coeff_b) && same580) return;
  const int shift = power_shift(config, id);
  uint32_t power = 0, source = 0;
  if (shift >= 0) {
    power = bar0.read32(kPowerCtrl1);
    bar0.write32(kPowerCtrl1, (power & ~(0xfu << shift)) | (1u << shift));
  }
  if (config.nv40()) {
    source = bar0.read32(kCurieClockSource);
    bar0.write32(kCurieClockSource, source & ~curie_source_mask(id));
  }
  if (!same580) bar0.write32(nv04::k580, regs.r580);
  if (two) bar0.write32(nv_evo_nv04_pll_register_b(id), regs.coeff_b);
  bar0.write32(nv_evo_nv04_pll_register(id), regs.coeff);
  if (shift >= 0) bar0.write32(kPowerCtrl1, power);
  if (config.nv40()) bar0.write32(kCurieClockSource, source);
}

uint32_t nv_evo_nv04_crystal_khz(driver::IRegisterSpace& bar0) {
  constexpr uint32_t kByStrap[4] = {13500, 14318, 27000, 25000};   // index: bit 22 << 1 | bit 6
  const uint32_t strap = bar0.read32(nv04::kPextdevBoot0);
  return kByStrap[((strap >> 21) & 2u) | ((strap >> 6) & 1u)];
}

uint32_t nv_evo_nv04_refclk_khz(NvEvoNv04Vga& vga, NvEvoNv04PllId id, uint32_t limits_refclk_khz) {
  if (vga.config().chipset == 0x4e && is_pixel(id)) {
    const uint32_t bit = id == NvEvoNv04PllId::Vpll1 ? 0x20u : 0x80u;
    if ((vga.bar0().read32(nv04::kSelClk) & bit) != 0) return vga.crtc(0, nv04::cr::kRevision) < 0xa3 ? 200000u : 25000u;
  }
  return limits_refclk_khz != 0 ? limits_refclk_khz : nv_evo_nv04_crystal_khz(vga.bar0());
}

uint32_t nv_evo_nv04_pll_select(const NvEvoNv04Config& config, uint32_t current, uint32_t head) {
  using namespace nv04::pll_select;
  uint32_t v = current & (kVpll | kVclkRatio | kVpll2Source | kVclk2Ratio | kTvMask);
  if (config.nv40()) v |= kUseVpll2;
  if (config.chipset < 0x41) v |= kMpll | kNvpll;
  v |= head == 0 ? kVpll | kVclkRatio : kVpll2Source | kVclk2Ratio;
  return v;
}

bool nv_evo_nv04_pll_in_limits(const NvEvoNv04PllCoeffs& c, const NvEvoPllLimits& l) {
  const bool m = c.m1 >= l.m1_min && c.m1 <= l.m1_max;
  const bool n = c.n1 >= l.n1_min && c.n1 <= l.n1_max;
  const bool p = c.log2p >= l.log2p_min && c.log2p <= l.log2p_max;
  return m & n & p;
}

NvEvoStatus nv_evo_nv11_vpll_check(NvEvoNv04Vga& vga, const INvEvoBios& bios) {
  const NvEvoNv04Config& config = vga.config();
  if (config.chipset != 0x11) return NvEvoStatus::Ok;
  for (uint32_t head = 0; head < config.heads; ++head) {
    const NvEvoNv04PllId id = head == 0 ? NvEvoNv04PllId::Vpll1 : NvEvoNv04PllId::Vpll2;
    NvEvoPllLimits limits;
    if (!bios.vpll_limits(head, limits)) [[unlikely]] return NvEvoStatus::NotFound;
    const NvEvoNv04PllRegisters regs = nv_evo_nv04_pll_read(vga.bar0(), config, id);
    const NvEvoNv04PllCoeffs now = nv_evo_nv04_pll_decode(config, id, regs);
    if (nv_evo_nv04_pll_in_limits(now, limits)) continue;
    NvEvoNv04PllCoeffs lowest;
    lowest.m1 = limits.m1_max;
    lowest.n1 = limits.n1_min;
    lowest.log2p = limits.log2p_max;
    NvEvoNv04PllRegisters out;
    if (nv_evo_nv04_pll_encode(config, id, lowest, regs, out) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
    nv_evo_nv04_pll_write(vga.bar0(), config, id, out);
  }
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
