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

// The DP part of the Qualcomm QMP USB/DP combo PHY (docs/Hardware/Qualcomm/DisplayMdpDpu.md 15.8, tables in DisplayMdpDpu.DpPhy.md):
//  - the shared USB/DP common-block init of DpPhy 6.3 (supplies, resets, clocks, DP_COM power-down, reset overrides, Type-C port
//    select and the PHY mode), then the AUX init of 15.8 step 1 for the V3, V4 and V8 PHYs;
//  - power on (steps 2, 3, 6 to 8): the serdes tables for the link rate, the TX tables, TX tuning, the lane/orientation mode, the
//    VCO divider and the PHY start with its status polls;
//  - voltage swing and pre-emphasis (step 4) at every training adjustment, the V3 AUX recalibration (step 9), power off (step 10).
// It implements IDpPhy for DpLink and IDpAuxPhyCalibration for DpAux (V3 only: aux_calibration()).
//
// The combo PHY has no spread-spectrum programming in 15.8: `DpPhyLink::ssc` only tells the sink (DPCD DOWNSPREAD_CTRL) on this PHY.
//
// Register blocks (DpPhy 6.1): DP_COM (6.3), the DP serdes ("COM" of 15.8: the QSERDES common/PLL block), the two TX blocks and
// DP_PHY. QmpDpPhyWindows cuts them out of the PHY's one register region; a "legacy" device tree gives them as separate regions.
//
// Concurrency: thread context only; the display path serializes the calls, which sleep (polls and the 2 ms waits).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpLink.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhyTables.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_display {

enum class DpPhyError : uint8_t {
  None,
  NotInitialized,   // power on, levels or calibration before init()
  BadArgument,      // lanes, rate or level outside what the PHY takes; a block the configuration needs is missing
  Unsupported,      // the PHY's table has no entry for the swing / pre-emphasis combination
  Resource,         // a supply, reset or clock of the PHY failed
  Timeout,          // C_READY_STATUS, CMN_STATUS or DP_PHY STATUS did not come
};

// The DP link rates the PHYs take (15.8 step 2), in kHz of the link symbol clock times ten (DpPhyLink::rate_khz): RBR, HBR, HBR2,
// HBR3. -1 for any other rate.
int32_t dp_phy_rate_index(uint32_t rate_khz);

// DP_PHY PD_CTL bits (15.8; the "PWRDN" bits are active-low power enables) and the TX level MUX_EN bit.
namespace dp_phy_pd {
inline constexpr uint32_t kPwrdn = 1u << 0, kPsrPwrdn = 1u << 1, kAuxPwrdn = 1u << 2, kLane01Pwrdn = 1u << 3, kLane23Pwrdn = 1u << 4,
                          kPllPwrdn = 1u << 5, kDpClampEn = 1u << 6;
}
inline constexpr uint32_t kDpPhyTxLevelMuxEn = 1u << 5;

// The PHY device's own resources, in device-tree order (shared by both DP PHYs): every supply on, then (with `resets`) every reset
// asserted and released, then every clock on. A reset the platform cannot drive (Unsupported) or a fixed supply (Unsupported) is
// left as it is. On failure what was turned on is off again. `supplies` and `clocks` get a bit per reference index
// (PlatformDevice::kMaxReferences <= 32) of what this call turned on, for dp_phy_resources_off.
[[nodiscard]] DpPhyError dp_phy_resources_on(driver::IResourceControl& resources, const driver::PlatformDevice& device, bool resets,
                                             uint32_t* supplies, uint32_t* clocks);
// The reverse: (with `resets`) every reset asserted, the clocks and supplies of the two masks off; both masks become 0.
void dp_phy_resources_off(driver::IResourceControl& resources, const driver::PlatformDevice& device, bool resets, uint32_t* supplies,
                          uint32_t* clocks);

// `qcom,<soc>-qmp-usb3-dp-phy` (and `-usb43dp-phy`) of DpPhy section 1, or nullptr (also for hawi, which has no DP tables).
const QmpComboConfig* find_qmp_combo_config(StringView compatible);
static_assert(driver::PlatformDevice::kMaxReferences <= 32);

struct QmpDpPhyBlocks {
  driver::IRegisterSpace& dp_com;   // DpPhy 6.3
  driver::IRegisterSpace& serdes;   // the QSERDES COM/PLL block of the DP path
  driver::IRegisterSpace& tx_a;
  driver::IRegisterSpace& tx_b;
  driver::IRegisterSpace& dp_phy;
  driver::IRegisterSpace* pcs_aon = nullptr;   // the PCS AON block, for layouts with QPHY_DP_AON_TOGGLE_ENABLE (see the status file)
};

