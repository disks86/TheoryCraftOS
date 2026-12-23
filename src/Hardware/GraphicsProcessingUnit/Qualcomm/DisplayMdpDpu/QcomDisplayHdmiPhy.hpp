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

// The HDMI PHYs and PLLs of the Qualcomm HDMI transmitter (docs/Hardware/Qualcomm/DisplayMdpDpu.md 15.7; tables in
// DisplayMdpDpu.HdmiPll.md; the 8996 PLL in DisplayMdpDpu.Algorithms.md section 3):
//  - Hdmi8x60Phy (MSM8x60): the PHY power-up / power-down; the PLL is the SoC's HDMI clock, not part of this PHY;
//  - Hdmi8960Phy (MSM8960, APQ8064): the PHY and the 8960 PLL from the rate lists of HdmiPll section 1, its lock with the lock
//    detector pulses and retries, and its power-down;
//  - Hdmi8x74Phy (MSM8974, APQ8084, MSM8994: "28 nm HPM"): the PHY and the UNI_PLL, VCO 600 .. 1800 MHz behind the post-divider
//    1/2/4/6 and the fixed /5, the fixed VCO lists of HdmiPll section 2 or the SDM calculator with the common tail, the enable with
//    both lock polls, the rate read-back;
//  - Hdmi8996Phy (MSM8996): the post-divider search, loop values, drive levels, programming, lock and power-down of Algorithms 3;
//  - Hdmi8998Phy (MSM8998): the divider search with the lock-compare thresholds and the 8998 programming, lock and power-down.
// Each implements HdmiPhy: the display path calls power_on() between HdmiTx::power_on() and HdmiTx::set_mode(true), and power_off()
// after HdmiTx::power_off() (12.5: the PHY is cut only 20 ms after the controller left HDMI mode).
//
// Resources: every supply and clock that the PHY's device-tree node lists (15.7 names them: 8x60 `core-vdda` / `slave_iface`, 8x74
// `core-vdda`, `vddio` / `iface`, `alt_iface`, 8998 `vddio`, `vcca` / `iface`, `ref`, `xo`); a fixed supply (Unsupported) is left on.
//
// Concurrency: thread context only, serialized by the display path; the calls sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"

namespace hardware::qcom_display {

enum class HdmiPhyError : uint8_t {
  None,
  BadArgument,   // a clock of 0 or one no divider of the PLL reaches
  Resource,      // a supply or clock of the PHY failed
  Timeout,       // a PLL or PHY lock poll ran out (the PLL was switched off again)
  NotReady,      // prepare/enable before a rate was set
};

class HdmiPhy {
 public:
  // Powers the PHY and its PLL for a TMDS character rate of `tmds_hz` (the pixel clock; for HDMI 2.0 scrambled modes above
  // 340 MHz the caller still passes the character rate, the bit clock being ten times it).
  [[nodiscard]] virtual HdmiPhyError power_on(uint64_t tmds_hz) = 0;
  virtual void power_off() = 0;
  bool powered() const { return powered_; }
  // Whether the PLL can make a TMDS character rate close enough to `tmds_hz` (within the 0.5 % the HDMI sink tolerates). The PHYs
  // whose PLL is computed for any rate in their range (8x60's SoC clock, 8996, 8998) take every rate their power_on() takes.
  virtual bool rate_supported(uint64_t tmds_hz) const { return tmds_hz != 0; }

 protected:
  HdmiPhy(driver::ITimeSource& time, driver::IResourceControl& resources, const driver::PlatformDevice& device)
      : time_(time), resources_(resources), device_(device) {}
  ~HdmiPhy() = default;
  [[nodiscard]] HdmiPhyError resources_on();
  void resources_off();

