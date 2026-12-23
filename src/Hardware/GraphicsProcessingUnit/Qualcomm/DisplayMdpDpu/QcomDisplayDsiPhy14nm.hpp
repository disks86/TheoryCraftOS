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

// The DSI 14 nm PHY and PLL (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.9, 15.6 "14 nm"; DisplayMdpDpu.Algorithms.md 1.2, 2.3):
// MSM8996, SDM660/SDM630, MSM8953, QCM2290/SM6125 and SM6150. The configuration rows, the divider tree (N1 post-divider for the byte
// clock, the fixed /2 and the N2 post-divider for the pixel clock), the decimal/fraction and lock-comparator values, the VCO and KVCO
// counts, spread spectrum (on by default), the commit sequence, the lock poll, the bonded use cases (the master copies its
// post-dividers to the slave) and the PHY enable/disable with the version 2 D-PHY timings.
//
// Register spaces as the device tree gives them: `dsi_phy` (DSI_14nm_PHY_CMN), `dsi_phy_lane` (DSI_14nm_PHY, five lanes of 0x80, lane
// 4 the clock lane) and `dsi_pll` (DSI_14nm_PHY_PLL).
//
// Concurrency: thread context only; the display path that owns the PHYs (both of a bonded pair) serializes every call. The calls
// sleep (ITimeSource::delay_us).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy7nm.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_display {

// One row of the "Other PHYs" list of 7.9 (14 nm) with the supply of 15.6.
struct Dsi14nmPhyConfig {
  const char* name;
  uint64_t io_start[2];
  uint8_t io_count;
  const char* supply;        // null: the PHY has no supply of its own (QCM2290)
  uint32_t supply_load_ua;
};
// "msm8996", "sdm660", "msm8953", "qcm2290" (also SM6125), "sm6150" (case ignored).
const Dsi14nmPhyConfig* find_dsi_14nm_phy_config(StringView name);
int32_t dsi_14nm_phy_index(const Dsi14nmPhyConfig& config, uint64_t base);

inline constexpr uint64_t kDsi14nmVcoMinHz = 1'300'000'000, kDsi14nmVcoMaxHz = 2'600'000'000;
inline constexpr uint64_t kDsi14nmRefHz = 19'200'000;

// The divider tree of 2.3: VCO -> N1 (CMN_CLK_CFG0 [3:0]) -> /8 = byte; N1 -> /2 -> N2 (CMN_CLK_CFG0 [7:4]) = pixel.
struct Dsi14nmDividers {
  uint64_t vco_hz = 0;
  uint8_t n1 = 1;   // 1 .. 15 (one-based: the register holds the divider)
  uint8_t n2 = 1;   // 1 .. 15
  uint64_t byte_hz = 0, pixel_hz = 0;
};
// The smallest N1 whose VCO (8 * byte * N1) lies in 1.3 .. 2.6 GHz, then N2 = ceil(VCO / N1 / 2 / pixel) (at most 15).
[[nodiscard]] DsiPhyError choose_dsi_14nm_dividers(uint64_t byte_hz, uint64_t pixel_hz, Dsi14nmDividers* out);

// 2.3 spread spectrum (Linux enables it by default with these values).
struct Dsi14nmSsc {
  bool enable = true;
  bool center = false;          // down spread
  uint32_t spread = 5;          // ppm / 1000
  uint32_t frequency_hz = 31'500;
  uint32_t adjust_period = 37;
};

// The rate values of 2.3.
struct Dsi14nmPllValues {
  uint32_t dec_start;           // DEC_START
  uint32_t div_frac_start;      // 20 bits: DIV_FRAC_START1 [7:0], 2 [15:8], 3 [19:16]
  uint32_t plllock_cmp;         // 18 bits: PLLLOCK_CMP1 [7:0], 2 [15:8], 3 [17:16]
  uint8_t plllock_cnt;          // PLLLOCK_CMP_EN [2:1]
  uint32_t vco_div_ref;         // 10 bits (94)
  uint32_t vco_count;           // 16 bits
  uint32_t kvco_div_ref;        // 10 bits (95)
  uint32_t kvco_count;          // 10 bits
  uint32_t ssc_period;          // SSC_PER1/2
  uint32_t ssc_step_size;       // SSC_STEP_SIZE1/2 (low 16 bits)
};
// False for a rate outside 1.3 .. 2.6 GHz.
[[nodiscard]] bool compute_dsi_14nm_pll(uint64_t vco_hz, const Dsi14nmSsc& ssc, Dsi14nmPllValues* out);
// 2.3 KVCO slope: 600 in (1.3, 1.8] GHz, 400 in (1.8, 2.3) GHz, 280 in (2.3, 2.6) GHz, 0 elsewhere.
uint32_t dsi_14nm_kvco_slope(uint64_t vco_hz);
// The read back of DEC_START and DIV_FRAC_START: 19.2 MHz * (dec + frac / 2^20).
uint64_t dsi_14nm_vco_from_registers(uint32_t dec_start, uint32_t div_frac_start);

