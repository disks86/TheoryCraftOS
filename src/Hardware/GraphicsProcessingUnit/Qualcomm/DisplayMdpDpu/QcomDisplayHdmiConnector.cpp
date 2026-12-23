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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiConnector.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiPllData.hpp"

namespace hardware::qcom_display {

namespace {

constexpr StringView kTx8660 = "qcom,hdmi-tx-8660", kTx8960 = "qcom,hdmi-tx-8960";
constexpr StringView kPhy8660 = "qcom,hdmi-phy-8660", kPhy8960 = "qcom,hdmi-phy-8960";
constexpr StringView kPhy8x74[] = {"qcom,hdmi-phy-8x74", "qcom,hdmi-phy-8974", "qcom,hdmi-phy-8084"};
constexpr StringView kPhy8996 = "qcom,hdmi-phy-8996", kPhy8998 = "qcom,hdmi-phy-8998";
constexpr StringView kPhyRegion = "hdmi_phy", kPllRegion = "hdmi_pll";
constexpr StringView kQmpRegions[6] = {"hdmi_pll", "hdmi_tx_l0", "hdmi_tx_l1", "hdmi_tx_l2", "hdmi_tx_l3", "hdmi_phy"};
// The 8960 PLL makes the rates of its list only (HdmiPll section 1); the first entry is the highest.
constexpr uint32_t k8960MaxTmdsKhz = static_cast<uint32_t>(hdmi_pll_data::kPll8960Rates[0].rate_hz / 1000);

// Region `name`, else the `index`-th region; null when neither exists.
const driver::PlatformRange* region(const driver::PlatformDevice& node, StringView name, uint32_t index) {
  if (const driver::PlatformRange* named = node.range(name)) return named;
  return index < node.range_count ? &node.ranges[index] : nullptr;
}

bool any_compatible(const driver::PlatformDevice& node, ArrayView<const StringView> names) {
  for (const StringView& name : names)
    if (node.is_compatible(name)) return true;
  return false;
}

}  // namespace

bool is_hdmi_transmitter(const driver::PlatformDevice& node) {
  for (uint32_t c = 0; c < node.compatible_count; ++c)
    if (node.compatible[c].view().starts_with(kHdmiTxPrefix)) return true;
  return false;
}

const driver::PlatformRange* hdmi_core_range(const driver::PlatformDevice& node) {
  if (const driver::PlatformRange* core = node.range("core_physical")) return core;
  return node.range_count != 0 ? &node.ranges[0] : nullptr;
}

const char* HdmiConnector::build_phy(RegisterWindows& windows, const driver::PlatformDevice& phy_node, driver::IRegisterSpace& hdmi,
                                     driver::ITimeSource& time, driver::IResourceControl& resources, HdmiPhy** phy, uint32_t* max_tmds_khz) {
  *max_tmds_khz = HdmiOutput::kMaxTmdsKhz;
  if (phy_node.is_compatible(kPhy8996) || phy_node.is_compatible(kPhy8998)) {
    driver::IRegisterSpace* spaces[6] = {};
    for (uint32_t r = 0; r < 6; ++r) {
      const driver::PlatformRange* range = region(phy_node, kQmpRegions[r], r);
      if (range == nullptr) [[unlikely]] return "HDMI PHY without its six regions";
      spaces[r] = windows.map(*range);
      if (spaces[r] == nullptr) [[unlikely]] return "HDMI PHY registers could not be mapped";
    }
    const HdmiQmpPhyBlocks blocks{*spaces[5], *spaces[0], *spaces[1], *spaces[2], *spaces[3], *spaces[4]};
    if (phy_node.is_compatible(kPhy8998)) {
      phy_8998_.emplace(blocks, time, resources, phy_node);
      *phy = phy_8998_.get();
    } else {
      phy_8996_.emplace(blocks, time, resources, phy_node);
      *phy = phy_8996_.get();
    }
    return nullptr;
  }
  if (phy_node.is_compatible(kPhy8660)) {
    const driver::PlatformRange* range = region(phy_node, kPhyRegion, 0);
    driver::IRegisterSpace* space = range ? windows.map(*range) : nullptr;
    if (space == nullptr) [[unlikely]] return "HDMI PHY registers could not be mapped";
    phy_8x60_.emplace(*space, hdmi, time, resources, phy_node);
    *phy = phy_8x60_.get();
    return nullptr;
  }
  const bool is_8960 = phy_node.is_compatible(kPhy8960);
  if (!is_8960 && !any_compatible(phy_node, ArrayView<const StringView>(kPhy8x74))) [[unlikely]] return "HDMI PHY not known to this unit";
  const driver::PlatformRange* phy_range = region(phy_node, kPhyRegion, 0);
  const driver::PlatformRange* pll_range = region(phy_node, kPllRegion, 1);
  if (phy_range == nullptr || pll_range == nullptr) [[unlikely]] return "HDMI PHY without its PHY and PLL regions";
  driver::IRegisterSpace* phy_space = windows.map(*phy_range);
  driver::IRegisterSpace* pll_space = windows.map(*pll_range);
  if (phy_space == nullptr || pll_space == nullptr) [[unlikely]] return "HDMI PHY registers could not be mapped";
  if (is_8960) {
    phy_8960_.emplace(*phy_space, *pll_space, time, resources, phy_node);
    *phy = phy_8960_.get();
    *max_tmds_khz = k8960MaxTmdsKhz;
  } else {
    phy_8x74_.emplace(*phy_space, *pll_space, time, resources, phy_node);
    *phy = phy_8x74_.get();
  }
  return nullptr;
}

const char* HdmiConnector::build(RegisterWindows& windows, const driver::IPlatformBus& bus, const driver::PlatformDevice& hdmi_node,
                                 driver::ITimeSource& time, driver::IResourceControl& resources, bool delivered) {
  reset();
  const driver::PlatformRange* core = hdmi_core_range(hdmi_node);
  driver::IRegisterSpace* hdmi = core ? windows.map(*core) : nullptr;
  if (hdmi == nullptr) [[unlikely]] return "HDMI registers could not be mapped";
  const driver::PlatformReference* phy_ref = hdmi_node.reference(driver::PlatformReferenceKind::Phy, "");
  const driver::PlatformDevice* phy_node = phy_ref ? bus.by_phandle(phy_ref->provider) : nullptr;
  if (phy_node == nullptr) [[unlikely]] return "HDMI transmitter without its PHY";
  HdmiPhy* phy = nullptr;
  uint32_t max_tmds_khz = 0;
  if (const char* why = build_phy(windows, *phy_node, *hdmi, time, resources, &phy, &max_tmds_khz); why != nullptr) [[unlikely]] {
    reset();
    return why;
  }
  family_ = hdmi_node.is_compatible(kTx8660) || hdmi_node.is_compatible(kTx8960) ? HdmiFamily::Msm8960 : HdmiFamily::Msm8x74;
  output_.emplace(*hdmi, *phy, time, resources, hdmi_node, family_, delivered, max_tmds_khz);
  return nullptr;
}

void HdmiConnector::reset() {
  output_.reset();
  phy_8x60_.reset();
  phy_8960_.reset();
  phy_8x74_.reset();
  phy_8996_.reset();
  phy_8998_.reset();
}

}  // namespace hardware::qcom_display
