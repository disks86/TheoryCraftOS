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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPcie.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace ni = reg::ni;
using amd_radeon::IndexSpace;

uint32_t port_read(AmdEvergreenHardware& hw, uint32_t reg) { return hw.windows.indexed_read(IndexSpace::PciePort, reg); }
void port_write(AmdEvergreenHardware& hw, uint32_t reg, uint32_t value) { hw.windows.indexed_write(IndexSpace::PciePort, reg, value); }

// A field-wise update of a window register, written only when it changed (the driver's "if (orig != data)").
void update_if_changed(AmdEvergreenHardware& hw, IndexSpace space, uint32_t reg, uint32_t clear, uint32_t set) {
  const uint32_t old = hw.windows.indexed_read(space, reg);
  const uint32_t value = (old & ~clear) | set;
  if (value != old) hw.windows.indexed_write(space, reg, value);
}

}  // namespace

const char* pcie_gen2_result_name(PcieGen2Result result) {
  switch (result) {
    case PcieGen2Result::Skipped: return "skipped";
    case PcieGen2Result::AlreadyGen2: return "already gen 2";
    case PcieGen2Result::Enabled: return "gen 2 enabled";
    case PcieGen2Result::UpconfigureDisabled: return "upconfigure disabled";
  }
  return "unknown";
}

PcieGen2Result enable_pcie_gen2(AmdEvergreenHardware& hw, const PcieLinkFacts& facts) {
  if (hw.chip.igp() || !facts.pcie || hw.chip.radeon().x2_board() || facts.gen2_disabled || !(facts.bridge_5gt || facts.bridge_8gt)) {
    return PcieGen2Result::Skipped;
  }
  uint32_t speed = port_read(hw, eg::kPcieLcSpeedCntl);
  if (eg::kPcieLcSpeedCntl_LcCurrentDataRate.take(speed)) return PcieGen2Result::AlreadyGen2;
  const uint32_t other_side = eg::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.mask() | eg::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.mask();
  if ((speed & other_side) == 0) {
    port_write(hw, eg::kPcieLcLinkWidthCntl,
               port_read(hw, eg::kPcieLcLinkWidthCntl) | eg::kPcieLcLinkWidthCntl_LcUpconfigureDis.mask());
    return PcieGen2Result::UpconfigureDisabled;
  }
  port_write(hw, eg::kPcieLcLinkWidthCntl,
             port_read(hw, eg::kPcieLcLinkWidthCntl) & ~eg::kPcieLcLinkWidthCntl_LcUpconfigureDis.mask());
  speed = port_read(hw, eg::kPcieLcSpeedCntl) & ~eg::kPcieLcSpeedCntl_LcTargetLinkSpeedOverrideEn.mask();
  port_write(hw, eg::kPcieLcSpeedCntl, speed);
  speed = port_read(hw, eg::kPcieLcSpeedCntl) | eg::kPcieLcSpeedCntl_LcClrFailedSpdChangeCnt.mask();
  port_write(hw, eg::kPcieLcSpeedCntl, speed);
  speed = port_read(hw, eg::kPcieLcSpeedCntl) & ~eg::kPcieLcSpeedCntl_LcClrFailedSpdChangeCnt.mask();
  port_write(hw, eg::kPcieLcSpeedCntl, speed);
  speed = port_read(hw, eg::kPcieLcSpeedCntl) | eg::kPcieLcSpeedCntl_LcGen2EnStrap.mask();
  port_write(hw, eg::kPcieLcSpeedCntl, speed);
  return PcieGen2Result::Enabled;
}

