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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Power.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyClocks.hpp"

namespace hardware::amd_r300 {

using namespace power_reg;
using amd_radeon::AtomArgs;
using amd_radeon::AtomCall;
using amd_radeon::DynpmAction;

namespace {

bool legacy_gating_family(const AmdR300Chip& chip) {
  switch (chip.family()) {
    case Family::R300: case Family::R350: case Family::RV350: case Family::RV380: case Family::RS400: case Family::RS480: return true;
    default: return false;
  }
}

bool lane_family(const AmdR300Chip& chip) {
  // PowerAgp 1: the rv370 callbacks on the R300 group, the R400 group and the R500 group; none on the IGPs.
  const Group group = chip.group();
  return group == Group::R300 || group == Group::R400 || group == Group::Rv515 || group == Group::R520;
}

void delay_ms(AmdR300Access& access, uint32_t ms) { access.time().delay_us(uint64_t{ms} * 1000); }

// 4.1 step 1 and 4.2 step 1: the voltage GPIO.
bool voltage_gpio(AmdR300Access& access, const PmState& state) {
  const PmVoltage& v = state.voltage;
  if (v.kind != PmVoltageKind::Gpio || !v.gpio_valid) return false;
  const bool drop = (state.misc & pm_misc_bits::kVoltageDropSupport) != 0;
  // Set the bit for (drop and active-high) or (no drop and active-low).
  const bool set = drop == v.active_high;
  const uint32_t old = access.read(v.gpio_reg);
  access.write(v.gpio_reg, set ? (old | v.gpio_mask) : (old & ~v.gpio_mask));
  if (v.delay_us != 0) access.time().delay_us(v.delay_us);
  return true;
}

AtomCall set_vddc(amd_radeon::IAmdRadeonAtomRunner* atom, uint16_t id) {
  if (!atom) [[unlikely]] return AtomCall::NoTable;
  uint8_t frev = 0, crev = 0;
  if (!atom->table_revision(amd_radeon::atom::cmd::kSetVoltage, &frev, &crev)) [[unlikely]] return AtomCall::NoTable;
  AtomArgs args(12);   // SET_VOLTAGE_PS_ALLOCATION
  args.put8(0, amd_radeon::atom::def::kSetVoltageTypeAsicVddc);
  if (frev == 1 && crev == 1) {
    // SET_VOLTAGE_PARAMETERS: the voltage index byte, for all sources.
    if (id > 0xFF) [[unlikely]] return AtomCall::BadArgument;
    args.put8(1, amd_radeon::atom::def::kSetAsicVoltageModeAllSource);
    args.put8(2, id);
  } else if (frev == 1 && (crev == 2 || crev == 3)) {
    // SET_VOLTAGE_PARAMETERS_V2 / V1_3: a 16-bit level.
    args.put8(1, amd_radeon::atom::def::kSetAsicVoltageModeSetVoltage);
    args.put16(2, id);
  } else [[unlikely]] {
    return AtomCall::UnknownRevision;
  }
  return atom->run(amd_radeon::atom::cmd::kSetVoltage, args);
}

bool lanes_step(AmdR300Access& access, const PmState& next, const PmState& current, PmMiscResult* result) {
  const AmdR300Chip& chip = access.chip();
  if (!lane_family(chip) || chip.igp() || chip.bus_type() != BusType::Pcie) return true;
  if (next.pcie_lanes == current.pcie_lanes) return true;
  result->lanes_changed = true;
  return pm_set_pcie_lanes(access, next.pcie_lanes, &result->lanes_wait);
}

bool misc_legacy(AmdR300Access& access, const PmState& next, const PmState& current, PmMiscResult* result) {
  result->voltage_written = voltage_gpio(access, next);
  const uint32_t misc = next.misc;
  uint32_t sclk = access.pll_read(kPllSclkCntl);
  uint32_t sclk2 = access.pll_read(kPllSclkCntl2);
  uint32_t more = access.pll_read(kPllSclkMoreCntl);
  sclk2 &= ~kReducedSpeedSclkSelMask;
  more &= ~kVoltageDelaySelMask;
  if (misc & pm_misc_bits::kReducedSpeedSclkEn) {
    more |= kReducedSpeedSclkEn;
    sclk2 = (misc & pm_misc_bits::kDynClk3dIdle) ? (sclk2 | kReducedSpeedSclkMode) : (sclk2 & ~kReducedSpeedSclkMode);
    // REDUCED_SPEED_SCLK_SEL: 0 for divide-by-2, 2 for divide-by-4, 0 when neither is set.
    const uint32_t select = (misc & pm_misc_bits::kDividerBy2) ? 0u : (misc & pm_misc_bits::kDividerBy4) ? 2u : 0u;
    sclk2 |= select << kReducedSpeedSclkSelShift;
  } else {
    more &= ~kReducedSpeedSclkEn;
  }
  if (misc & pm_misc_bits::kDynamicVoltageEn) {
    more |= kIoCgVoltageDrop;
    const uint32_t delay = next.voltage.delay_us;
    if (delay != 0) {
      more |= kVoltageDropSync;
      // 33, 66, 99, 132 us select 0 to 3; any other delay leaves the field 0.
      const uint32_t index = delay / 33 - 1;
      if (delay % 33 == 0 && index < 4) more |= index << kVoltageDelaySelShift;
    } else {
      more &= ~kVoltageDropSync;
    }
  } else {
    more &= ~kIoCgVoltageDrop;
  }
  sclk = (misc & pm_misc_bits::kDynamicHdpBlockEn) ? (sclk & ~kForceHdp) : (sclk | kForceHdp);
  access.pll_write(kPllSclkCntl, sclk);
  access.pll_write(kPllSclkCntl2, sclk2);
  access.pll_write(kPllSclkMoreCntl, more);
  return lanes_step(access, next, current, result);
}

bool misc_avivo(AmdR300Access& access, const PmState& next, const PmState& current, amd_radeon::IAmdRadeonAtomRunner* atom,
                PmMiscResult* result) {
  bool ok = true;
  if (next.voltage.kind == PmVoltageKind::Gpio) {
    result->voltage_written = voltage_gpio(access, next);
  } else if (next.voltage.kind == PmVoltageKind::Vddc) {
    result->voltage_call = set_vddc(atom, next.voltage.vddc_id);
    result->voltage_written = result->voltage_call == AtomCall::Ok;
    if (!result->voltage_written) [[unlikely]] ok = false;
  }
  const uint32_t misc = next.misc;
  uint32_t length = access.pll_read(kPllDynPwrmgtSclkLength) & ~kReducedPowerLengthMask;
  if (misc & pm_misc_bits::kReducedSpeedSclkEn) {
    const uint32_t n = (misc & pm_misc_bits::kDividerBy2) ? 2u : (misc & pm_misc_bits::kDividerBy4) ? 4u : 0u;
    length |= (n << 8) | (n << 12);
  } else {
    length |= (1u << 8) | (1u << 12);
  }
  access.pll_write(kPllDynPwrmgtSclkLength, length);

  uint32_t vol = access.pll_read(kPllDynSclkVolCntl);
  if (misc & pm_misc_bits::kDynamicVoltageEn) {
    vol |= kVolIoCgVoltageDrop;
    if (next.voltage.delay_us != 0) {
      // The raw delay shifted by 3, or-ed in without clearing the field first (PowerAgp 4.2 step 3).
      vol |= kVolVoltageDropSync | (next.voltage.delay_us << kVolDelayShift);
    } else {
      vol &= ~kVolVoltageDropSync;
    }
  } else {
    vol &= ~kVolIoCgVoltageDrop;
  }
  access.pll_write(kPllDynSclkVolCntl, vol);

  uint32_t hdp = access.pll_read(kPllHdpDynCntl);
  hdp = (misc & pm_misc_bits::kDynamicHdpBlockEn) ? (hdp & ~kHdpForceOn) : (hdp | kHdpForceOn);
  access.pll_write(kPllHdpDynCntl, hdp);
  // Step 5 (MC_HOST_DYN_CNTL) is disabled in the reference: the register is left alone.
  uint32_t bias = access.pll_read(kPllDynBackbiasCntl);
  // Step 6: the reference tests `misc` with the misc2 constant, so back bias follows VOLTAGE_DROP_SUPPORT (0x4).
  bias = (misc & pm_misc_bits::kMisc2DynamicBackBiasEn) ? (bias | kIoCgBackbiasEn) : (bias & ~kIoCgBackbiasEn);
  access.pll_write(kPllDynBackbiasCntl, bias);
  if (!lanes_step(access, next, current, result)) [[unlikely]] ok = false;
  return ok;
}

void sclk_cntl_gate_all(AmdR300Access& access) {
  // RS400 step 1 without the TOP/VIP re-set: force bits cleared, the stop latency all ones.
  const uint32_t v = (access.pll_read(kPllSclkCntl) & ~kSclkForceAll) | kSclkDynStopLat;
  access.pll_write(kPllSclkCntl, v);
}

void gate_common_tail(AmdR300Access& access) {
  // RS400 steps 2 to 4.
  access.pll_write(kPllSclkMoreCntl, (access.pll_read(kPllSclkMoreCntl) & ~kSclkMoreForceOn) | kSclkMoreMaxDynStopLat);
  access.pll_write(kPllVclkEcpCntl, access.pll_read(kPllVclkEcpCntl) | kPixclkAlwaysOnB | kPixclkDacAlwaysOnB);
  access.pll_write(kPllPixclksCntl, access.pll_read(kPllPixclksCntl) | kPixclksGateAll);
}

void force_on_common(AmdR300Access& access) {
  // RS400/RS480 disable step 1.
  access.pll_write(kPllSclkCntl, access.pll_read(kPllSclkCntl) | kSclkForceAll);
  access.pll_write(kPllSclkMoreCntl, access.pll_read(kPllSclkMoreCntl) | kSclkMoreForceOn);
}

void force_on_tail(AmdR300Access& access) {
  // RS400/RS480 disable step 2.
  access.pll_write(kPllVclkEcpCntl, access.pll_read(kPllVclkEcpCntl) & ~(kPixclkAlwaysOnB | kPixclkDacAlwaysOnB | kVclkDacBlankOff));
  access.pll_write(kPllPixclksCntl, access.pll_read(kPllPixclksCntl) & ~(kPixclksGateAll | kPixclksDac2BlankOff));
}

}  // namespace

PmCallbacks pm_callbacks(const AmdR300Chip& chip, bool atom_bios) {
  PmCallbacks c;
  c.misc = chip.avivo() ? PmMiscForm::Avivo : PmMiscForm::Legacy;
  switch (chip.group()) {
    case Group::R300: case Group::Rs400: c.clocks = PmClockPath::Legacy; break;
    case Group::R400: c.clocks = atom_bios ? PmClockPath::Atom : PmClockPath::Legacy; break;
    default: c.clocks = PmClockPath::Atom; break;
  }
  c.memory_clock_settable = c.clocks == PmClockPath::Atom;
  c.pcie_lanes = lane_family(chip) && !chip.igp() && chip.bus_type() == BusType::Pcie;
  if (legacy_gating_family(chip)) {
    c.clock_gating = ClockGatingPath::Legacy;
  } else if (chip.is(Family::RS600)) {
    c.clock_gating = ClockGatingPath::None;
  } else {
    c.clock_gating = ClockGatingPath::Atom;
  }
  return c;
}

uint32_t pm_dynpm_state(ArrayView<const PmState> states, uint32_t current, uint32_t default_state, DynpmAction action,
                        uint32_t active_crtcs) {
  const uint32_t count = static_cast<uint32_t>(states.size());
  if (count == 0) [[unlikely]] return 0;
  if (current >= count) [[unlikely]] current = count - 1;
  switch (action) {
    case DynpmAction::None: return current;
    case DynpmAction::Minimum: return 0;
    case DynpmAction::Default: return default_state < count ? default_state : current;
    case DynpmAction::Downclock: {
      if (current == 0) return 0;
      uint32_t next = current - 1;
      if (active_crtcs > 1) {
        uint32_t first = count;
        for (uint32_t i = 0; i < count; ++i) {
          if (!states[i].single_display_only) {
            first = i;
            break;
          }
        }
        if (first >= current) return current;
        next = first;
      }
      if (active_crtcs > 0 && states[next].no_display && next + 1 < count) ++next;
      return next;
    }
    case DynpmAction::Upclock: {
      if (current + 1 >= count) return current;
      if (active_crtcs > 1) {
        for (uint32_t i = count; i-- > 0;) {
          if (!states[i].single_display_only) return i <= current ? current : i;
        }
        return current;
      }
      return current + 1;
    }
  }
  return current;
}

void pm_prepare(AmdR300Access& access, uint32_t enabled_crtcs) {
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    if ((enabled_crtcs & (1u << crtc)) == 0) continue;
    if (access.chip().avivo()) {
      access.set_bits(kD1CrtcControl + crtc * kAvivoCrtc2Offset, kDispReadRequestDisable);
    } else {
      access.set_bits(crtc == 0 ? kCrtcGenCntl : kCrtc2GenCntl, kDispReqEnB);
    }
  }
}

