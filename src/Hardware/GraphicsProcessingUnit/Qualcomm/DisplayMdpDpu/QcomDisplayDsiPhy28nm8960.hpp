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

// The DSI 28 nm-8960 PHY and PLL of APQ8064 / MSM8960 (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.9, 15.6 "28 nm-8960";
// DisplayMdpDpu.Algorithms.md 1.1, 2.4.1): the 27 MHz PLL with its feedback divider, the byte divider chosen by bit rate, the
// pixel divider, the lock, power-collapse save/restore, and the PHY enable (regulator, strengths, the hardware calibration, lanes,
// BIST, version 1 timings) and disable.
//
// Register spaces: `dsi_phy` (DSI_28nm_8960_PHY), `dsi_phy_regulator` (DSI_28nm_8960_PHY_MISC) and `dsi_pll` (DSI_28nm_8960_PHY_PLL).
//
// Concurrency: thread context only, serialized by the display path; the calls sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy7nm.hpp"

namespace hardware::qcom_display {

inline constexpr uint64_t kDsi8960VcoMinHz = 600'000'000, kDsi8960VcoMaxHz = 1'200'000'000;
inline constexpr uint64_t kDsi8960PhyBase[2] = {0x4700300, 0x5800300};   // DSI0 / DSI1 (15.6)

struct Dsi8960Dividers {
  uint64_t vco_hz = 0;
  uint8_t byte_factor = 8;     // VCO / byte clock: 64 (bit rate below 125 Mb/s), 32 (below 250), 16 (below 600), else 8; CTRL_9 = factor - 1
  uint16_t pixel_div = 1;      // VCO / pixel clock, 1 .. 256 (CTRL_10 = value - 1)
  uint64_t byte_hz = 0, pixel_hz = 0;
};
[[nodiscard]] DsiPhyError choose_dsi_8960_dividers(uint64_t byte_hz, uint64_t pixel_hz, Dsi8960Dividers* out);
// 2.4.1 step 1: the feedback divider value `fb` (PLL_CTRL_1 = fb & 0xff, PLL_CTRL_2 [2:0] = fb >> 8).
constexpr uint32_t dsi_8960_feedback(uint64_t vco_hz) { return static_cast<uint32_t>((vco_hz / 10) * 27 / (27'000'000 / 10) / 2 - 1); }
// 2.4.1 read back (PLL_CTRL_0.ENABLE set): 27 MHz / (CTRL_3[5:0] + 1) * (fb + 1) * 2.
uint64_t dsi_8960_vco_from_registers(uint32_t ctrl1, uint32_t ctrl2, uint32_t ctrl3);

struct Dsi8960PhyRequest {
  uint64_t bit_hz = 0;
  uint64_t escape_hz = 19'200'000;
  DsiPhyUsecase usecase = DsiPhyUsecase::Standalone;
  Dsi8960Dividers dividers;   // ignored on a bonded slave
};

class Dsi8960Phy {
 public:
  static constexpr uint32_t kCalTriggerUs = 5000, kCalPolls = 5000, kCalPollUs = 1;   // 15.6 step 4
  static constexpr uint32_t kLockPolls = 1000, kLockPollUs = 100;     // 2.4.1 step 3

  Dsi8960Phy(driver::IRegisterSpace& phy, driver::IRegisterSpace& misc, driver::IRegisterSpace& pll, driver::ITimeSource& time)
      : phy_(phy), misc_(misc), pll_(pll), time_(time) {}

  // 15.6 steps 1 to 8 (TIMING_CTRL_3 is written 0, so CLK_ZERO must fit 8 bits), then (not on a bonded slave) the PLL rate and
  // dividers. A calibration that stays busy aborts the enable with the PHY off again.
  [[nodiscard]] DsiPhyError enable(const Dsi8960PhyRequest& request, DsiPhyTiming* timing);
  void disable();

  // 2.4.1 steps 1, 2 and 4 (the feedback, reference and fixed values, the byte and the pixel divider).
  [[nodiscard]] DsiPhyError set_rate(const Dsi8960Dividers& dividers);
  // 2.4.1 step 3; on a time-out the PLL is switched off again.
  [[nodiscard]] DsiPhyError prepare();
  void unprepare();
  bool prepared() const { return prepared_; }
  bool enabled() const { return enabled_; }

  // 2.4.1 step 5 (save does nothing before a rate was set; restore without a save is NotReady).
  void save_state();
  [[nodiscard]] DsiPhyError restore_state();

 private:
  void update(driver::IRegisterSpace& regs, uint32_t offset, uint32_t mask, uint32_t value);
  void program_vco(uint64_t vco_hz);

  driver::IRegisterSpace& phy_;
  driver::IRegisterSpace& misc_;
  driver::IRegisterSpace& pll_;
  driver::ITimeSource& time_;
  DsiPhyUsecase usecase_ = DsiPhyUsecase::Standalone;
  bool enabled_ = false;
  bool prepared_ = false;
  bool have_state_ = false;
  bool saved_valid_ = false;
  uint64_t vco_hz_ = 0;
  uint32_t saved_ctrl8_ = 0, saved_ctrl9_ = 0, saved_ctrl10_ = 0;
};

}  // namespace hardware::qcom_display
