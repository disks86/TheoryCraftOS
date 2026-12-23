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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAspm.hpp"

namespace hardware::amd_polaris {
namespace {

void space_update(AmdPolarisAccess& access, IndirectSpace space, uint32_t address, uint32_t mask, uint32_t value) {
  const uint32_t old = access.indirect_read(space, address), next = (old & ~mask) | (value & mask);
  if (next != old) access.indirect_write(space, address, next);
}
void pcie(AmdPolarisAccess& access, uint32_t address, uint32_t mask, uint32_t value) {
  space_update(access, IndirectSpace::Pcie, address, mask, value);
}
void smc(AmdPolarisAccess& access, uint32_t address, uint32_t mask, uint32_t value) {
  space_update(access, IndirectSpace::Smc, address, mask, value);
}

// Phase 1 step 7: clock power management.
void clock_power_management(AmdPolarisAccess& access) {
  smc(access, reg::kThmClkCntl, reg::kThmClkCntl_CmonClkSel.mask() | reg::kThmClkCntl_TmonClkSel.mask(),
      reg::kThmClkCntl_CmonClkSel.place(1) | reg::kThmClkCntl_TmonClkSel.place(1));
  smc(access, reg::kMiscClkCtrl,
      reg::kMiscClkCtrl_DeepSleepClkSel.mask() | reg::kMiscClkCtrl_ZclkSel.mask() | reg::kMiscClkCtrl_DftSmsPgClkSel.mask(),
      reg::kMiscClkCtrl_DeepSleepClkSel.place(1) | reg::kMiscClkCtrl_ZclkSel.place(1) |
          reg::kMiscClkCtrl_DftSmsPgClkSel.place(kMiscDftSmsPgClkSel));
  smc(access, reg::kCgClkpinCntl, reg::kCgClkpinCntl_XtalinDivide.mask(), reg::kCgClkpinCntl_XtalinDivide.mask());
  // CG_CLKPIN_CNTL_2 with ENABLE_XCLK, written to CG_CLKPIN_CNTL when it differs from CG_CLKPIN_CNTL_2 (as 15.5 describes; status
  // file, open gaps).
  const uint32_t pin2 = access.smc_read(reg::kCgClkpinCntl2), with_xclk = pin2 | reg::kCgClkpinCntl2_EnableXclk.mask();
  if (with_xclk != pin2) access.smc_write(reg::kCgClkpinCntl, with_xclk);
  smc(access, reg::kMpllBypassclkSel, reg::kMpllBypassclkSel_MpllClkoutSel.mask(), reg::kMpllBypassclkSel_MpllClkoutSel.place(kMpllClkoutSelBypass));
  const uint32_t cpm = kCpmRefclkXstclkEnable | reg::kCpmControl_ClkreqbUngateTxclkEnable.mask();
  pcie(access, reg::kCpmControl, cpm, cpm);
  pcie(access, reg::kPcieConfigCntl, reg::kPcieConfigCntl_DynClkLatency.mask(), reg::kPcieConfigCntl_DynClkLatency.place(kPcieDynClkLatency));
  const uint32_t ready = reg::kBifClkCtrl_BifXstclkReady.mask();
  const uint32_t bif = access.read(reg::kBifClkCtrl);
  if ((bif | ready) != bif) access.write(reg::kBifClkCtrl, bif | ready);
  pcie(access, reg::kPcieLcCntl7, reg::kPcieLcCntl7_LcL1SidebandClkreqPdwnEn.mask(), reg::kPcieLcCntl7_LcL1SidebandClkreqPdwnEn.mask());
  pcie(access, reg::kPcieHwDebug, reg::kPcieHwDebug_Hw01Debug.mask(), reg::kPcieHwDebug_Hw01Debug.mask());
}

}  // namespace

bool aspm_supported(Chip chip) { return is_polaris(chip) || chip == Chip::VegaM; }

bool l1_substates_in_use(uint32_t substate, uint32_t control) {
  constexpr uint32_t kOverrides = reg::kPcieLcL1PmSubstate_LcPciPmL12Override.mask() | reg::kPcieLcL1PmSubstate_LcPciPmL11Override.mask() |
                                  reg::kPcieLcL1PmSubstate_LcAspmL12Override.mask() | reg::kPcieLcL1PmSubstate_LcAspmL11Override.mask();
  if ((substate & reg::kPcieLcL1PmSubstate_LcL1SubstatesOverrideEn.mask()) && (substate & kOverrides)) return true;
  return (control & 0xFu) != 0;
}

bool program_aspm(AmdPolarisAccess& access, const AspmInputs& inputs) {
  const Chip chip = access.info().chip;
  if (!aspm_supported(chip)) [[unlikely]] return false;
  const reg::Field l0s = reg::kPcieLcCntl_LcL0sInactivity, l1 = reg::kPcieLcCntl_LcL1Inactivity, pmi = reg::kPcieLcCntl_LcPmiToL1Dis;
  // Phase 1.
  pcie(access, reg::kPcieLcCntl, l0s.mask() | l1.mask() | pmi.mask(), pmi.mask());
  pcie(access, reg::kPcieLcNFtsCntl, reg::kPcieLcNFtsCntl_LcXmitNFts.mask() | reg::kPcieLcNFtsCntl_LcXmitNFtsOverrideEn.mask(),
       reg::kPcieLcNFtsCntl_LcXmitNFts.place(kAspmXmitNFts) | reg::kPcieLcNFtsCntl_LcXmitNFtsOverrideEn.mask());
  pcie(access, reg::kPcieLcCntl3, reg::kPcieLcCntl3_LcGoToRecovery.mask(), reg::kPcieLcCntl3_LcGoToRecovery.mask());
  pcie(access, reg::kPciePCntl, reg::kPciePCntl_PIgnoreEdbErr.mask(), reg::kPciePCntl_PIgnoreEdbErr.mask());
  const bool substates = l1_substates_in_use(access.indirect_read(IndirectSpace::Pcie, reg::kPcieLcL1PmSubstate),
                                             inputs.l1_pm_substates_control);
  pcie(access, reg::kPcieLcCntl6, reg::kPcieLcCntl6_LcL1Powerdown.mask(), reg::kPcieLcCntl6_LcL1Powerdown.mask());
  pcie(access, reg::kPcieLcLinkWidthCntl, reg::kPcieLcLinkWidthCntl_LcDynLanesPwrState.mask(),
       reg::kPcieLcLinkWidthCntl_LcDynLanesPwrState.mask());
  if (inputs.link_capabilities & kLinkCapClockPowerManagement) {
    clock_power_management(access);
    const uint32_t pdwn_l1 = reg::kPcieLcCntl2_LcAllowPdwnInL1.mask(), pdwn_l23 = reg::kPcieLcCntl2_LcAllowPdwnInL23.mask();
    pcie(access, reg::kPcieLcCntl2, pdwn_l1 | pdwn_l23, pdwn_l23 | (substates ? 0u : pdwn_l1));
  }
  // Phase 2, steps 1 and 2 written as one value.
  const uint32_t old = access.indirect_read(IndirectSpace::Pcie, reg::kPcieLcCntl);
  uint32_t value = old | l0s.place(kAspmL0sInactivity) | l1.place(kAspmL1Inactivity) | reg::kPcieLcCntl_LcDelayL1Exit.mask();
  value &= ~pmi.mask();
  const uint32_t nfts = reg::kPcieLcNFtsCntl_LcNFts.take(access.indirect_read(IndirectSpace::Pcie, reg::kPcieLcNFtsCntl));
  constexpr uint32_t kReversed = reg::kPcieLcStatus1_LcReverseRcvr.mask() | reg::kPcieLcStatus1_LcReverseXmit.mask();
  if (nfts == 0xFF && (access.indirect_read(IndirectSpace::Pcie, reg::kPcieLcStatus1) & kReversed) == kReversed) value &= ~l0s.mask();
  if (value != old) access.indirect_write(IndirectSpace::Pcie, reg::kPcieLcCntl, value);
  // Step 3.
  if ((chip == Chip::Polaris12 && !inputs.variants.p23) || inputs.variants.p22) {
    pcie(access, reg::kPcieLcTrainingCntl, reg::kPcieLcTrainingCntl_LcDisableTrainingBitArch.mask(), 0);
  }
  return true;
}

}  // namespace hardware::amd_polaris
