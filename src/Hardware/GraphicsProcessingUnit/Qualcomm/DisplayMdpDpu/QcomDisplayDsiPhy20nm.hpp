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

// The DSI 20 nm PHY and PLL of MSM8994 (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.9, 15.6 "20 nm"; DisplayMdpDpu.Algorithms.md 1.1,
// 2.5): the PHY enable/disable in LDO and DCDC regulator mode with the version 1 D-PHY timings, the divider tree (direct or indirect
// byte mux with the N divider, HR_OCLK2 fixed at 4, HR_OCLK3 for the pixel clock), the rate values, the enable sequence (common blocks,
// loop bandwidth, rate, first lock with calibration or re-lock with the saved calibration codes), the bonded handling of the second
// PLL's common block, and disable / power-down.
//
// Register spaces as the device tree gives them: `dsi_phy` (DSI_20nm_PHY), `dsi_phy_regulator` (DSI_20nm_PHY_REGULATOR) and
// `dsi_pll` (the PLL block of Algorithms 2.5, which no rules-ng companion describes).
//
// Concurrency: thread context only; the display path serializes every call. The calls sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy7nm.hpp"

namespace hardware::qcom_display {

inline constexpr uint64_t kDsi20nmPhyIoStart[2] = {0xfd998500, 0xfd9a0500};
// The PHY index of the instance whose `dsi_phy` region starts at `base`; -1 for another address.
int32_t dsi_20nm_phy_index(uint64_t base);

inline constexpr uint64_t kDsi20nmVcoMinHz = 300'000'000, kDsi20nmVcoMaxHz = 1'500'000'000;
inline constexpr uint64_t kDsi20nmRefHz = 19'200'000;

// The PLL block offsets of Algorithms 2.5.
namespace dsi_20nm_pll {
inline constexpr uint32_t kSysClkCtrl = 0x000, kPllVcotailEn = 0x004, kCmnMode = 0x008, kIeTrim = 0x00c, kIpTrim = 0x010, kPllCntrl = 0x014,
                          kPllPhselControl = 0x018, kIptatTrimVccaTxSel = 0x01c, kPllIpSeti = 0x024, kPllBkgKvcoCalEn = 0x02c,
                          kBiasEnClkbuflrEn = 0x030, kPllCpSeti = 0x034, kPllIpSetp = 0x038, kPllCpSetp = 0x03c, kSysclkEnSelTxband = 0x048,
                          kResetsmCntrl = 0x04c, kResetsmCntrl2 = 0x050, kResetsmCntrl3 = 0x054, kDivRef1 = 0x060, kDivRef2 = 0x064,
                          kKvcoCount1 = 0x068, kKvcoCalCntrl = 0x070, kKvcoCode = 0x074, kVrefCfg3 = 0x080, kPlllockCmp1 = 0x090,
                          kPlllockCmp2 = 0x094, kPlllockCmp3 = 0x098, kPlllockCmpEn = 0x09c, kPllVcoTune = 0x0a8, kDecStart1 = 0x0ac,
                          kSscEnCenter = 0x0b4, kFauxEn = 0x0fc, kDivFracStart1 = 0x100, kDivFracStart2 = 0x104, kDivFracStart3 = 0x108,
                          kDecStart2 = 0x10c, kPllRxtxepclkEn = 0x110, kPllCrctrl = 0x114, kLowPowerRoControl = 0x13c,
                          kPostDividerControl = 0x140, kHrOclk2Divider = 0x144, kHrOclk3Divider = 0x148, kResetSm = 0x150,
                          kCoreVcoTune = 0x160, kCoreKvcoCode = 0x168;
inline constexpr uint32_t kLength = 0x16c;
// POST_DIVIDER_CONTROL: N [3:0], mux select (1 indirect) bit 5, bit 7 set with every mux write.
inline constexpr uint32_t kPostDivNMask = 0x0f, kPostDivIndirect = 1u << 5, kPostDivMuxWrite = 1u << 7;
// RESET_SM: bit 5 locked, bit 6 ready.
inline constexpr uint32_t kResetSmLocked = 1u << 5, kResetSmReady = 1u << 6;
}  // namespace dsi_20nm_pll

// The divider tree of 2.5. Bit clock = VCO (direct) or VCO / N / 2 (indirect); byte = bit / 8 (HR_OCLK2 /4 then /2);
// pixel = VCO / HR_OCLK3 / 2.
struct Dsi20nmDividers {
  uint64_t vco_hz = 0;
  bool indirect = false;
  uint8_t n = 1;              // 1 .. 15 (POST_DIVIDER_CONTROL [3:0] holds the divider)
  uint8_t pixel_div = 1;      // 1 .. 255 (HR_OCLK3_DIVIDER = value - 1)
  uint64_t byte_hz = 0, pixel_hz = 0;
};
// The direct path when 8 * byte lies in 300 MHz .. 1.5 GHz, else the smallest N whose VCO (16 * N * byte) does; the pixel divider
// ceil(VCO / (2 * pixel)).
[[nodiscard]] DsiPhyError choose_dsi_20nm_dividers(uint64_t byte_hz, uint64_t pixel_hz, Dsi20nmDividers* out);

// The rate values of 2.5 (register values as written).
struct Dsi20nmPllValues {
  uint8_t dec_start1, dec_start2;
  uint8_t div_frac_start1, div_frac_start2, div_frac_start3;
  uint8_t plllock_cmp1, plllock_cmp2, plllock_cmp3;
  uint32_t dec;     // the decimal part
  uint32_t frac;    // 20 bits
  uint64_t generated_vco_hz;   // the read-back formula
};
[[nodiscard]] bool compute_dsi_20nm_pll(uint64_t vco_hz, Dsi20nmPllValues* out);

struct Dsi20nmPhyRequest {
  uint64_t bit_hz = 0;
  uint64_t escape_hz = 19'200'000;
  DsiPhyUsecase usecase = DsiPhyUsecase::Standalone;
  bool regulator_ldo_mode = false;   // the device tree's LDO-mode flag
  Dsi20nmDividers dividers;          // ignored on a bonded slave
};

class Dsi20nmPhy {
 public:
  Dsi20nmPhy(driver::IRegisterSpace& phy, driver::IRegisterSpace& regulator, driver::IRegisterSpace& pll, driver::ITimeSource& time,
             uint8_t index)
      : phy_(phy), regulator_(regulator), pll_(pll), time_(time), index_(index) {}

