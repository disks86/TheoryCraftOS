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

// The Qualcomm eDP/DP PHY (`phy-qcom-edp.c` family: SC7280, SC8180X, SC8280XP, SA8775P, X1E80100, Glymur; docs/Hardware/Qualcomm/
// DisplayMdpDpu.md 15.8, tables in DisplayMdpDpu.DpPhy.md section 5 and 6.4):
//  - init (step 1): the PHY's supplies and clocks, the CLK_FWD_CONFIG of V8, the power-up sequence, the AUX configuration of the
//    configuration (AUX_CFG8 0xb7 in DP mode) and the AUX interrupt mask;
//  - power on (steps 2 to 9): CMN_STATUS, the TX LDOs for eDP, spread spectrum, the PLL for the link rate on the V4, V6 and V8 COM
//    register sets, the TX blocks, the VCO divider, the PHY start and the lane-count bias and driver values;
//  - voltage levels at every training adjustment from the DP or eDP tables of the configuration (step 10), power off (step 11).
// It implements IDpPhy for DpLink. This PHY has no AUX recalibration.
//
// Register regions in device-tree order: 0 DP_PHY, 1 TX0, 2 TX1, 3 PLL (COM).
//
// Concurrency: thread context only; the display path serializes the calls, which sleep (20 ms waits in init).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhy.hpp"

namespace hardware::qcom_display {

// `qcom,<soc>-edp-phy` / `-dp-phy` of DpPhy section 5, or nullptr.
const EdpPhyConfig* find_edp_phy_config(StringView compatible);
// The COM register set the version programs (V3 and V4: QMP COM V4, V6: QMP COM V6, V8: DP COM V8).
const EdpComRegs& edp_com_regs(EdpPhyVersion version);

struct EdpPhyBlocks {
  driver::IRegisterSpace& dp_phy;
  driver::IRegisterSpace& tx0;
  driver::IRegisterSpace& tx1;
  driver::IRegisterSpace& pll;
};

class EdpPhy final : public IDpPhy {
 public:
  static constexpr uint32_t kSettleUs = 20'000;                      // the two waits of step 1
  static constexpr uint32_t kCmnPollUs = 5, kCmnTimeoutUs = 200;     // step 2
  static constexpr uint32_t kPollUs = 500, kTimeoutUs = 10'000;      // steps 7 and 9
  static constexpr uint32_t kRestartWaitUs = 100;                    // step 9 (100 .. 1000 µs)

  EdpPhy(const EdpPhyBlocks& blocks, driver::ITimeSource& time, driver::IResourceControl& resources, const driver::PlatformDevice& device,
         const EdpPhyConfig& config)
      : blocks_(blocks), time_(time), resources_(resources), device_(device), config_(config), com_(edp_com_regs(config.version)),
        edp_(config.edp) {}

  // eDP or DP mode (the controller sets it before init; the configuration gives the default). Takes effect at the next init().
  void set_edp_mode(bool edp) { edp_ = edp; }
  bool edp_mode() const { return edp_; }

  [[nodiscard]] DpPhyError init();
  void exit();
  bool initialized() const { return initialized_; }

  [[nodiscard]] bool configure(const DpPhyLink& link) override;
  [[nodiscard]] bool power_on() override;
  void power_off() override;
  [[nodiscard]] bool set_levels(uint8_t swing, uint8_t pre_emphasis) override;

  DpPhyError last_error() const { return error_; }
  bool powered() const { return powered_; }
  uint64_t link_clock_hz() const { return link_hz_; }
  uint64_t pixel_source_hz() const { return pixel_hz_; }
  // The TX LDO_CONFIG value of step 2 for the configured rate (0 in DP mode).
  uint32_t ldo_value() const;

 private:
  void ldo();
  void ssc();
  void pll();
  bool fail(DpPhyError e) { error_ = e; return false; }

  EdpPhyBlocks blocks_;
  driver::ITimeSource& time_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  const EdpPhyConfig& config_;
  const EdpComRegs& com_;
  bool edp_;
  uint8_t lanes_ = 0;
  int8_t rate_index_ = -1;
  uint32_t rate_khz_ = 0;
  bool ssc_ = false;
  bool initialized_ = false, powered_ = false;
  uint32_t supplies_on_ = 0, clocks_on_ = 0;
  uint64_t link_hz_ = 0, pixel_hz_ = 0;
  DpPhyError error_ = DpPhyError::None;
};

}  // namespace hardware::qcom_display
