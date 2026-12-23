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

// The HDMI connector of a driver instance: the HDMI transmitter node (`qcom,hdmi-tx-<x>`, DisplayMdpDpu.md 4.1, 7.8), the PHY its `phys`
// reference names, and the HdmiOutput over both. Shared by the DPU instance (MSM8996, MSM8998) and the MDP5 / MDP4 instance (MSM8x60,
// MSM8960, APQ8064, MSM8974, APQ8084, MSM8994, and MSM8996 on its MDP5 binding).
//
// The PHY by its compatible (15.7):
//   qcom,hdmi-phy-8660                    Hdmi8x60Phy: one region (`hdmi_phy`), plus the transmitter's own registers for the reset pulse;
//   qcom,hdmi-phy-8960                    Hdmi8960Phy: regions `hdmi_phy` and `hdmi_pll` (by name, else in that order); TMDS rates of the
//                                         HdmiPll section 1 list only, so at most its highest entry (154 MHz);
//   qcom,hdmi-phy-8x74 (-8974, -8084)     Hdmi8x74Phy: regions `hdmi_phy` and `hdmi_pll`;
//   qcom,hdmi-phy-8996 / -8998            the QMP PHYs: six regions `hdmi_pll`, `hdmi_tx_l0` .. `hdmi_tx_l3`, `hdmi_phy`.
// The region and compatible names are the device-tree binding's; the document names only "PHY and PLL regions" (4.1, status file).
// The HPD clock set follows the transmitter (HdmiHpd): `-8660` and `-8960` transmitters take the 8960 set, the others the 8x74 set.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayInstanceSupport.hpp"
#include "Utility/Optional.hpp"

namespace hardware::qcom_display {

inline constexpr StringView kHdmiTxPrefix = "qcom,hdmi-tx-";

// Whether `node` is an HDMI transmitter.
bool is_hdmi_transmitter(const driver::PlatformDevice& node);
// The transmitter's register block: `core_physical`, else its first region; null when it has none.
const driver::PlatformRange* hdmi_core_range(const driver::PlatformDevice& node);

class HdmiConnector {
 public:
  HdmiConnector() = default;
  ~HdmiConnector() { reset(); }
  HdmiConnector(const HdmiConnector&) = delete;
  HdmiConnector& operator=(const HdmiConnector&) = delete;

  // Maps the transmitter and its PHY and builds the output. Null on success, else what was wrong (the instance's status text); a
  // failure leaves nothing built.
  [[nodiscard]] const char* build(RegisterWindows& windows, const driver::IPlatformBus& bus, const driver::PlatformDevice& hdmi_node,
                                  driver::ITimeSource& time, driver::IResourceControl& resources, bool delivered);
  HdmiOutput* output() { return output_.get(); }
  HdmiFamily family() const { return family_; }
  // The output first, then the PHY.
  void reset();

 private:
  [[nodiscard]] const char* build_phy(RegisterWindows& windows, const driver::PlatformDevice& phy_node, driver::IRegisterSpace& hdmi,
                                      driver::ITimeSource& time, driver::IResourceControl& resources, HdmiPhy** phy, uint32_t* max_tmds_khz);

  Optional<Hdmi8x60Phy> phy_8x60_;
  Optional<Hdmi8960Phy> phy_8960_;
  Optional<Hdmi8x74Phy> phy_8x74_;
  Optional<Hdmi8996Phy> phy_8996_;
  Optional<Hdmi8998Phy> phy_8998_;
  Optional<HdmiOutput> output_;
  HdmiFamily family_ = HdmiFamily::Msm8x74;
};

}  // namespace hardware::qcom_display