  driver::ITimeSource& time_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  bool powered_ = false;
  uint32_t supplies_on_ = 0, clocks_on_ = 0;
};

// ---- 8x60

class Hdmi8x60Phy final : public HdmiPhy {
 public:
  static constexpr uint32_t kResetPulseUs = 10, kPowerDownWaitUs = 10;
  // `phy`: HDMI_8x60 PHY registers; `hdmi`: the HDMI core (HDMI_PHY_CTRL for the software reset of the power-down).
  Hdmi8x60Phy(driver::IRegisterSpace& phy, driver::IRegisterSpace& hdmi, driver::ITimeSource& time, driver::IResourceControl& resources,
              const driver::PlatformDevice& device)
      : HdmiPhy(time, resources, device), phy_(phy), hdmi_(hdmi) {}

  [[nodiscard]] HdmiPhyError power_on(uint64_t tmds_hz) override;
  void power_off() override;

 private:
  driver::IRegisterSpace& phy_;
  driver::IRegisterSpace& hdmi_;
};

// ---- 8960

// The HDMI sink's TMDS clock tolerance: a rate within 0.5 % (5 / 1000) of the mode's pixel clock is taken.
inline constexpr uint64_t kHdmiRateTolerancePerMille = 5;

// HdmiPll section 1: the smallest table rate not below `tmds_hz` (above 154 MHz: 154 MHz, below 25.2 MHz: 25.2 MHz); index into
// hdmi_pll_data::kPll8960Rates, -1 for 0 Hz.
[[nodiscard]] int32_t hdmi_8960_pll_entry(uint64_t tmds_hz);

class Hdmi8960Phy final : public HdmiPhy {
 public:
  static constexpr uint32_t kLockdetPulseUs = 10, kResetPulseUs = 10, kPwrdnWaitUs = 10;
  static constexpr uint32_t kLockPolls = 1000, kLockPollUs = 1, kLockRetries = 10, kRetryWaitUs = 350;

  Hdmi8960Phy(driver::IRegisterSpace& phy, driver::IRegisterSpace& pll, driver::ITimeSource& time, driver::IResourceControl& resources,
              const driver::PlatformDevice& device)
      : HdmiPhy(time, resources, device), phy_(phy), pll_(pll) {}

  // The supplies and clocks, the PLL rate list, the PLL enable (steps 1 to 4), then the PHY power-up.
  [[nodiscard]] HdmiPhyError power_on(uint64_t tmds_hz) override;
  // A rate of the HdmiPll section 1 list within 0.5 % (the PLL has no other rates).
  bool rate_supported(uint64_t tmds_hz) const override;
  // The PLL disable (step 5), the PHY power-down (REG2 = 0x7f), the supplies and clocks.
  void power_off() override;

  [[nodiscard]] HdmiPhyError pll_set_rate(uint64_t tmds_hz);
  [[nodiscard]] HdmiPhyError pll_enable();
  void pll_disable();
  void phy_power_up();
  void phy_power_down();
  uint32_t pll_rate_hz() const { return rate_hz_; }
  bool pll_enabled() const { return pll_on_; }

 private:
  void pulse_lockdet();

  driver::IRegisterSpace& phy_;
  driver::IRegisterSpace& pll_;
  uint32_t rate_hz_ = 0;
  bool pll_on_ = false;
};

// ---- 8x74 (28 nm HPM)

inline constexpr uint64_t kHdmiHpmVcoMinHz = 600'000'000, kHdmiHpmVcoMaxHz = 1'800'000'000;
inline constexpr uint64_t kHdmiHpmRefHz = 19'200'000, kHdmiHpmFrefHz = 38'400'000;   // the reference doubler is on

struct HdmiHpmRate {
  uint64_t vco_hz = 0;
  uint8_t post_div = 1;        // 1, 2, 4 or 6
  uint8_t post_div_code = 0;   // UNI_PLL POSTDIV1_CFG [1:0]: 0 = /1, 1 = /2, 2 = /4, 3 = /6
};
// The smallest post-divider whose VCO (pixel * 5 * divider) lies in 600 .. 1800 MHz.
[[nodiscard]] bool hdmi_hpm_rate(uint64_t pixel_hz, HdmiHpmRate* out);

// The calculator's SDM values (15.7 8x74 step 3).
struct HdmiHpmSdm {
  uint32_t dc_offset = 0;   // SDM_CFG1 = 64 + dc_offset
  uint32_t seed = 0;        // SDM_CFG2/3/4 = bytes 0/1/2
};
[[nodiscard]] HdmiHpmSdm hdmi_hpm_sdm(uint64_t vco_hz);
// Step 5: CAL_CFG11 << 8 | CAL_CFG10 in MHz with the three half-MHz / 810.9 MHz cases.
[[nodiscard]] uint64_t hdmi_hpm_vco_from_registers(uint32_t cal_cfg10, uint32_t cal_cfg11, uint32_t sdm_cfg3);

class Hdmi8x74Phy final : public HdmiPhy {
 public:
  static constexpr uint32_t kGlbWaitUs = 5, kStepWaitUs = 350, kTailWaitUs = 50, kBistWaitUs = 200;
  static constexpr uint32_t kLockPollUs = 100, kLockPolls = 20;   // every 100 µs up to 2 ms

