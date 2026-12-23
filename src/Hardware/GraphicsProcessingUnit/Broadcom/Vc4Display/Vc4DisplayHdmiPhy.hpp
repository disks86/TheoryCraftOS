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

// The HDMI PHY of the three controller families (docs/Hardware/Broadcom/Vc4Display.md section 12.8): init, disable and the audio random-number
// generator. The arithmetic (VCO divider, rate-manager offset, lane settings) is in pure functions so the tests can check it on its own.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiRegs.hpp"

namespace hardware::vc4_display {

// BCM2711: the smallest divider with tmds * div * 10 >= 3.0 GHz, and the VCO rate. BCM2712: the middle of the dividers whose VCO lies in 8..12 GHz.
struct PhyVco {
  uint32_t divider;
  uint64_t vco_hz;
};
// Empty for a rate of 0 or a rate no divider fits (BCM2712 above 1.2 GHz).
[[nodiscard]] Optional<PhyVco> bcm2711_phy_vco(uint64_t tmds_hz);
[[nodiscard]] Optional<PhyVco> bcm2712_phy_vco(uint64_t tmds_hz);
// HDMI_RM_OFFSET.OFFSET: ((vco * 2) << 22) / 54 MHz, then >> 2.
uint32_t phy_rm_offset(uint64_t vco_hz);
// BCM2711 TX_PHY_CTL_2 VCO_GAIN by VCO rate and TX_PHY_CTL_3 ICP.
uint32_t bcm2711_vco_gain(uint64_t vco_hz);
uint32_t bcm2711_icp(uint64_t vco_hz);
// The physical lane each logical lane (0, 1, 2, clock) drives: HDMI0 0, 1, 2, CK; BCM2711 HDMI1 1, 0, CK, 2 (the lanes are wired swapped).
inline constexpr uint8_t kPhyLaneClock = 3;
void phy_lane_map(HdmiVariant variant, uint8_t (&lanes)[4]);

class HdmiPhy {
 public:
  explicit HdmiPhy(HdmiRegs& regs) : regs_(regs) {}
  // 12.8 init for the controller's family. False (nothing written) when the rate has no VCO divider.
  [[nodiscard]] bool init(uint64_t tmds_hz);
  void disable();
  // The audio RNG (12.9 startup / shutdown); BCM2712 has none and does nothing.
  void rng_enable();
  void rng_disable();

 private:
  void init_bcm2835();
  void init_bcm2711(uint64_t tmds_hz, const PhyVco& vco);
  void init_bcm2712(uint64_t tmds_hz, const PhyVco& vco);

  HdmiRegs& regs_;
};

}  // namespace hardware::vc4_display
