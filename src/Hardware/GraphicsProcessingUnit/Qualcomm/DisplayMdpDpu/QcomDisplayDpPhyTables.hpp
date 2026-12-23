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

// The types of the generated DP and eDP PHY tables (QcomDisplayDpPhyData.hpp, from docs/Hardware/Qualcomm/DisplayMdpDpu.DpPhy.md).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

inline constexpr uint8_t kDpPhyAllLanes = 0xff;      // an init-table entry for every TX block
inline constexpr uint8_t kDpPhyUnsupported = 0xff;   // a swing / pre-emphasis combination the PHY refuses
inline constexpr uint16_t kDpPhyNoRegister = 0xffff;

// One init-table write: `value` to `offset` of the block the table is for; `lanes` 1 or 2 limits a TX entry to TX A or TX B.
struct DpPhyInitEntry {
  uint16_t offset;
  uint8_t value;
  uint8_t lanes;
};
static_assert(sizeof(DpPhyInitEntry) == 4);

// [voltage swing level][pre-emphasis level].
struct DpPhySwingTable {
  uint8_t level[4][4];
};

// The QMP register layout entries the DP path uses (DpPhy section 2).
struct QmpDpLayout {
  uint16_t resetsm_cntrl, c_ready_status, cmn_status, bias_en_clkbuflr_en;   // COM (DP serdes)
  uint16_t dp_phy_status, dp_phy_vco_div;                                     // DP_PHY
  uint16_t tx_pol_inv, tx_drv_lvl, tx_emp_post1_lvl, tx_highz_drvr_en, tx_transceiver_bias_en;   // each TX block
  uint16_t dp_aon_toggle_enable;                                              // the PCS AON block
  bool has_tx_pol_inv, has_aon_toggle;
};

// Sub-block offsets inside the combo PHY's register region (DpPhy 6.1). Without DP TX blocks the USB TX blocks carry DP.
struct QmpDpOffsets {
  uint32_t com;
  uint32_t usb_tx[2];
  uint32_t serdes;
  uint32_t dp_tx[2];
  uint32_t dp_phy;
  bool has_dp_tx;
};

enum class QmpAuxInit : uint8_t { V3, V4, V8 };
enum class QmpConfigureTx : uint8_t { V3, V4 };
enum class QmpConfigurePhy : uint8_t { V3, V4, V8 };
enum class QmpDpClocks : uint8_t { V3, V8 };

// One row of DpPhy section 1. Index 0 of `swing` / `pre_emphasis` is the RBR/HBR table, 1 the HBR2/HBR3 table; `rate_serdes` is
// RBR, HBR, HBR2, HBR3.
struct QmpComboConfig {
  const char* compatible;
  const char* name;
  ArrayView<const DpPhyInitEntry> serdes;
  ArrayView<const DpPhyInitEntry> rate_serdes[4];
  ArrayView<const DpPhyInitEntry> tx;
  const DpPhySwingTable* swing[2];
  const DpPhySwingTable* pre_emphasis[2];
  QmpAuxInit aux_init;
  QmpConfigureTx configure_tx;
  QmpConfigurePhy configure_phy;
  QmpDpClocks clocks;
  bool calibrate;   // the V3 AUX_CFG1 cycling of 15.8 step 9
  const QmpDpLayout* layout;
  const QmpDpOffsets* offsets;
};

// eDP/DP PHY (`phy-qcom-edp.c`, DpPhy section 5).
enum class EdpPhyVersion : uint8_t { V3 = 3, V4 = 4, V6 = 6, V8 = 8 };
struct EdpSwingSet {
  const DpPhySwingTable* swing[2];          // RBR/HBR, HBR2/HBR3
  const DpPhySwingTable* pre_emphasis[2];
};
struct EdpPhyConfig {
  const char* compatible;
  const char* name;
  bool edp;                         // the PHY starts in eDP mode
  ArrayView<const uint8_t> aux_cfg;   // AUX_CFG0..12
  ArrayView<const uint8_t> vco_div;   // RBR, HBR, HBR2, HBR3
  const EdpSwingSet* dp_swing;
  const EdpSwingSet* edp_swing;
  EdpPhyVersion version;
};

// The eDP PHY's COM (PLL) registers by role, for one register set (QMP COM V4, V6 or DP V8; DpPhy 6.4). kDpPhyNoRegister: the
// set has none. V6 and V8 call some of them CMN_CONFIG_1, HSCLK_SEL_1, PLL_CORE_CLK_DIV_MODE0, PLL_BIAS_EN_CLK_BUFLR_EN.
struct EdpComRegs {
  uint16_t svs_mode_clk_sel, sysclk_en_sel, sys_clk_ctrl, clk_enable1, sysclk_buf_enable, clk_select, hsclk_sel, pll_ivco,
      lock_cmp_en, pll_cctrl_mode0, pll_rctrl_mode0, cp_ctrl_mode0, dec_start_mode0, div_frac_start1_mode0, div_frac_start2_mode0,
      div_frac_start3_mode0, cmn_config, integloop_gain0_mode0, integloop_gain1_mode0, vco_tune_map, lock_cmp1_mode0,
      lock_cmp2_mode0, bg_timer, coreclk_div_mode0, vco_tune_ctrl, bias_en_clkbuflr_en, core_clk_en, vco_tune1_mode0,
      vco_tune2_mode0, bin_vcocal_cmp_code1_mode0, bin_vcocal_cmp_code2_mode0, ssc_en_center, ssc_adj_per1, ssc_per1, ssc_per2,
      ssc_step_size1_mode0, ssc_step_size2_mode0, resetsm_cntrl, c_ready_status, cmn_status, clk_fwd_config_1;
};

}  // namespace hardware::qcom_display