void pm_finish(AmdR300Access& access, uint32_t enabled_crtcs) {
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    if ((enabled_crtcs & (1u << crtc)) == 0) continue;
    if (access.chip().avivo()) {
      access.clear_bits(kD1CrtcControl + crtc * kAvivoCrtc2Offset, kDispReadRequestDisable);
    } else {
      access.clear_bits(crtc == 0 ? kCrtcGenCntl : kCrtc2GenCntl, kDispReqEnB);
    }
  }
}

bool pm_set_pcie_lanes(AmdR300Access& access, uint32_t lanes, Wait* wait) {
  *wait = Wait::Ok;
  const AmdR300Chip& chip = access.chip();
  if (chip.igp() || chip.bus_type() != BusType::Pcie) [[unlikely]] return false;
  static constexpr uint8_t kLanes[7] = {0, 1, 2, 4, 8, 12, 16};
  uint32_t code = 6;   // x16 for any other count
  for (uint32_t i = 0; i < 7; ++i) code = kLanes[i] == lanes ? i : code;
  uint32_t value = access.pcie_read(kPcieLcLinkWidthCntl);
  if (((value >> 4) & 7u) == code) return true;
  value = (value & ~(7u | (7u << 8))) | code;
  access.pcie_write(kPcieLcLinkWidthCntl, value);
  access.pcie_write(kPcieLcLinkWidthCntl, value | (1u << 8));
  // The reference polls without a timeout; the standard poll bounds it here.
  *wait = access.poll([&] { return access.pcie_read(kPcieLcLinkWidthCntl) != 0xFFFFFFFFu; });
  return *wait == Wait::Ok;
}

