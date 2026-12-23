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
// PCIe ASPM of Polaris 10/11/12 and VegaM (docs/Hardware/AMD/VolcanicIslandsPolaris.md 15.5): phase 1 (the link-control settings, the
// L1 sub-state detection, and with clock power management the reference-clock and CLKREQ# settings) and phase 2 (the inactivity
// timers, the lane-reversal L0s rule, the Polaris 12 / P22 training rule). The two PCI configuration dwords the sequence reads (the L1
// PM sub-states control at 0x378 and the link capabilities at 0x64) come from the caller, which owns the configuration space. Every
// read-modify-write is written only when the value changes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"

namespace hardware::amd_polaris {

inline constexpr uint16_t kPciL1PmSubstatesControl = 0x378;   // 15.5 phase 1 step 5
inline constexpr uint16_t kPciLinkCapabilities = 0x64;        // 15.5 phase 1 step 7
inline constexpr uint32_t kLinkCapClockPowerManagement = 1u << 18;
inline constexpr uint32_t kAspmXmitNFts = 0x24;
inline constexpr uint32_t kAspmL0sInactivity = 7, kAspmL1Inactivity = 9;
inline constexpr uint32_t kPcieDynClkLatency = 0xE;
inline constexpr uint32_t kMpllClkoutSelBypass = 4;
inline constexpr uint32_t kMiscDftSmsPgClkSel = 0x20;
inline constexpr uint32_t kCpmRefclkXstclkEnable = 1u << 22;   // CPM_CONTROL.REFCLK_XSTCLK_ENABLE: bit position from the reference tree

struct AspmInputs {
  uint32_t l1_pm_substates_control = 0;   // PCI configuration dword at 0x378
  uint32_t link_capabilities = 0;         // PCI configuration dword at 0x64
  Variants variants;                      // P22, P23 (phase 2 step 3)
};

// Polaris 10/11/12 and VegaM.
bool aspm_supported(Chip chip);
// Phase 1 step 5: PCIE_LC_L1_PM_SUBSTATE has the override enable with any of the four overrides, or else the configuration control
// has any of its four enable bits (3:0).
bool l1_substates_in_use(uint32_t pcie_lc_l1_pm_substate, uint32_t l1_pm_substates_control);

// Both phases. False (nothing written) on a chip without the sequence.
[[nodiscard]] bool program_aspm(AmdPolarisAccess& access, const AspmInputs& inputs);

}  // namespace hardware::amd_polaris
