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

// The DSI 28 nm PHY and PLL (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.9, 15.6 "28 nm"; DisplayMdpDpu.Algorithms.md 1.1, 2.4): the
// variants HPM (MSM8974, APQ8084), HPM family B, LP (MSM8916), 8226 and 8937, the divider tree (post-divider 1 and the byte mux,
// post-divider 3 for the pixel clock), the loop-filter table and the fractional / integer feedback values, the write order, the
// three lock sequences, and the PHY enable/disable with the version 1 D-PHY timings and both regulator modes.
//
// Register spaces as the device tree gives them: `dsi_phy` (DSI_28nm_PHY), `dsi_phy_regulator` (DSI_28nm_PHY_REGULATOR) and
// `dsi_pll` (DSI_28nm_PHY_PLL).
//
// Concurrency: thread context only, serialized by the display path; the calls sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy7nm.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_display {

enum class Dsi28nmVariant : uint8_t { Hpm, HpmFamilyB, Lp, M8226, M8937 };

struct Dsi28nmPhyConfig {
  const char* name;
  Dsi28nmVariant variant;
  uint64_t io_start[2];
  uint8_t io_count;
};
// "hpm", "hpm-fam-b", "lp", "8226", "8937" (case ignored).
const Dsi28nmPhyConfig* find_dsi_28nm_phy_config(StringView name);
int32_t dsi_28nm_phy_index(const Dsi28nmPhyConfig& config, uint64_t base);
// The variants with the LP behaviour (LP and 8937): the LP lock sequence, the 1 ms wait of the write order, LDO_CNTRL 0x05.
constexpr bool dsi_28nm_lp(Dsi28nmVariant v) { return v == Dsi28nmVariant::Lp || v == Dsi28nmVariant::M8937; }

inline constexpr uint64_t kDsi28nmVcoMinHz = 350'000'000, kDsi28nmVcoMaxHz = 750'000'000;

// The divider tree of 2.4.
struct Dsi28nmDividers {
  uint64_t vco_hz = 0;
  bool indirect = false;      // VREG_CFG POSTDIV1_BYPASS_B: byte = VCO / (2 * postdiv1) / 4 instead of VCO / 4
  uint8_t postdiv1 = 1;       // 1 .. 16 (POSTDIV1_CFG [3:0] = value - 1)
  uint16_t postdiv3 = 1;      // 1 .. 256 (POSTDIV3_CFG [7:0] = value - 1)
  uint64_t byte_hz = 0, pixel_hz = 0;
};
// The VCO from the byte clock: VCO / 4 when that lies in 350 .. 750 MHz, else the smallest post-divider 1 that brings
// 8 * byte * postdiv1 into the range; the pixel divider ceil(VCO / pixel) (at most 256).
[[nodiscard]] DsiPhyError choose_dsi_28nm_dividers(uint64_t byte_hz, uint64_t pixel_hz, Dsi28nmDividers* out);

// The rate values of 2.4.
struct Dsi28nmPllValues {
  uint8_t lpfr;              // LPFR_CFG
  bool fractional;
  uint8_t refclk_cfg;        // DBLR in fractional mode
  uint8_t sdm_cfg0;          // BYP | BYP_DIV (integer mode), 0 (fractional)
  uint8_t dc_offset;         // SDM_CFG1 DC_OFFSET
  uint8_t sdm_cfg2, sdm_cfg3;
  uint8_t cal_cfg10, cal_cfg11;
  uint64_t generated_vco_hz;
};
// False for a rate outside 350 .. 750 MHz.
[[nodiscard]] bool compute_dsi_28nm_pll(uint64_t vco_hz, Dsi28nmPllValues* out);

struct Dsi28nmPhyRequest {
  uint64_t bit_hz = 0;
  uint64_t escape_hz = 19'200'000;
  DsiPhyUsecase usecase = DsiPhyUsecase::Standalone;
  bool regulator_ldo_mode = false;   // the device tree's LDO-mode flag
  Dsi28nmDividers dividers;          // ignored on a bonded slave
};

class Dsi28nmPhy {
 public:
  Dsi28nmPhy(driver::IRegisterSpace& phy, driver::IRegisterSpace& regulator, driver::IRegisterSpace& pll, driver::ITimeSource& time,
             const Dsi28nmPhyConfig& config, uint8_t index)
      : phy_(phy), regulator_(regulator), pll_(pll), time_(time), config_(config), index_(index) {}

  // 15.6 steps 1 to 7, then (not on a bonded slave) the PLL rate and dividers.
  [[nodiscard]] DsiPhyError enable(const Dsi28nmPhyRequest& request, DsiPhyTiming* timing);
  // 15.6 step 8.
  void disable();

  // 2.4: the rate registers in their write order, then the dividers.
  [[nodiscard]] DsiPhyError set_rate(const Dsi28nmDividers& dividers);
  // 2.4 lock: HPM (three tries of the power-up with two lock attempts each), 8226 (seven attempts), LP (one). A PLL that does not
  // lock is powered down again (GLB_CFG = 0).
  [[nodiscard]] DsiPhyError prepare();
  void unprepare();
  bool prepared() const { return prepared_; }
  bool enabled() const { return enabled_; }

  // Power collapse: the last set rate and dividers are written again.
  [[nodiscard]] DsiPhyError restore_state();

 private:
  void software_reset();
  [[nodiscard]] bool poll_ready(uint32_t reads, uint32_t interval_us);
  [[nodiscard]] bool lock_hpm_once();
  [[nodiscard]] bool lock_8226();
  [[nodiscard]] bool lock_lp();
  void write_dividers(const Dsi28nmDividers& d);
  [[nodiscard]] DsiPhyError program(const Dsi28nmDividers& d);

  driver::IRegisterSpace& phy_;
  driver::IRegisterSpace& regulator_;
  driver::IRegisterSpace& pll_;
  driver::ITimeSource& time_;
  const Dsi28nmPhyConfig& config_;
  uint8_t index_;
  DsiPhyUsecase usecase_ = DsiPhyUsecase::Standalone;
  bool enabled_ = false;
  bool prepared_ = false;
  bool have_state_ = false;
  Dsi28nmDividers saved_{};
};

}  // namespace hardware::qcom_display