struct Dsi14nmPhyRequest {
  uint64_t bit_hz = 0;
  uint64_t escape_hz = 19'200'000;
  DsiPhyUsecase usecase = DsiPhyUsecase::Standalone;
  Dsi14nmDividers dividers;      // ignored on a bonded slave
  Dsi14nmSsc ssc;
};

class Dsi14nmPhy {
 public:
  Dsi14nmPhy(driver::IRegisterSpace& cmn, driver::IRegisterSpace& lanes, driver::IRegisterSpace& pll, driver::ITimeSource& time,
             const Dsi14nmPhyConfig& config, uint8_t index)
      : cmn_(cmn), lanes_(lanes), pll_(pll), time_(time), config_(config), index_(index) {}

  // The bonded slave whose post-dividers follow this PHY's (2.3); required before a BondedMaster enable.
  void set_slave(Dsi14nmPhy* slave) { slave_ = slave; }

  // 15.6 steps 1 to 6, then (not on a bonded slave) the PLL rate and post-dividers of 2.3. `timing` gets the timings the host
  // needs (clk_pre, clk_post, clk_pre_inc_by_2); may be null. Nothing is written when the request is rejected.
  [[nodiscard]] DsiPhyError enable(const Dsi14nmPhyRequest& request, DsiPhyTiming* timing);
  // 15.6 step 7.
  void disable();

  // 2.3 commit (common block, software reset, frequency registers, spread spectrum) and the post-dividers (copied to the slave
  // in bonded master mode).
  [[nodiscard]] DsiPhyError set_rate(const Dsi14nmDividers& dividers, const Dsi14nmSsc& ssc);
  // 2.3 lock: VREF_CFG1 = 0x10, CMN_PLL_CNTRL = 1, then RESET_SM_READY_STATUS bit 5 and then bit 0, each read up to 15 times 1 ms
  // apart. A PLL that does not lock is stopped again (CMN_PLL_CNTRL = 0).
  [[nodiscard]] DsiPhyError prepare();
  void unprepare();
  bool prepared() const { return prepared_; }
  bool enabled() const { return enabled_; }

  // Power collapse: save reads the post-dividers back from CMN_CLK_CFG0; restore commits the saved rate again and writes them.
  void save_state();
  [[nodiscard]] DsiPhyError restore_state();
  const Dsi14nmDividers& saved_dividers() const { return saved_; }
  // The row (its supply and load are for the regulator the platform switches on before enable()).
  const Dsi14nmPhyConfig& config() const { return config_; }

 private:
  [[nodiscard]] bool poll_status(uint32_t bit);
  void commit(const Dsi14nmPllValues& v, const Dsi14nmSsc& ssc);
  void write_dividers(uint8_t n1, uint8_t n2);
  void set_lane_timing(uint32_t lane, const DsiPhyTiming& t);

  driver::IRegisterSpace& cmn_;
  driver::IRegisterSpace& lanes_;
  driver::IRegisterSpace& pll_;
  driver::ITimeSource& time_;
  const Dsi14nmPhyConfig& config_;
  uint8_t index_;
  Dsi14nmPhy* slave_ = nullptr;
  DsiPhyUsecase usecase_ = DsiPhyUsecase::Standalone;
  bool enabled_ = false;
  bool prepared_ = false;
  bool have_state_ = false;
  Dsi14nmDividers saved_{};
  Dsi14nmSsc ssc_{};
};

}  // namespace hardware::qcom_display