// The blocks of a combo PHY whose device tree gives one region, at the offsets of DpPhy 6.1.
class QmpDpPhyWindows {
 public:
  static constexpr uint64_t kComBytes = 0x200, kSerdesBytes = 0x400, kTxBytes = 0x200, kDpPhyBytes = 0x200;
  // How long the region must be for `offsets`.
  static uint64_t region_bytes(const QmpDpOffsets& offsets);
  // The caller checks region.length() >= region_bytes(offsets) first (RegisterWindow stops the OS otherwise).
  QmpDpPhyWindows(driver::IRegisterSpace& region, const QmpDpOffsets& offsets);
  QmpDpPhyBlocks blocks() { return QmpDpPhyBlocks{dp_com_, serdes_, tx_a_, tx_b_, dp_phy_, nullptr}; }

 private:
  driver::RegisterWindow dp_com_, serdes_, tx_a_, tx_b_, dp_phy_;
};

struct QmpDpPhyOptions {
  bool usb_active = false;          // USB3 runs on the other lanes too: PHY_MODE_CTRL = USB3 | DP, both reset pairs released
  bool reversed = false;            // the Type-C orientation is reversed
  bool invert_cc_polarity = false;  // the board's "invert CC polarity" setting (TYPEC_CTRL bit 2)
};

class QmpDpPhy final : public IDpPhy, public IDpAuxPhyCalibration {
 public:
  static constexpr uint32_t kPollUs = 500, kTimeoutUs = 10'000;   // C_READY_STATUS, CMN_STATUS, DP_PHY STATUS
  static constexpr uint32_t kRestartWaitUs = 2'000;               // the CFG 0x18 -> 0x19 wait of V3/V4
  static constexpr uint8_t kAuxCfg1Cycle[3] = {0x13, 0x23, 0x1d};  // step 9

  QmpDpPhy(const QmpDpPhyBlocks& blocks, driver::ITimeSource& time, driver::IResourceControl& resources, const driver::PlatformDevice& device,
           const QmpComboConfig& config)
      : blocks_(blocks), time_(time), resources_(resources), device_(device), config_(config) {}

  // DpPhy 6.3 then 15.8 step 1. On failure every resource taken is released again.
  [[nodiscard]] DpPhyError init(const QmpDpPhyOptions& options);
  // Power off, then the resets asserted and the clocks and supplies off.
  void exit();
  bool initialized() const { return initialized_; }

  // IDpPhy. configure() takes the lanes and rate for the next power_on(); power_on() runs steps 2, 3 and 6 or 8.
  [[nodiscard]] bool configure(const DpPhyLink& link) override;
  [[nodiscard]] bool power_on() override;
  void power_off() override;
  [[nodiscard]] bool set_levels(uint8_t swing, uint8_t pre_emphasis) override;
  // IDpAuxPhyCalibration: step 9 on PHYs whose configuration has it; the others have no calibration (aux_calibration() is null).
  void calibrate_aux() override;
  IDpAuxPhyCalibration* aux_calibration() { return config_.calibrate ? this : nullptr; }

  DpPhyError last_error() const { return error_; }
  bool powered() const { return powered_; }
  // The PHY's clock outputs after power_on(): the link symbol clock (rate / 10) and the pixel source (rate / 2, 2, 4, 6).
  uint64_t link_clock_hz() const { return link_hz_; }
  uint64_t pixel_source_hz() const { return pixel_hz_; }
  uint8_t aux_cfg1() const { return kAuxCfg1Cycle[aux_cfg1_index_]; }

 private:
  void com_init(const QmpDpPhyOptions& options);
  void aux_init();
  void write_table(driver::IRegisterSpace& block, ArrayView<const DpPhyInitEntry> table);
  void write_tx_table(ArrayView<const DpPhyInitEntry> table);
  [[nodiscard]] DpPhyError configure_tx();
  [[nodiscard]] DpPhyError swing();
  void mode();
  void clocks();
  [[nodiscard]] DpPhyError configure_phy_v3();
  [[nodiscard]] DpPhyError configure_phy_v4();
  [[nodiscard]] bool poll(driver::IRegisterSpace& block, uint32_t offset, uint32_t bit);
  void both_tx(uint32_t offset, uint32_t value);
  bool fail(DpPhyError e) { error_ = e; return false; }

  QmpDpPhyBlocks blocks_;
  driver::ITimeSource& time_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  const QmpComboConfig& config_;
  bool reversed_ = false;
  uint8_t lanes_ = 0;
  int8_t rate_index_ = -1;
  uint32_t rate_khz_ = 0;
  uint8_t swing_ = 0, pre_emphasis_ = 0;
  uint8_t aux_cfg1_index_ = 0;
  bool initialized_ = false, powered_ = false;
  uint32_t supplies_on_ = 0, clocks_on_ = 0;
  uint64_t link_hz_ = 0, pixel_hz_ = 0;
  DpPhyError error_ = DpPhyError::None;
};

}  // namespace hardware::qcom_display
