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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint64_t kPowerWellPollUs = 10;
constexpr uint64_t kPhyPowerGoodTimeoutUs = 1000;

uint32_t well_field(uint32_t shift, WellState state) { return static_cast<uint32_t>(state) << shift; }

// Polls a Punit register until its two-bit field at `shift` holds `state`, through the sideband (500 us steps, 100 ms).
DisplayStatus wait_punit_field(const DisplayIo& io, uint32_t address, uint32_t shift, WellState state) {
  SidebandStatus failure = SidebandStatus::Ok;
  const uint32_t want = well_field(shift, state);
  const bool done = driver::IRegisterSpace::poll(io.time(), kPunitTimeoutUs, kPunitPollUs, [&] {
    uint32_t value = 0;
    failure = io.sideband()->iosf_read(iosf::kPunit, address, &value);
    return failure != SidebandStatus::Ok || (value & (3u << shift)) == want;
  });
  if (failure != SidebandStatus::Ok) [[unlikely]] return from_sideband(failure);
  if (!done) [[unlikely]] return DisplayStatus::Timeout;
  return DisplayStatus::Ok;
}

bool pll_running(const DisplayIo& io, uint8_t pipe) { return (io.read(reg::kDpll, pipe) & reg::kDpllVcoEnable) != 0; }

}  // namespace

// --- Haswell / Broadwell

bool hsw_power_well_enabled(const DisplayIo& io) { return (io.read(reg::kHswPwrWellCtl2) & kPowerWellState) != 0; }

DisplayStatus hsw_power_well_enable(const DisplayIo& io, IDisplayPowerHooks* hooks) {
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  (void)io.modify(reg::kHswPwrWellCtl2, 0, kPowerWellRequest);
  if (!io.wait(reg::kHswPwrWellCtl2, kPowerWellState, kPowerWellState, kPowerWellTimeoutUs, kPowerWellPollUs)) [[unlikely]] {
    (void)io.modify(reg::kHswPwrWellCtl2, kPowerWellRequest, 0);
    return DisplayStatus::Timeout;
  }
  if (hooks) hooks->power_well_2_enabled();
  rewrite_vga_disable(io);   // VGACNTRL is in the well and lost its value (section 7.3)
  return DisplayStatus::Ok;
}

DisplayStatus hsw_power_well_disable(const DisplayIo& io, IDisplayPowerHooks* hooks, bool* still_on) {
  if (still_on) *still_on = false;
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (hooks) hooks->power_well_2_disabling();
  (void)io.modify(reg::kHswPwrWellCtl2, kPowerWellRequest, 0);
  const bool other = ((io.read(reg::kHswPwrWellCtl1) | io.read(reg::kHswPwrWellCtl3) | io.read(reg::kHswPwrWellCtl4)) & kPowerWellRequest) != 0;
  if (other) {
    if (still_on) *still_on = true;   // another requester keeps it on: an ordinary outcome
    return DisplayStatus::Ok;
  }
  if (!io.wait(reg::kHswPwrWellCtl2, kPowerWellState, 0, kPowerWellTimeoutUs, kPowerWellPollUs)) [[unlikely]] return DisplayStatus::Timeout;
  return DisplayStatus::Ok;
}

DisplayStatus hsw_power_well_takeover(const DisplayIo& io, IDisplayPowerHooks* hooks) {
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if ((io.read(reg::kHswPwrWellCtl1) & kPowerWellRequest) == 0) return DisplayStatus::Ok;
  const DisplayStatus status = hsw_power_well_enable(io, hooks);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  (void)io.modify(reg::kHswPwrWellCtl1, kPowerWellRequest, 0);
  return DisplayStatus::Ok;
}

// --- Valleyview / Cherryview Punit