bool program_aspm(AmdEvergreenHardware& hw, const PcieLinkFacts& facts) {
  if (facts.aspm_disabled || !facts.pcie) return false;
  const AmdEvergreenChip& chip = hw.chip;
  const bool barts = chip.dce5();   // Barts and later
  // PIF pairing: MULTI_PIF clear on IGPs, set on discrete chips.
  const uint32_t multi_pif = eg::kPb0PifPairing_MultiPif.mask();
  update_if_changed(hw, IndexSpace::PifPhy0, eg::kPb0PifPairing, multi_pif, chip.igp() ? 0 : multi_pif);
  update_if_changed(hw, IndexSpace::PifPhy1, eg::kPb1PifPairing, multi_pif, chip.igp() ? 0 : multi_pif);
  // PCIE_LC_CNTL: the inactivity timers (L0s only where it works).
  const uint32_t l0s = chip.l0s_allowed() ? (barts ? 7 : 3) : 0;
  const uint32_t set = eg::kPcieLcCntl_LcL0sInactivity.place(l0s) | eg::kPcieLcCntl_LcL1Inactivity.place(barts ? 7 : 8) |
                       (barts ? 0 : eg::kPcieLcCntl_LcPmiToL1Dis.mask());
  update_if_changed(hw, IndexSpace::PciePort, eg::kPcieLcCntl,
                    eg::kPcieLcCntl_LcL0sInactivity.mask() | eg::kPcieLcCntl_LcL1Inactivity.mask(), set);
  // The PIF PLL power states of both PHYs, both lanes groups.
  constexpr IndexSpace kPhys[] = {IndexSpace::PifPhy0, IndexSpace::PifPhy1};
  for (IndexSpace phy : kPhys) {
    const uint32_t clear0 = eg::kPb0PifPwrdown0_PllPowerStateInOff0.mask() | eg::kPb0PifPwrdown0_PllPowerStateInTxs20.mask() |
                            (barts ? eg::kPb0PifPwrdown0_PllRampUpTime0.mask() : 0);
    const uint32_t set0 = eg::kPb0PifPwrdown0_PllPowerStateInOff0.place(7) | eg::kPb0PifPwrdown0_PllPowerStateInTxs20.place(7) |
                          (barts ? eg::kPb0PifPwrdown0_PllRampUpTime0.place(4) : 0);
    update_if_changed(hw, phy, eg::kPb0PifPwrdown0, clear0, set0);
    const uint32_t clear1 = eg::kPb0PifPwrdown1_PllPowerStateInOff1.mask() | eg::kPb0PifPwrdown1_PllPowerStateInTxs21.mask() |
                            (barts ? eg::kPb0PifPwrdown1_PllRampUpTime1.mask() : 0);
    const uint32_t set1 = eg::kPb0PifPwrdown1_PllPowerStateInOff1.place(7) | eg::kPb0PifPwrdown1_PllPowerStateInTxs21.place(7) |
                          (barts ? eg::kPb0PifPwrdown1_PllRampUpTime1.place(4) : 0);
    update_if_changed(hw, phy, eg::kPb0PifPwrdown1, clear1, set1);
    if (barts) {
      update_if_changed(hw, phy, eg::kPb0PifCntl, eg::kPb0PifCntl_Ls2ExitTime.mask(), eg::kPb0PifCntl_Ls2ExitTime.place(1));
    }
  }
  update_if_changed(hw, IndexSpace::PciePort, eg::kPcieLcLinkWidthCntl, eg::kPcieLcLinkWidthCntl_LcDynLanesPwrState.mask(),
                    eg::kPcieLcLinkWidthCntl_LcDynLanesPwrState.place(3));
  return true;
}

int32_t read_temperature_millicelsius(AmdEvergreenHardware& hw) {
  driver::IRegisterSpace& mmio = hw.mmio;
  const AmdEvergreenChip& chip = hw.chip;
  if (chip.is(Family::Juniper)) {
    const uint32_t offset = (mmio.read32(eg::kCgThermalCtrl) & eg::kCgThermalCtrl_ToffsetMask) >> 5;   // 9-bit signed
    const int32_t adc = static_cast<int32_t>(mmio.read32(eg::kCgTs0Status) & eg::kCgTs0Status_Ts0AdcDoutMask);
    const int32_t celsius = (offset & 0x100) ? adc / 2 - static_cast<int32_t>(0x200 - offset) : adc / 2 + static_cast<int32_t>(offset);
    return celsius * 1000;
  }
  if (chip.is(Family::Aruba)) {
    const int32_t raw = static_cast<int32_t>(hw.windows.indexed_read(IndexSpace::Smc, ni::kTnCurrentGnbTemp) & 0x7FF);
    return (raw / 8 - 49) * 1000;
  }
  if (chip.fusion()) {
    return (static_cast<int32_t>(mmio.read32(eg::kCgThermalStatus) & 0xFF) - 49) * 1000;
  }
  const uint32_t asic_t = (mmio.read32(eg::kCgMultThermalStatus) & eg::kCgMultThermalStatus_AsicTMask) >> 16;   // 11 bits
  int32_t half_degrees = 0;
  if (asic_t & 0x400) {
    half_degrees = -256;
  } else if (asic_t & 0x200) {
    half_degrees = 255;
  } else if (asic_t & 0x100) {
    half_degrees = static_cast<int32_t>(asic_t & 0x1FF) - 0x200;   // sign-extended from 9 bits
  } else {
    half_degrees = static_cast<int32_t>(asic_t & 0xFF);
  }
  return half_degrees * 500;
}

}  // namespace hardware::amd_evergreen
