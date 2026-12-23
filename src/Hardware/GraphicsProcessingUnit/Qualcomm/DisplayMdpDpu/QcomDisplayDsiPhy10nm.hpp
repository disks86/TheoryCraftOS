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

// The DSI 10 nm PHY and its PLL (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.9, 15.5; DisplayMdpDpu.Algorithms.md 1.3, 2.2): SDM845 /
// SDM670 and MSM8998 (the "old timings" quirk). The device-tree tuning (per-lane rescode offsets, LDO drive level), the PLL with
// the 7 nm divider tree and start values but its own rate tables and register set, the lock (prepare) sequence, spread spectrum,
// save/restore, the bonded use cases, and the PHY enable/disable of 15.5 with the version 3 D-PHY timings.
//
// Register spaces as for the 7 nm family: DSI_10nm_PHY_CMN, DSI_10nm_PHY (five lanes of 0x80), DSI_10nm_PHY_PLL.
//
// Concurrency: as Dsi7nmPhy (thread context only, serialized by the display path; the calls may sleep).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy7nm.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_display {

struct Dsi10nmPhyConfig {
  const char* name;
  uint64_t io_start[2];
  bool old_timings;   // MSM8998: lane 3 TX_DCTRL 0x02 and no I/O freeze release
  uint64_t vco_min_hz, vco_max_hz;
};
// "sdm845" (SDM845 and SDM670) or "msm8998" (case ignored).
const Dsi10nmPhyConfig* find_dsi_10nm_phy_config(StringView name);
int32_t dsi_10nm_phy_index(const Dsi10nmPhyConfig& config, uint64_t base);

// 15.5 tuning inputs.
inline constexpr uint32_t kDsi10nmLanes = 5;
struct Dsi10nmTuning {
  uint8_t rescode_top[kDsi10nmLanes] = {};   // 6-bit two's complement of -32 .. 31
  uint8_t rescode_bot[kDsi10nmLanes] = {};
  uint8_t vreg = 0x58 | 1;                   // 0x58 | LDO level (default 400 mV = level 1)
};
// From the device tree's values: `top`/`bottom` per lane (absent: all 0), `ldo_mv` (0: absent, the 400 mV default). False for an
// offset outside -32 .. 31, a lane count other than 5, or a drive level other than 375 .. 500 mV in 25 mV steps.
[[nodiscard]] bool make_dsi_10nm_tuning(ArrayView<const int32_t> top, ArrayView<const int32_t> bottom, uint32_t ldo_mv, Dsi10nmTuning* out);

// 2.2 rate values.
struct Dsi10nmPllValues {
  uint32_t decimal, frac;
  uint8_t prop_gain;        // 8 / 10 / 12 by rate (see the class comment on what reaches the register)
  uint8_t clock_inverters;  // 8 below 1.1 GHz, else 0
};
Dsi10nmPllValues compute_dsi_10nm_pll(uint64_t vco_hz);

struct Dsi10nmPhyRequest {
  uint64_t bit_hz = 0;
  uint64_t escape_hz = 19'200'000;
  DsiPhyUsecase usecase = DsiPhyUsecase::Standalone;
  Dsi7nmDividers dividers;   // the same tree as 7 nm (D-PHY only: the 10 nm PHY has no C-PHY mode)
  Dsi7nmSsc ssc;
};

// The PLL writes PLL_PROP_GAIN_RATE_1 = 0x08 with the frequency-independent registers, as Linux does; Linux computes the
// rate-dependent gain of 2.2 but never writes it (compute_dsi_10nm_pll still gives it).
class Dsi10nmPhy {
 public:
  static constexpr uint32_t kRefgenPollUs = 5, kRefgenTimeoutUs = 1000;
  static constexpr uint32_t kLockPollUs = 100, kLockTimeoutUs = 5000;

  Dsi10nmPhy(driver::IRegisterSpace& cmn, driver::IRegisterSpace& lanes, driver::IRegisterSpace& pll, driver::ITimeSource& time,
             const Dsi10nmPhyConfig& config, const Dsi10nmTuning& tuning)
      : cmn_(cmn), lanes_(lanes), pll_(pll), time_(time), config_(config), tuning_(tuning) {}

  void set_slave(Dsi10nmPhy* slave) { slave_ = slave; }

  // 15.5 steps 1 to 7, then (not on a bonded slave) the PLL rate.
  [[nodiscard]] DsiPhyError enable(const Dsi10nmPhyRequest& request, DsiPhyTiming* timing);
  void disable();

  [[nodiscard]] DsiPhyError set_rate(const Dsi7nmDividers& dividers, const Dsi7nmSsc& ssc);
  // Bias on (and the slave's), the set-rate again, PLL_CNTRL = 1, lock, the global clocks and resync FIFOs. A lock time-out
  // switches the PLL and both biases off again.
  [[nodiscard]] DsiPhyError prepare();
  void unprepare();
  bool prepared() const { return prepared_; }
  bool enabled() const { return enabled_; }

  void save_state();
  [[nodiscard]] DsiPhyError restore_state();

 private:
  bool valid(const Dsi7nmDividers& d) const;
  [[nodiscard]] DsiPhyError program_vco(uint64_t vco_hz, const Dsi7nmSsc& ssc);
  void write_dividers(const Dsi7nmDividers& d);
  void bias_on();
  void bias_off();
  void cmn_update(uint32_t offset, uint32_t mask, uint32_t value);

  driver::IRegisterSpace& cmn_;
  driver::IRegisterSpace& lanes_;
  driver::IRegisterSpace& pll_;
  driver::ITimeSource& time_;
  const Dsi10nmPhyConfig& config_;
  Dsi10nmTuning tuning_;
  Dsi10nmPhy* slave_ = nullptr;
  DsiPhyUsecase usecase_ = DsiPhyUsecase::Standalone;
  bool enabled_ = false;
  bool prepared_ = false;
  Dsi7nmSsc ssc_{};
  bool have_state_ = false;
  Dsi7nmDividers saved_{};
};

}  // namespace hardware::qcom_display