uint32_t pm_get_pcie_lanes(AmdR300Access& access) {
  const AmdR300Chip& chip = access.chip();
  if (chip.igp() || chip.bus_type() != BusType::Pcie) return 0;
  static constexpr uint8_t kLanes[8] = {0, 1, 2, 4, 8, 16, 16, 16};
  return kLanes[(access.pcie_read(kPcieLcLinkWidthCntl) >> 4) & 7u];
}

bool pm_misc(AmdR300Access& access, const PmState& next, const PmState& current, amd_radeon::IAmdRadeonAtomRunner* atom,
             PmMiscResult* result) {
  *result = PmMiscResult();
  if (access.chip().avivo()) return misc_avivo(access, next, current, atom, result);
  return misc_legacy(access, next, current, result);
}

bool pm_legacy_clock_gating(AmdR300Access& access, bool enable, uint32_t memory_bus_bits) {
  const AmdR300Chip& chip = access.chip();
  if (!legacy_gating_family(chip)) [[unlikely]] return false;
  const bool igp = chip.is(Family::RS400) || chip.is(Family::RS480);
  const bool rv350 = chip.is(Family::RV350) || chip.is(Family::RV380);
  if (enable) {
    if (igp) {
      const uint32_t v = (access.pll_read(kPllSclkCntl) & ~kSclkForceAll) | kSclkDynStopLat | kForceTop | kForceVip;
      access.pll_write(kPllSclkCntl, v);
      gate_common_tail(access);
    } else if (rv350) {
      access.pll_write(kPllSclkCntl2, (access.pll_read(kPllSclkCntl2) & ~(kForceTcl | kForceCba | kForceGa)) |
                                          kTclMaxDynStopLat | kGaMaxDynStopLat | kCbaMaxDynStopLat);
      sclk_cntl_gate_all(access);
      gate_common_tail(access);
      access.pll_write(kPllMclkMisc, access.pll_read(kPllMclkMisc) | kMcMclkDynEnable | kIoMclkDynEnable);
      uint32_t mclk = (access.pll_read(kPllMclkCntl) | kForceMclka | kForceMclkb) & ~(kForceYclka | kForceYclkb | kForceMc);
      if (mclk & kDisableMcMclk) {
        // BIOSes that set both "disable MC MCLK" bits hang the card under dynamic clocking: the step's changes are dropped and the
        // bit of the channel in use cleared (64-bit bus: B with USE_CD_CH_ONLY, else A; other widths both). A and B are both bit 21.
        mclk = access.pll_read(kPllMclkCntl);
        if (memory_bus_bits == 64) (void)access.read(kMemCntl);   // selects A or B, which name the same bit
        mclk &= ~kDisableMcMclk;
      }
      access.pll_write(kPllMclkCntl, mclk);
    } else {
      access.pll_write(kPllSclkCntl, (access.pll_read(kPllSclkCntl) & ~kForceVap) | kForceCp);
      delay_ms(access, 15);
      access.pll_write(kPllSclkCntl2, access.pll_read(kPllSclkCntl2) & ~(kForceTcl | kForceCba | kForceGa));
    }
    return true;
  }
  if (igp) {
    force_on_common(access);
    force_on_tail(access);
  } else if (rv350) {
    access.pll_write(kPllSclkCntl2, access.pll_read(kPllSclkCntl2) | kForceTcl | kForceCba | kForceGa);
    force_on_common(access);
    access.pll_write(kPllMclkCntl, access.pll_read(kPllMclkCntl) | kForceMclka | kForceMclkb | kForceYclka | kForceYclkb | kForceMc);
    force_on_tail(access);
  } else {
    access.pll_write(kPllSclkCntl, access.pll_read(kPllSclkCntl) | kForceCp | kForceE2 | kForceVap | kForceHdp | kForceDisp1 |
                                       kForceDisp2 | kForceTop | kForceIdct | kForceVip);
    delay_ms(access, 16);
    access.pll_write(kPllSclkCntl2, access.pll_read(kPllSclkCntl2) | kForceTcl | kForceCba | kForceGa);
    delay_ms(access, 16);
    access.pll_write(kPllPixclksCntl, access.pll_read(kPllPixclksCntl) & ~((1u << 6) | (1u << 7) | (0x1Fu << 11)));
    delay_ms(access, 16);
    access.pll_write(kPllVclkEcpCntl, access.pll_read(kPllVclkEcpCntl) & ~(kPixclkAlwaysOnB | kPixclkDacAlwaysOnB));
  }
  return true;
}