  // `phy`: HDMI_8x74 PHY registers; `pll`: the UNI_PLL (HDMI_28nm_PHY_PLL).
  Hdmi8x74Phy(driver::IRegisterSpace& phy, driver::IRegisterSpace& pll, driver::ITimeSource& time, driver::IResourceControl& resources,
              const driver::PlatformDevice& device)
      : HdmiPhy(time, resources, device), phy_(phy), pll_(pll) {}

  // The supplies and clocks, the PHY power-up, the PLL rate for the pixel clock and the PLL enable.
  [[nodiscard]] HdmiPhyError power_on(uint64_t tmds_hz) override;
  // A post-divider puts the VCO in 600 .. 1800 MHz (hdmi_hpm_rate).
  bool rate_supported(uint64_t tmds_hz) const override;
  // The PLL disable, the PHY power-down (PD_CTRL0 = 0x7f), the supplies and clocks.
  void power_off() override;

  void phy_power_up();
  void phy_power_down();
  // Step 2 (a running PLL is disabled first and enabled again afterwards) and the post-divider.
  [[nodiscard]] HdmiPhyError pll_set_rate(const HdmiHpmRate& rate);
  // Step 4; on a lock time-out the PLL is disabled.
  [[nodiscard]] HdmiPhyError pll_enable();
  void pll_disable();
  bool pll_enabled() const { return pll_on_; }
  uint64_t vco_hz() const { return vco_hz_; }
  // Step 5 from the registers.
  uint64_t read_vco_hz();

 private:
  bool fixed_list(uint64_t vco_hz);
  void calculator(uint64_t vco_hz);
  void common_tail(uint64_t vco_hz);
  bool poll(driver::IRegisterSpace& regs, uint32_t offset);

