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

// Combo PHY initialisation of display versions 11-13 (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.6.1, used by 7.1 step 4 and
// the DC9 exit of 15.2):
//
//   init:    PHY_MISC (Jasper/Elkhart Lake MUX_DDID; DE_IO_COMP_PWR_DOWN cleared), version 12+ DCC clock (TX DW8, PCS DW1), the
//            process-monitor reference values from COMP_DW3, IREFGEN on master PHYs, COMP_INIT, CL_POWER_DOWN_ENABLE. Masters first.
//   verify:  every value above read back (the TX/PCS group registers are write-only broadcasts, so lane 0 is read); a PHY found
//            "initialised" that fails the check is initialised again
//   uninit:  MUX_DDID cleared, DE_IO_COMP_PWR_DOWN set, COMP_INIT cleared. Masters last.
//   lanes:   PORT_CL_DW10 PWR_DOWN_LN before a port is enabled
//
// Signal levels (12.5.3) and the AUX well's lane enable (15.1) are elsewhere. Not synchronised: core init/uninit and the DC9 exit run
// one at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

// One row of the process-monitor table (12.6.1 step 3).
struct ProcmonValues {
  uint32_t dw1;    // the bits of COMP_DW1 within kProcmonDw1Mask
  uint32_t dw9, dw10;
};
inline constexpr uint32_t kProcmonDw1Mask = 0x00FF00FFu;
// COMP_DW3 voltage [25:24] and process [28:26] -> the row. *fallback is set when the table has no row for the pair and the 0.85 V
// dot-0 row is used (the reference's behaviour; 12.6.1 and the open point of section 19).
[[nodiscard]] ProcmonValues combo_procmon_values(uint32_t comp_dw3, bool* fallback);

// Whether a combo PHY has PHY_MISC / is a master that supplies its slaves' reference current.
[[nodiscard]] bool combo_phy_has_misc(const DisplayInfo& info, uint8_t phy);
[[nodiscard]] bool combo_phy_is_master(const DisplayInfo& info, uint8_t phy);
// PORT_CL_DW10 [7:4] for a lane count; false for a count the table of 12.6.1 does not list (3 DDI lanes, 0 or more than 4).
[[nodiscard]] bool combo_lane_power_down(uint32_t lanes, bool reversal, bool dsi, uint32_t* field);

class IntelDisplaySklComboPhy {
 public:
  IntelDisplaySklComboPhy(driver::IRegisterSpace& registers, const DisplayInfo& info) : r_(registers), info_(info) {}

  // Jasper/Elkhart Lake: the VBT routes an external display through DDI-D (a child on port D, none on port A, no DSI).
  void set_ddi_d_external(bool external) { ddi_d_external_ = external; }

  // PHY_MISC clear of DE_IO_COMP_PWR_DOWN (when present) and COMP_INIT set: the hardware's "initialised" indication.
  [[nodiscard]] bool hardware_initialised(uint8_t phy);
  // Every check of 12.6.1 against what init would program.
  [[nodiscard]] bool verify(uint8_t phy);
  // init / uninit of one PHY (no ordering).
  void init_phy(uint8_t phy);
  void uninit_phy(uint8_t phy);
  // Every combo PHY of the part, masters first; a PHY already initialised that verifies is left alone. `skip` (bit per PHY) is left
  // out (the DC exit re-initialises every PHY but A). Returns the PHYs that were (re)programmed.
  uint32_t init_all(uint32_t skip = 0);
  // Every combo PHY, masters last.
  void uninit_all();
  // PORT_CL_DW10 lane power-down; false when the lane count is not in the table.
  [[nodiscard]] bool power_down_lanes(uint8_t phy, uint32_t lanes, bool reversal, bool dsi);

  // How often the process-monitor table had no row for the PHY's corner.
  uint32_t procmon_fallbacks() const { return procmon_fallbacks_; }

 private:
  [[nodiscard]] bool exists(uint8_t phy) const;

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  bool ddi_d_external_ = false;
  uint32_t procmon_fallbacks_ = 0;
};

}  // namespace hardware::intel_display_skl