AtomCall pm_atom_clock_gating(amd_radeon::IAmdRadeonAtomRunner& atom, bool enable) {
  uint8_t frev = 0, crev = 0;
  if (!atom.table_revision(amd_radeon::atom::cmd::kDynamicClockGating, &frev, &crev)) [[unlikely]] return AtomCall::NoTable;
  AtomArgs args(4);   // DYNAMIC_CLOCK_GATING_PARAMETERS
  args.put8(0, enable ? 1u : 0u);
  return atom.run(amd_radeon::atom::cmd::kDynamicClockGating, args);
}

AtomCall pm_clock_gating_startup(AmdR300Access& access, amd_radeon::IAmdRadeonAtomRunner* atom, bool atom_bios, int32_t option,
                                 uint32_t memory_bus_bits) {
  if (!pm_dynclks_requested(option)) return AtomCall::Ok;
  switch (pm_callbacks(access.chip(), atom_bios).clock_gating) {
    case ClockGatingPath::Legacy: return pm_legacy_clock_gating(access, true, memory_bus_bits) ? AtomCall::Ok : AtomCall::NotApplicable;
    case ClockGatingPath::Atom:
      if (!atom) [[unlikely]] return AtomCall::NoTable;
      return pm_atom_clock_gating(*atom, true);
    case ClockGatingPath::None: return AtomCall::NotApplicable;
  }
  return AtomCall::NotApplicable;
}

bool AmdR300PmClocks::set_engine_clock(uint32_t clock) {
  if (callbacks_.clocks == PmClockPath::Legacy) {
    amd_radeon::AmdRadeonLegacyClocks legacy(access_.radeon());
    return legacy.set_engine_clock(clock, reference_);
  }
  if (!atom_) [[unlikely]] return false;
  AtomArgs args(12);   // SET_ENGINE_CLOCK_PS_ALLOCATION: ulTargetEngineClock in 10 kHz
  args.put32(0, clock);
  return atom_->run(amd_radeon::atom::cmd::kSetEngineClock, args) == AtomCall::Ok;
}

bool AmdR300PmClocks::set_memory_clock(uint32_t clock) {
  if (!callbacks_.memory_clock_settable || !atom_) [[unlikely]] return false;
  AtomArgs args(12);   // SET_MEMORY_CLOCK_PS_ALLOCATION: ulTargetMemoryClock in 10 kHz
  args.put32(0, clock);
  return atom_->run(amd_radeon::atom::cmd::kSetMemoryClock, args) == AtomCall::Ok;
}

}  // namespace hardware::amd_r300
