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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSnpsPhy.hpp"

namespace hardware::intel_display_skl {

bool snps_set_psr_lane_power(driver::IRegisterSpace& r, const DisplayInfo& info, uint8_t port, bool psr_may_power_down) {
  if (!info.has_port(port) || port_phy_kind(info, port) != PhyKind::Synopsys) [[unlikely]] return false;
  const uint8_t phy = port_to_phy(info, port);
  if (phy == kPhyNone) [[unlikely]] return false;
  constexpr uint32_t kMask = 0x3u << 30;
  const uint32_t value = (psr_may_power_down ? kSnpsPsrLanesOff : kSnpsPsrLanesOn) << 30;
  for (uint32_t lane = 0; lane < 4; ++lane) r.update32(snps_phy_tx_req(lane, phy), kMask, value);
  return true;
}

}  // namespace hardware::intel_display_skl
