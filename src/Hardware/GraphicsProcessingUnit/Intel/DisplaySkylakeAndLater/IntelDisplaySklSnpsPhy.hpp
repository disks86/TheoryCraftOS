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

// The per-port part of the DG2 Synopsys PHY that is not the MPLLB (12.4.5, IntelDisplaySklPll), the calibration poll of display
// init (IntelDisplaySklCore) or the TX equalisation (IntelDisplaySklSignalLevels): the lane power state PSR may use
// (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.6.4), SNPS_PHY_TX_REQ(lane, phy).LN_DIS_PWR_STATE_PSR [31:30] on each of the four
// lanes: 2 when PSR may power the lanes down, 3 otherwise. The register is per lane at 0x168200 + 0x10 x lane + 0x1000 x phy, the
// same lane stride as SNPS_PHY_TX_EQ (the companion lists it without the lane argument).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

inline constexpr uint32_t kSnpsPsrLanesOff = 2, kSnpsPsrLanesOn = 3;
constexpr uint32_t snps_phy_tx_req(uint32_t lane, uint32_t phy) { return 0x168200u + 0x10u * lane + 0x1000u * phy; }

// Programs the PSR lane power state of the port's Synopsys PHY; false (nothing written) when the port has no Synopsys PHY.
[[nodiscard]] bool snps_set_psr_lane_power(driver::IRegisterSpace& registers, const DisplayInfo& info, uint8_t port, bool psr_may_power_down);

}  // namespace hardware::intel_display_skl