  // Bonded mode: the other DSI's PLL block, whose common block 1 is programmed before this PLL locks and which is powered down
  // again after the lock and on disable (2.5; downstream: against current leakage while the GDSC toggles).
  void set_second_pll(driver::IRegisterSpace* second) { second_pll_ = second; }

  // 15.6 "20 nm" steps 1 to 5, then (not on a bonded slave) the divider registers. Nothing is written when the request is rejected.
  [[nodiscard]] DsiPhyError enable(const Dsi20nmPhyRequest& request, DsiPhyTiming* timing);
  // 15.6 step 6.
  void disable();

  // The divider registers and the VCO rate the next prepare locks at (the downstream set-rate only records the rate).
  [[nodiscard]] DsiPhyError set_rate(const Dsi20nmDividers& dividers);
  // 2.5 steps 1 to 6: the first lock at a rate calibrates (the codes are saved), a later lock at the same rate uses the saved codes.
  // RESET_SM bit 5 then bit 6, each read up to 16 times 1 ms apart (15 ms). A PLL that does not lock is powered down again.
  [[nodiscard]] DsiPhyError prepare();
  // 2.5 step 7.
  void unprepare();
  bool prepared() const { return prepared_; }
  bool enabled() const { return enabled_; }
  bool calibrated() const { return calibrated_; }
  uint32_t saved_kvco_code() const { return saved_kvco_; }
  uint32_t saved_vco_tune() const { return saved_tune_; }

  // Power collapse: the divider registers are written again (the rate registers are written by every prepare).
  [[nodiscard]] DsiPhyError restore_state();

 private:
  void common_block_1(driver::IRegisterSpace& pll);
  void power_down(driver::IRegisterSpace& pll);
  [[nodiscard]] bool poll(uint32_t bit);
  [[nodiscard]] bool start_and_wait();
  void write_dividers(const Dsi20nmDividers& d);

  driver::IRegisterSpace& phy_;
  driver::IRegisterSpace& regulator_;
  driver::IRegisterSpace& pll_;
  driver::ITimeSource& time_;
  driver::IRegisterSpace* second_pll_ = nullptr;
  uint8_t index_;
  DsiPhyUsecase usecase_ = DsiPhyUsecase::Standalone;
  bool enabled_ = false;
  bool prepared_ = false;
  bool have_state_ = false;
  bool calibrated_ = false;
  uint64_t locked_vco_hz_ = 0;   // the rate the saved calibration codes belong to
  uint32_t saved_kvco_ = 0, saved_tune_ = 0;
  Dsi20nmDividers saved_{};
};

}  // namespace hardware::qcom_display
