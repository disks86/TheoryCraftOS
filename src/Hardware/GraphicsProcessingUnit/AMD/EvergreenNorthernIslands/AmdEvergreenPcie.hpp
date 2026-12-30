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

// PCIe link programming of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.4 (gen 2) and 15.5 (ASPM), through the PCIE port pair and
// the two PIF PHY windows of RadeonKmsCore's register access, and the temperature read-out of 15.6.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"

namespace hardware::amd_evergreen {

// 15.4, 15.5: what the platform says about the link.
struct PcieLinkFacts {
  bool pcie = true;                 // the GPU sits on a PCIe bus
  bool gen2_disabled = false;       // the radeon.pcie_gen2 option is off
  bool bridge_5gt = false;          // the upstream bridge supports 5 GT/s
  bool bridge_8gt = false;          // ... or 8 GT/s
  bool aspm_disabled = false;       // the radeon.aspm option is off
};

enum class PcieGen2Result : uint8_t {
  Skipped,                // an IGP, not PCIe, an X2 board, disabled, or a gen 1 bridge
  AlreadyGen2,            // step 1
  Enabled,                // step 2: the other side has sent or supports gen 2
  UpconfigureDisabled,    // step 3
};
const char* pcie_gen2_result_name(PcieGen2Result result);
[[nodiscard]] PcieGen2Result enable_pcie_gen2(AmdEvergreenHardware& hw, const PcieLinkFacts& facts);

// 15.5. False (nothing written) when ASPM is off by option or the bus is not PCIe.
[[nodiscard]] bool program_aspm(AmdEvergreenHardware& hw, const PcieLinkFacts& facts);

// 15.6: the GPU temperature in millidegrees Celsius.
int32_t read_temperature_millicelsius(AmdEvergreenHardware& hw);

}  // namespace hardware::amd_evergreen
