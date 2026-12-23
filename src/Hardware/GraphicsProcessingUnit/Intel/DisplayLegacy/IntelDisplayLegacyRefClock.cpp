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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRefClock.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint64_t kDrefStepUs = 200;
constexpr uint64_t kPathAltUs = 24;        // after SSCCTL enable with PATHALT
constexpr uint64_t kPathAltDisableUs = 32; // before SSCCTL disable
constexpr uint64_t kMphyResetTimeoutUs = 100;

bool is_lpt(const DisplayIo& io) { return io.chip().pch == Pch::LynxPointH || io.chip().pch == Pch::LynxPointLp; }
bool is_lpt_lp(const DisplayIo& io) { return io.chip().pch == Pch::LynxPointLp; }

}  // namespace

// --- PCH_DREF_CONTROL

uint32_t compute_dref_control(Pch pch, const DrefInputs& in, uint32_t current) {
  const uint32_t nonspread_mask = reg::kDrefNonspreadSourceMask.mask();
  const uint32_t ssc_mask = reg::kDrefSscSourceMask.mask();
  const uint32_t cpu_mask = reg::kDrefCpuSourceOutputMask.mask();
  uint32_t value = current & ~(nonspread_mask | ssc_mask | cpu_mask | reg::kDrefSsc1Enable);
  const bool ck505 = pch == Pch::IbexPeak && in.ck505;
  value |= ck505 ? reg::kDrefNonspreadCk505Enable : reg::kDrefNonspreadSourceEnable;
  const bool can_ssc = pch == Pch::CougarPoint || ck505;   // IBX spreads only with the CK505 chip
  if (in.has_panel) {
    const bool ssc = in.panel_uses_ssc && can_ssc;
    value |= reg::kDrefSscSourceEnable;
    if (ssc) value |= reg::kDrefSsc1Enable;
    if (in.has_cpu_edp) value |= ssc ? reg::kDrefCpuSourceOutputDownspread : reg::kDrefCpuSourceOutputNonspread;
    else value |= reg::kDrefCpuSourceOutputDisable;
  } else if (in.pll_uses_ssc) {
    value |= reg::kDrefSscSourceEnable | reg::kDrefSsc1Enable | reg::kDrefCpuSourceOutputDisable;
  } else {
    value |= reg::kDrefSscSourceDisable | reg::kDrefCpuSourceOutputDisable;
  }
  return value;
}

bool pch_plls_use_ssc(const DisplayIo& io) {
  bool uses = false;
  for (uint32_t pll = 0; pll < 2; ++pll) {
    const uint32_t dpll = io.read(reg::kPchDpll, pll);
    uses |= (dpll & reg::kDpllVcoEnable) != 0 && (dpll & reg::kPllRefInputMask.mask()) == reg::kPllbRefInputSpreadspectrumin;
  }
  return uses;
}

DisplayStatus program_dref_control(const DisplayIo& io, DrefInputs inputs, bool read_plls) {
  const Pch pch = io.chip().pch;
  if (pch != Pch::IbexPeak && pch != Pch::CougarPoint) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (read_plls) inputs.pll_uses_ssc = pch_plls_use_ssc(io);
  const uint32_t current = io.read(reg::kPchDrefControl);
  const uint32_t final_value = compute_dref_control(pch, inputs, current);
  if (final_value == current) return DisplayStatus::Ok;
  // First step: with a panel the sources (non-spread, SSC, SSC1), without one the CPU output (off) and the non-spread source.
  const uint32_t first_fields = inputs.has_panel
                                    ? reg::kDrefNonspreadSourceMask.mask() | reg::kDrefSscSourceMask.mask() | reg::kDrefSsc1Enable
                                    : reg::kDrefCpuSourceOutputMask.mask() | reg::kDrefNonspreadSourceMask.mask();
  const uint32_t first = (current & ~first_fields) | (final_value & first_fields);
  io.write(reg::kPchDrefControl, first);
  io.post(reg::kPchDrefControl);
  io.delay_us(kDrefStepUs);
  // Second step: the CPU output with a panel; without one the SSC source and SSC1 (off unless a PLL uses them).
  if (final_value != first) {
    io.write(reg::kPchDrefControl, final_value);
    io.post(reg::kPchDrefControl);
    io.delay_us(kDrefStepUs);
  }
  return DisplayStatus::Ok;
}

// --- Lynx Point

