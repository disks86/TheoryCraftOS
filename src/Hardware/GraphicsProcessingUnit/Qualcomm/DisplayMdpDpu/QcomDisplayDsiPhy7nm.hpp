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

// The DSI 7 nm family PHY and its PLL (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.7, 7.9, 15.4; DisplayMdpDpu.Algorithms.md 1.4, 1.5,
// 2.1): the PHY configurations of 7.9 (generation V4_0 .. V7_2, VCO range, instances), the divider choice for a byte and a pixel
// clock, the decimal/fraction start values and the generation tables, the PLL set-rate, lock (prepare) and unprepare sequences with
// the bias reference count, spread spectrum, the state save/restore across power collapse, the bonded (dual DSI) use cases, and
// the PHY enable/disable of 15.4 with the D-PHY (v4) and C-PHY timings.
//
// Three register spaces as the device tree gives them: `dsi_phy` (DSI_7nm_PHY_CMN), `dsi_phy_lane` (DSI_7nm_PHY, five lanes of 0x80)
// and `dsi_pll` (DSI_7nm_PHY_PLL).
//
// Concurrency: none of this runs in an interrupt routine. The display path that owns the PHYs (both of a bonded pair) serializes
// every call; the calls may sleep (ITimeSource::delay_us).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhyTiming.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_display {

enum class Dsi7nmGeneration : uint8_t { V4_0, V4_1, V4_2, V4_3, V5_2, V7_2 };

// One row of the 7 nm family table of 7.9.
struct Dsi7nmPhyConfig {
  const char* name;
  Dsi7nmGeneration generation;
  uint64_t io_start[2];   // PHY0 / PHY1 (`dsi_phy` region)
  uint8_t io_count;
  uint64_t vco_min_hz, vco_max_hz;
};

// By the row's name: "7nm" (SC7180, SM8250, SM6350 and others), "sm6375", "sm8150", "sc7280", "sm8350", "sa8775p", "sm8450", "sm8550",
// "sm8650", "sar2130p", "milos", "sm8750", "kaanapali" (case ignored). Null for any other.
const Dsi7nmPhyConfig* find_dsi_7nm_phy_config(StringView name);
// The PHY index (0 or 1) of the instance whose `dsi_phy` region starts at `base`; -1 when the row does not list it.
int32_t dsi_7nm_phy_index(const Dsi7nmPhyConfig& config, uint64_t base);

enum class DsiPhyError : uint8_t {
  None,
  BadArgument,   // no clock, a divider or rate the tree cannot produce, a timing value that does not fit its register
  OutOfRange,    // the timing generator found no range (DsiPhyTimingError::OutOfRange)
  Timeout,       // the reference generator never became ready, or the PLL did not lock (the step was undone)
  NotReady,      // a PLL operation before the PHY was enabled, or a restore without a saved state
};

enum class DsiPhyUsecase : uint8_t { Standalone, BondedMaster, BondedSlave };

// The divider tree of 2.1 for one byte clock and one pixel clock.
struct Dsi7nmDividers {
  uint64_t vco_hz = 0;
  uint8_t out_div_log2 = 0;   // PLL_OUTDIV_RATE [1:0]: divider 1, 2, 4, 8
  uint8_t bit_div = 1;        // CMN_CLK_CFG0 [3:0], 1 .. 15 (one-based: the register holds the divider)
  uint8_t pixel_div = 1;      // CMN_CLK_CFG0 [7:4], 1 .. 15
  uint8_t dsiclk_sel = 0;     // CMN_CLK_CFG1 DSICLK_SEL: D-PHY 0 pll_bit, 1 pll_by_2_bit; C-PHY 3 (post_out_div)
  uint64_t byte_hz = 0;       // what the tree gives
  uint64_t pixel_hz = 0;
};
// The bit clock (8 or 7 times the byte clock) made with the smallest bit divider and, for it, the smallest out divider whose VCO
// rate lies inside the PHY's range; the pixel divider ceil(parent / pixel) from whichever D-PHY parent comes closer (not above) to
// the request (pll_bit on a tie). BadArgument when no combination reaches the VCO range or the pixel divider would exceed 15.
[[nodiscard]] DsiPhyError choose_dsi_7nm_dividers(const Dsi7nmPhyConfig& config, uint64_t byte_hz, uint64_t pixel_hz, bool cphy,
                                                  Dsi7nmDividers* out);
// The same choice for any PLL with this tree (the 10 nm PLL, Algorithms 2.2) and VCO range.
[[nodiscard]] DsiPhyError choose_dsi_pll_dividers(uint64_t vco_min_hz, uint64_t vco_max_hz, uint64_t byte_hz, uint64_t pixel_hz, bool cphy,
                                                  Dsi7nmDividers* out);

// The rate-dependent values of 2.1.
struct Dsi7nmPllValues {
  uint32_t decimal;              // PLL_DECIMAL_DIV_START_1
  uint32_t frac;                 // 18 bits: FRAC_DIV_START_LOW_1 [7:0], MID_1 [15:8], HIGH_1 [17:16]
  uint8_t clock_inverters;       // PLL_CLOCK_INVERTERS_1
  uint8_t analog_controls_five;  // ANALOG_CONTROLS_FIVE_1
  uint8_t vco_config;            // VCO_CONFIG_1
};
Dsi7nmPllValues compute_dsi_7nm_pll(Dsi7nmGeneration generation, uint64_t vco_hz);
// 2.1 read back: dec * 38.4 MHz + 38.4 MHz * frac / 2^18.
uint64_t dsi_7nm_vco_from_registers(uint32_t decimal, uint32_t frac);