DisplayStatus punit_well_state(const DisplayIo& io, PunitWell well, WellState* state) {
  if (!is_vlv_or_chv(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  uint32_t value = 0;
  const SidebandStatus s = io.sideband()->iosf_read(iosf::kPunit, sb::address(sb::kPunitRegPwrgtStatus), &value);
  if (s != SidebandStatus::Ok) [[unlikely]] return from_sideband(s);
  *state = static_cast<WellState>((value >> (2 * static_cast<uint32_t>(well))) & 3u);
  return DisplayStatus::Ok;
}

DisplayStatus punit_set_well(const DisplayIo& io, PunitWell well, WellState state) {
  if (!is_vlv_or_chv(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (well == PunitWell::DpioCommonD && io.platform() != Platform::Cherryview) [[unlikely]] return DisplayStatus::InvalidArgument;
  WellState current = WellState::On;
  DisplayStatus status = punit_well_state(io, well, &current);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  const uint32_t shift = 2 * static_cast<uint32_t>(well);
  // Nothing to do only when both the request and the state already match: after a failed transition the status may still show the old
  // state while the control field holds the request that did not complete, and that request must be withdrawn.
  if (current == state) {
    uint32_t control = 0;
    const SidebandStatus r = io.sideband()->iosf_read(iosf::kPunit, sb::address(sb::kPunitRegPwrgtCtrl), &control);
    if (r != SidebandStatus::Ok) [[unlikely]] return from_sideband(r);
    if ((control & (3u << shift)) == well_field(shift, state)) return DisplayStatus::Ok;
  }
  const SidebandStatus s = io.sideband()->iosf_update(iosf::kPunit, sb::address(sb::kPunitRegPwrgtCtrl), 3u << shift, well_field(shift, state));
  if (s != SidebandStatus::Ok) [[unlikely]] return from_sideband(s);
  return wait_punit_field(io, sb::address(sb::kPunitRegPwrgtStatus), shift, state);
}

DisplayStatus chv_set_pipe_well(const DisplayIo& io, uint8_t pipe, WellState state) {
  if (io.platform() != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe > 2) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  const uint32_t address = sb::address(sb::kPunitRegDspsspm);
  const uint32_t control_shift = 2u * pipe, status_shift = 2u * pipe + 16u;
  uint32_t value = 0;
  SidebandStatus s = io.sideband()->iosf_read(iosf::kPunit, address, &value);
  if (s != SidebandStatus::Ok) [[unlikely]] return from_sideband(s);
  if ((value & (3u << control_shift | 3u << status_shift)) == (well_field(control_shift, state) | well_field(status_shift, state))) {
    return DisplayStatus::Ok;   // request and state already match
  }
  s = io.sideband()->iosf_update(iosf::kPunit, address, 3u << control_shift, well_field(control_shift, state));
  if (s != SidebandStatus::Ok) [[unlikely]] return from_sideband(s);
  return wait_punit_field(io, address, status_shift, state);
}

void vlv_display_well_init(const DisplayIo& io, IDisplayPowerHooks* hooks, IVgaPorts* ports, uint32_t rawclk_mhz) {
  // 1. Reference clocks of every pipe's PLL.
  for (uint8_t pipe = 0; pipe < io.map().pipes(); ++pipe) {
    const uint32_t bits = reg::kDpllRefClkEnableVlv | reg::kDpllVgaModeDis | (pipe != 0 ? reg::kDpllIntegratedCriClkVlv : 0u);
    (void)io.modify(reg::kDpll, 0, bits, pipe);
  }
  // 2. Clock gating (DPOUNIT kept as found: a DSI pipe left running by the firmware hangs if it is cleared), arbiter, raw clock.
  const uint32_t gate = io.read(reg::kVlvDspclkGateD);
  io.write(reg::kVlvDspclkGateD, reg::kVrhunitClockGateDisable | (gate & reg::kDpounitClockGateDisable));
  io.write(reg::kMiArbVlv, reg::kMiArbDisplayTrickleFeedDisableVlv);
  io.write(reg::kCbr1Vlv, 0);
  io.write(reg::kRawclkFreqVlv, rawclk_mhz);
  // 3. VGA off, both panel power sequencers unlocked; interrupts and hotplug through the hooks.
  (void)disable_vga_plane(io, ports, nullptr);
  for (uint32_t pps = 0; pps < 2; ++pps) io.write(reg::kPpControl, pp_control_write_value(false, io.read(reg::kPpControl, pps)), pps);
  if (hooks) hooks->display_well_enabled();
}

DisplayStatus vlv_display_well_enable(const DisplayIo& io, IDisplayPowerHooks* hooks, IVgaPorts* ports, uint32_t rawclk_mhz) {
  const Platform p = io.platform();
  if (!is_vlv_or_chv(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  const DisplayStatus status = p == Platform::Cherryview ? chv_set_pipe_well(io, 0, WellState::On) : punit_set_well(io, PunitWell::Display, WellState::On);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)(p == Platform::Cherryview ? chv_set_pipe_well(io, 0, WellState::PowerGated) : punit_set_well(io, PunitWell::Display, WellState::PowerGated));
    return status;
  }
  vlv_display_well_init(io, hooks, ports, rawclk_mhz);
  return DisplayStatus::Ok;
}

DisplayStatus vlv_display_well_disable(const DisplayIo& io, IDisplayPowerHooks* hooks) {
  const Platform p = io.platform();
  if (!is_vlv_or_chv(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (hooks) hooks->display_well_disabling();
  return p == Platform::Cherryview ? chv_set_pipe_well(io, 0, WellState::PowerGated) : punit_set_well(io, PunitWell::Display, WellState::PowerGated);
}

DisplayStatus vlv_dpio_common_enable(const DisplayIo& io) {
  if (io.platform() != Platform::Valleyview) [[unlikely]] return DisplayStatus::WrongPlatform;
  const DisplayStatus status = punit_set_well(io, PunitWell::DpioCommonBc, WellState::On);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)punit_set_well(io, PunitWell::DpioCommonBc, WellState::PowerGated);
    return status;
  }
  (void)io.modify(reg::kDpioCtl, 0, reg::kDpioCmnrst);
  return DisplayStatus::Ok;
}

DisplayStatus vlv_dpio_common_disable(const DisplayIo& io) {
  if (io.platform() != Platform::Valleyview) [[unlikely]] return DisplayStatus::WrongPlatform;
  for (uint8_t pipe = 0; pipe < io.map().pipes(); ++pipe) {
    if (pll_running(io, pipe)) [[unlikely]] return DisplayStatus::WrongState;
  }
  (void)io.modify(reg::kDpioCtl, reg::kDpioCmnrst, 0);
  return punit_set_well(io, PunitWell::DpioCommonBc, WellState::PowerGated);
}

// --- Cherryview PHYs

void ChvPhyControl::set_common_lane_reset_deasserted(uint8_t phy, bool deasserted) {
  const uint32_t bit = 1u << (phy & 1u);
  value_ = deasserted ? value_ | bit : value_ & ~bit;
}

void ChvPhyControl::override_lanes(uint8_t phy, uint8_t channel, uint8_t off_mask) {
  const uint32_t mask_shift = 8u * (phy & 1u) + 4u * (channel & 1u) + 11u;
  const uint32_t enable = 1u << (2u * (phy & 1u) + (channel & 1u) + 27u);
  value_ = (value_ & ~(0xFu << mask_shift)) | (uint32_t{off_mask & 0xFu} << mask_shift) | enable;
}

void ChvPhyControl::release_lanes(uint8_t phy, uint8_t channel) {
  value_ &= ~(1u << (2u * (phy & 1u) + (channel & 1u) + 27u));
}

void ChvPhyControl::set_ldo_delay(uint8_t phy, uint8_t delay) {
  const uint32_t shift = 2u * (phy & 1u) + 23u;
  value_ = (value_ & ~(3u << shift)) | (uint32_t{delay & 3u} << shift);
}

void ChvPhyControl::set_power_mode(uint8_t phy, uint8_t channel, uint8_t mode) {
  const uint32_t shift = 6u * (phy & 1u) + 3u * (channel & 1u) + 2u;
  value_ = (value_ & ~(7u << shift)) | (uint32_t{mode & 7u} << shift);
}

void ChvPhyControl::write(const DisplayIo& io) const { io.write(reg::kDisplayPhyControl, value_); }

namespace {

PunitWell chv_phy_well(uint8_t phy) { return phy == 0 ? PunitWell::DpioCommonBc : PunitWell::DpioCommonD; }
uint32_t chv_phy_power_good(uint8_t phy) { return phy == 0 ? 1u << 31 : 1u << 30; }
IosfUnit chv_phy_unit(uint8_t phy) { return phy == 0 ? iosf::kDpio : iosf::kDpio2; }

}  // namespace

DisplayStatus chv_phy_common_enable(const DisplayIo& io, uint8_t phy, ChvPhyControl& control) {
  if (io.platform() != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (phy > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  // 1.
  io.delay_us(1);
  DisplayStatus status = punit_set_well(io, chv_phy_well(phy), WellState::On);
  // 2.
  if (status == DisplayStatus::Ok &&
      !io.wait(reg::kDisplayPhyStatus, chv_phy_power_good(phy), chv_phy_power_good(phy), kPhyPowerGoodTimeoutUs, kPowerWellPollUs)) [[unlikely]] {
    status = DisplayStatus::Timeout;
  }
  // 3. and 4.
  if (status == DisplayStatus::Ok) {
    Sideband& sb = *io.sideband();
    const IosfUnit unit = chv_phy_unit(phy);
    SidebandStatus s = sb.iosf_update(unit, sb::address(sb::kChvCmnDw28),
                                      sb::kDpioDynpwrdownenCh0 | sb::kDpioCl1powerdownen | sb::kDpioSusClkConfigMask.mask(),
                                      sb::kDpioDynpwrdownenCh0 | sb::kDpioCl1powerdownen | sb::kDpioSusClkConfigGateClkreq);
    if (s == SidebandStatus::Ok) {
      s = phy == 0 ? sb.iosf_update(unit, sb::address(sb::kChvCmnDw6Ch1), sb::kDpioDynpwrdownenCh1, sb::kDpioDynpwrdownenCh1)
                   : sb.iosf_update(unit, sb::address(sb::kChvCmnDw30), sb::kDpioCl2LdofusePwrenb, sb::kDpioCl2LdofusePwrenb);
    }
    status = from_sideband(s);
  }
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)punit_set_well(io, chv_phy_well(phy), WellState::PowerGated);
    return status;
  }
  // 5.
  control.set_common_lane_reset_deasserted(phy, true);
  control.write(io);
  return DisplayStatus::Ok;
}

DisplayStatus chv_phy_common_disable(const DisplayIo& io, uint8_t phy, ChvPhyControl& control) {
  if (io.platform() != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (phy > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  // PHY0 holds the PLLs of pipes A and B, PHY1 that of pipe C.
  const bool busy = phy == 0 ? (pll_running(io, 0) || pll_running(io, 1)) : pll_running(io, 2);
  if (busy) [[unlikely]] return DisplayStatus::WrongState;
  control.set_common_lane_reset_deasserted(phy, false);
  control.write(io);
  return punit_set_well(io, chv_phy_well(phy), WellState::PowerGated);
}

}  // namespace hardware::intel_display_legacy