  driver::IRegisterSpace& phy_;
  driver::IRegisterSpace& pll_;
  uint64_t vco_hz_ = 0;
  bool pll_on_ = false;
};

// ---- 8996 / 8998 (QSERDES)

inline constexpr uint64_t kHdmiQmpVcoMinHz = 8'000'000'000, kHdmiQmpVcoMaxHz = 12'000'000'000;
inline constexpr uint64_t kHdmiQmpRefHz = 19'200'000;
inline constexpr uint64_t kHdmiHighBitClockHz = 3'400'000'000, kHdmiDigBitClockHz = 1'500'000'000, kHdmiMidBitClockHz = 750'000'000;

// (a * b + c) / d with the rounding of Algorithms 3: up only when the remainder exceeds half the divisor.
constexpr uint64_t hdmi_div_round_half_down(uint64_t dividend, uint64_t divisor) {
  const uint64_t q = dividend / divisor, r = dividend % divisor;
  return q + (r > divisor / 2);
}

struct HdmiQmpPll {
  uint64_t bclk_hz = 0, vco_hz = 0;
  uint32_t vco_ratio = 0, tx_band = 0, hsclk_divsel = 0;
  bool half_rate = false;
  uint32_t dec_start = 0, frac_start = 0, cpctrl = 0, rctrl = 0, cctrl = 0, integloop_gain = 0, pll_cmp = 0;
  uint32_t svs_mode_clk_sel = 0, hsclk_sel = 0, phy_mode = 0;
  // Per-lane drive values (8996: TX_DRV_LVL, TX_EMP_POST1_LVL, VMODE_CTRL1, VMODE_CTRL2; 8998: DRV_LVL, EMP_POST1_LVL,
  // PRE_DRIVER_1, PRE_DRIVER_2, DRV_LVL_RES_CODE_OFFSET).
  uint8_t lane[5][4] = {};
};

// Algorithms 3 for the pixel clock (bit clock = 10 * pixel). False: no clock, or no VCO in 8 .. 12 GHz even at half rate.
[[nodiscard]] bool hdmi_8996_pll(uint64_t pixel_hz, HdmiQmpPll* out);
// 15.7 8998 steps 1 to 7 for the TMDS character rate (clamped to 25 .. 600 MHz).
inline constexpr uint64_t kHdmi8998MinTmdsHz = 25'000'000, kHdmi8998MaxTmdsHz = 600'000'000;
[[nodiscard]] bool hdmi_8998_pll(uint64_t tmds_hz, HdmiQmpPll* out);

struct HdmiQmpPhyBlocks {
  driver::IRegisterSpace& phy;   // HDMI_8996_PHY or HDMI_8998_PHY
  driver::IRegisterSpace& com;   // QSERDES_COM (HDMI_PHY_QSERDES_COM or HDMI_8998_PHY_QSERDES_COM)
  driver::IRegisterSpace& tx0;   // per-lane TX blocks
  driver::IRegisterSpace& tx1;
  driver::IRegisterSpace& tx2;
  driver::IRegisterSpace& tx3;
  driver::IRegisterSpace& tx(uint32_t lane) const { return lane == 0 ? tx0 : lane == 1 ? tx1 : lane == 2 ? tx2 : tx3; }
};

class Hdmi8996Phy final : public HdmiPhy {
 public:
  static constexpr uint32_t kPowerDownWaitUs = 500, kCfgWaitUs = 100, kPollUs = 150, kPolls = 100, kRestartUs = 1, kUnprepareUs = 100;

  Hdmi8996Phy(const HdmiQmpPhyBlocks& blocks, driver::ITimeSource& time, driver::IResourceControl& resources, const driver::PlatformDevice& device)
      : HdmiPhy(time, resources, device), b_(blocks) {}

  // The supplies and clocks, set_rate, prepare.
  [[nodiscard]] HdmiPhyError power_on(uint64_t tmds_hz) override;
  // unprepare, the supplies and clocks.
  void power_off() override;

  [[nodiscard]] HdmiPhyError set_rate(uint64_t pixel_hz);
  [[nodiscard]] HdmiPhyError prepare();
  void unprepare();
  bool pll_enabled() const;   // COM_C_READY_STATUS bit 0
  const HdmiQmpPll& pll() const { return pll_; }

 private:
  bool poll(driver::IRegisterSpace& regs, uint32_t offset);

  HdmiQmpPhyBlocks b_;
  HdmiQmpPll pll_{};
  bool rate_set_ = false, prepared_ = false;
};

class Hdmi8998Phy final : public HdmiPhy {
 public:
  static constexpr uint32_t kPowerDownWaitUs = 500, kCfgWaitUs = 100, kPollUs = 150, kPolls = 100, kRestartUs = 1, kUnprepareUs = 100;

  Hdmi8998Phy(const HdmiQmpPhyBlocks& blocks, driver::ITimeSource& time, driver::IResourceControl& resources, const driver::PlatformDevice& device)
      : HdmiPhy(time, resources, device), b_(blocks) {}

  [[nodiscard]] HdmiPhyError power_on(uint64_t tmds_hz) override;
  void power_off() override;

  [[nodiscard]] HdmiPhyError set_rate(uint64_t tmds_hz);
  [[nodiscard]] HdmiPhyError prepare();
  void unprepare();
  const HdmiQmpPll& pll() const { return pll_; }

 private:
  bool poll(driver::IRegisterSpace& regs, uint32_t offset);

  HdmiQmpPhyBlocks b_;
  HdmiQmpPll pll_{};
  bool rate_set_ = false, prepared_ = false;
};

}  // namespace hardware::qcom_display