bool lpt_cpu_plls_use_pch_ssc(const DisplayIo& io) {
  const Platform p = io.platform();
  const bool cpu_ssc = (io.read(reg::kFuseStrap) & reg::kHswCpuSscEnable) != 0;
  const bool muxed_is_pch = !cpu_ssc;   // the muxed SSC reference is the PCH's unless the CPU makes its own
  const uint32_t spll = io.read(reg::kSpllCtl);
  bool uses = false;
  if (spll & reg::kSpllPllEnable) {
    const uint32_t ref = spll & reg::kSpllRefMask.mask();
    uses |= (ref == reg::kSpllRefMuxedSsc && muxed_is_pch) || (p == Platform::Broadwell && ref == reg::kSpllRefPchSscBdw);
  }
  const bool wrpll_muxed = p == Platform::Broadwell || (p == Platform::Haswell && io.chip().ult);
  for (uint32_t pll = 0; pll < 2; ++pll) {
    const uint32_t wrpll = io.read(reg::kWrpllCtl, pll);
    if ((wrpll & reg::kWrpllPllEnable) == 0) continue;
    const uint32_t ref = wrpll & reg::kWrpllRefMask.mask();
    uses |= ref == reg::kWrpllRefPchSsc || (wrpll_muxed && ref == reg::kWrpllRefMuxedSscBdw && muxed_is_pch);
  }
  return uses;
}

DisplayStatus lpt_program_fdi_mphy(const DisplayIo& io) {
  if (io.chip().pch != Pch::LynxPointH) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  // 1. Reset the mPHY sideband.
  (void)io.modify(reg::kSouthChicken2, 0, reg::kFdiMphyIosfsbResetCtl);
  if (!io.wait(reg::kSouthChicken2, reg::kFdiMphyIosfsbResetStatus, reg::kFdiMphyIosfsbResetStatus, kMphyResetTimeoutUs, 5)) [[unlikely]] {
    (void)io.modify(reg::kSouthChicken2, reg::kFdiMphyIosfsbResetCtl, 0);
    return DisplayStatus::Timeout;
  }
  (void)io.modify(reg::kSouthChicken2, reg::kFdiMphyIosfsbResetCtl, 0);
  if (!io.wait(reg::kSouthChicken2, reg::kFdiMphyIosfsbResetStatus, 0, kMphyResetTimeoutUs, 5)) [[unlikely]] return DisplayStatus::Timeout;
  // 2. The table of section 7.4: (register, mask, bits).
  struct Change {
    uint16_t offset;
    uint32_t mask, bits;
  };
  static constexpr Change kChanges[] = {
      {0x8008, 0xFF000000u, 0x12u << 24},
      {0x2008, 1u << 11, 1u << 11},
      {0x2108, 1u << 11, 1u << 11},
      {0x206C, (1u << 24) | (1u << 21) | (1u << 18), (1u << 24) | (1u << 21) | (1u << 18)},
      {0x216C, (1u << 24) | (1u << 21) | (1u << 18), (1u << 24) | (1u << 21) | (1u << 18)},
      {0x2080, 0x7u << 13, 5u << 13},
      {0x2180, 0x7u << 13, 5u << 13},
      {0x208C, 0xFFu, 0x1Cu},
      {0x218C, 0xFFu, 0x1Cu},
      {0x2098, 0xFFu << 16, 0x1Cu << 16},
      {0x2198, 0xFFu << 16, 0x1Cu << 16},
      {0x20C4, 1u << 27, 1u << 27},
      {0x21C4, 1u << 27, 1u << 27},
      {0x20EC, 0xFu << 28, 4u << 28},
      {0x21EC, 0xFu << 28, 4u << 28},
  };
  for (const Change& change : kChanges) {
    const SidebandStatus status = io.sideband()->sbi_update(sbi::Destination::Mphy, change.offset, change.mask, change.bits);
    if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
  }
  return DisplayStatus::Ok;
}