// 2.1 step 4 (Linux never enables it; the defaults are those of the companion).
struct Dsi7nmSsc {
  bool enable = false;
  bool center = false;
  uint32_t frequency_hz = 31'500;
  uint32_t offset_ppm = 4'800;
  uint32_t adjust_period = 2;
};
struct Dsi7nmSscValues {
  uint32_t period;      // DIV_PER_LOW/HIGH_1
  uint32_t step_size;   // STEPSIZE_LOW/HIGH_1
};
[[nodiscard]] bool compute_dsi_7nm_ssc(const Dsi7nmSsc& ssc, uint64_t dec_x, Dsi7nmSscValues* out);

// 15.4 inputs.
struct Dsi7nmPhyRequest {
  uint64_t bit_hz = 0;          // lane bit (D-PHY) or symbol (C-PHY) rate
  uint64_t escape_hz = 19'200'000;
  bool cphy = false;
  DsiPhyUsecase usecase = DsiPhyUsecase::Standalone;
  bool continuous_clock = false;
  Dsi7nmDividers dividers;      // the PLL rate (ignored on a bonded slave, whose bit clock comes from the master)
  Dsi7nmSsc ssc;
};

// The analog values of 15.4 step 2.
struct Dsi7nmAnalog {
  uint8_t vreg_ctrl_0, vreg_ctrl_1, str_swi_cal_sel, hstx_str_ctrl_0, pemph_ctrl_0, rescode_top, rescode_bot, lane_ctrl0;
};
Dsi7nmAnalog dsi_7nm_analog(Dsi7nmGeneration generation, bool cphy, bool low_rate, uint8_t phy_index);

class Dsi7nmPhy {
 public:
  static constexpr uint32_t kRefgenPollUs = 5, kRefgenTimeoutUs = 1000, kRefgenRequestUs = 500;   // 15.4 step 1
  static constexpr uint32_t kLockPollUs = 100, kLockTimeoutUs = 5000;                              // 2.1 prepare step 3
  static constexpr uint64_t kLowRateBitHz = 1'500'000'000;                                         // 15.4 step 2 `lt`

  Dsi7nmPhy(driver::IRegisterSpace& cmn, driver::IRegisterSpace& lanes, driver::IRegisterSpace& pll, driver::ITimeSource& time,
            const Dsi7nmPhyConfig& config, uint8_t index)
      : cmn_(cmn), lanes_(lanes), pll_(pll), time_(time), config_(config), index_(index) {}

  const Dsi7nmPhyConfig& config() const { return config_; }
  uint8_t index() const { return index_; }
  // A bonded master's slave: the PLL steps of 2.1 marked "and the slave" also act on it.
  void set_slave(Dsi7nmPhy* slave) { slave_ = slave; }

  // 15.4 steps 0 to 10, then (not on a bonded slave) the PLL rate of 2.1 with the dividers. `timing` gets the shared timings the
  // host needs (clk_pre, clk_post, byte_intf_clk_div_2); may be null.
  [[nodiscard]] DsiPhyError enable(const Dsi7nmPhyRequest& request, DsiPhyTiming* timing);
  // 15.4 disable.
  void disable();
  // 15.4 step 10.
  void set_continuous_clock(bool on);

  // 2.1 set-rate (bias, commit, frequency-independent registers, spread spectrum) and the divider registers.
  [[nodiscard]] DsiPhyError set_rate(const Dsi7nmDividers& dividers, bool cphy, const Dsi7nmSsc& ssc);
  // 2.1 prepare (lock); on a lock time-out everything it switched on is switched off again.
  [[nodiscard]] DsiPhyError prepare();
  void unprepare();
  bool prepared() const { return prepared_; }

  // 2.1 power collapse: save the dividers and the VCO rate; restore writes them back and repeats the set-rate.
  void save_state();
  [[nodiscard]] DsiPhyError restore_state();

  bool enabled() const { return enabled_; }
  int32_t bias_users() const { return bias_users_; }

 private:
  void bias_on();
  void bias_off();
  void cmn_update(uint32_t offset, uint32_t mask, uint32_t value);
  void pll_update(uint32_t offset, uint32_t mask, uint32_t value);
  void write_dividers(const Dsi7nmDividers& dividers);
  bool valid(const Dsi7nmDividers& dividers) const;
  [[nodiscard]] DsiPhyError program_vco(uint64_t vco_hz, bool cphy, const Dsi7nmSsc& ssc);
  void commit(const Dsi7nmPllValues& values, bool cphy);
  void frequency_independent(const Dsi7nmPllValues& values);
  void digital_reset();
  void enable_global_clock();
  bool uses_refgen_request() const;

  driver::IRegisterSpace& cmn_;
  driver::IRegisterSpace& lanes_;
  driver::IRegisterSpace& pll_;
  driver::ITimeSource& time_;
  const Dsi7nmPhyConfig& config_;
  uint8_t index_;
  Dsi7nmPhy* slave_ = nullptr;
  DsiPhyUsecase usecase_ = DsiPhyUsecase::Standalone;
  bool enabled_ = false;
  bool prepared_ = false;
  bool cphy_ = false;
  int32_t bias_users_ = 0;
  Dsi7nmSsc ssc_{};
  // 2.1 state kept for save/restore.
  bool have_state_ = false;
  Dsi7nmDividers saved_{};
};

}  // namespace hardware::qcom_display