DisplayStatus lpt_clkout_dp_enable(const DisplayIo& io, bool with_spread, bool with_fdi) {
  if (!is_lpt(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if ((with_fdi && !with_spread) || (with_fdi && is_lpt_lp(io))) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  Sideband& sb = *io.sideband();
  // 1.
  SidebandStatus s = sb.sbi_update(sbi::Destination::Iclk, iclk::kSscCtl, iclk::kSscCtlDisable | iclk::kSscCtlPathAlt, iclk::kSscCtlPathAlt);
  if (s != SidebandStatus::Ok) [[unlikely]] return from_sideband(s);
  io.delay_us(kPathAltUs);
  // 2.
  if (with_spread) {
    s = sb.sbi_update(sbi::Destination::Iclk, iclk::kSscCtl, iclk::kSscCtlPathAlt, 0);
    if (s != SidebandStatus::Ok) [[unlikely]] return from_sideband(s);
    if (with_fdi) {
      const DisplayStatus mphy = lpt_program_fdi_mphy(io);
      if (mphy != DisplayStatus::Ok) [[unlikely]] return mphy;
    }
  }
  // 3.
  const uint16_t buffer = is_lpt_lp(io) ? iclk::kGen0 : iclk::kDbuff0;
  return from_sideband(sb.sbi_update(sbi::Destination::Iclk, buffer, iclk::kGen0BuffEnableDisable, iclk::kGen0BuffEnableDisable));
}

DisplayStatus lpt_clkout_dp_disable(const DisplayIo& io) {
  if (!is_lpt(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  Sideband& sb = *io.sideband();
  const uint16_t buffer = is_lpt_lp(io) ? iclk::kGen0 : iclk::kDbuff0;
  SidebandStatus s = sb.sbi_update(sbi::Destination::Iclk, buffer, iclk::kGen0BuffEnableDisable, 0);
  uint32_t control = 0;
  if (s == SidebandStatus::Ok) s = sb.sbi_read(sbi::Destination::Iclk, iclk::kSscCtl, &control);
  if (s != SidebandStatus::Ok) [[unlikely]] return from_sideband(s);
  if (control & iclk::kSscCtlDisable) return DisplayStatus::Ok;
  if ((control & iclk::kSscCtlPathAlt) == 0) {
    control |= iclk::kSscCtlPathAlt;
    s = sb.sbi_write(sbi::Destination::Iclk, iclk::kSscCtl, control);
    if (s != SidebandStatus::Ok) [[unlikely]] return from_sideband(s);
    io.delay_us(kPathAltDisableUs);
  }
  return from_sideband(sb.sbi_write(sbi::Destination::Iclk, iclk::kSscCtl, control | iclk::kSscCtlDisable));
}

Optional<uint16_t> lpt_bend_divintphase(int32_t steps) {
  static constexpr uint16_t kValues[11] = {0x3B23, 0x3C23, 0x3D23, 0x3E23, 0x3F23, 0x0025, 0x0125, 0x0225, 0x0325, 0x0425, 0x0525};
  if (steps < -50 || steps > 50 || steps % 5 != 0) [[unlikely]] return {};
  return kValues[(50 - steps) / 10];
}

DisplayStatus lpt_bend_clkout_dp(const DisplayIo& io, int32_t steps) {
  if (!is_lpt(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<uint16_t> divintphase = lpt_bend_divintphase(steps);
  if (!divintphase.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  Sideband& sb = *io.sideband();
  const bool odd = steps % 10 != 0;   // an odd multiple of 5
  SidebandStatus s = sb.sbi_write(sbi::Destination::Iclk, iclk::kSscDithPhase, odd ? iclk::kDithPhaseOdd : 0u);
  if (s == SidebandStatus::Ok) s = sb.sbi_update(sbi::Destination::Iclk, iclk::kSscDivIntPhase, 0xFFFFu, divintphase.value());
  return from_sideband(s);
}

DisplayStatus lpt_update_pch_refclk(const DisplayIo& io, bool vga_present) {
  if (!is_lpt(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (lpt_cpu_plls_use_pch_ssc(io)) return DisplayStatus::Ok;   // a CPU PLL runs from it: leave it alone
  if (!vga_present) return lpt_clkout_dp_disable(io);
  const DisplayStatus bent = lpt_bend_clkout_dp(io, 0);
  if (bent != DisplayStatus::Ok) [[unlikely]] return bent;
  return lpt_clkout_dp_enable(io, true, !is_lpt_lp(io));
}

DisplayStatus lpt_lcpll_prepare(const DisplayIo& io) {
  if (!is_lpt(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (is_lpt_lp(io)) (void)io.modify(reg::kSouthDspclkGateD, reg::kPchLpPartitionLevelDisable, 0);
  return lpt_clkout_dp_disable(io);
}

}  // namespace hardware::intel_display_legacy
