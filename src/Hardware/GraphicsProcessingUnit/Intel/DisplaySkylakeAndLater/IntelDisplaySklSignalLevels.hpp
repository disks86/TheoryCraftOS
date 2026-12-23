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

// Signal levels of a DDI (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.5.3, with 12.4.1 for the Skylake-class buffer entries):
// the voltage swing and pre-emphasis (or FFE preset) of each lane written to the PHY a port has.
//
//   Skylake class   DDI_BUF_TRANS_LO/HI entries before the port is enabled (DP: every level; HDMI: entry 9), the I-boost in
//                   DISPIO_CR_TX_BMU_CR0, the level in DDI_BUF_CTL.TRANS_SELECT
//   Broxton/GLK     PCS_DW10 swing-calc-init off, per lane TX_DW2/3/4, swing-calc-init on
//   combo (11-13)   PCS_DW1 keeper, TX_DW4 load generator, CL_DW5 SUS clock, TX_DW5 training off, CL_DW10 HOBL override, TX_DW5
//                   group, per lane TX_DW2/DW4/DW7, training on
//   MG (11)         TX link params, swing and drive overrides, CLKHUB, DCC, PISO calc-init per PHY lane and TX
//   Dekel (12-13)   through the HIP window: PMD lane SUS, DPCNTL0/1/2 per PHY lane, the ADL-P load generator selects
//   Synopsys (DG2)  SNPS_PHY_TX_EQ per lane
//
// The C10/C20 and LT PHYs take their levels over the message bus as part of their PHY sequences (12.6.5, 12.6.6): apply() answers
// NotThisLayer for them. Not synchronised: a port belongs to its commit (the Dekel window has its own lock).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBufTrans.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

class IntelDisplaySklDekel;

enum class [[nodiscard]] SignalStatus : uint8_t {
  Ok,
  NoSuchPort,      // the port or its PHY does not exist on this part
  WrongTable,      // the table's column layout is not the PHY's
  BadLevel,        // a level beyond the table
  BadIboost,       // Skylake class: an I-boost value other than 0, 1, 3, 7
  NoDekelWindow,   // a Dekel PHY without the window object
  DekelRefused,    // the Dekel window refused an access
  NotThisLayer,    // C10/C20/LT: the PHY sequences of 12.6.5/12.6.6 write the levels
};
const char* signal_status_name(SignalStatus status);

struct SignalLevelRequest {
  uint8_t port = kPortA;
  DdiOutput output = DdiOutput::Dp;
  uint32_t port_clock = 0;   // kHz
  uint8_t lanes = 4;         // 1, 2, 4 (HDMI: 4)
  uint8_t level[4] = {};     // the level of each DDI lane (DP: from (swing, pre-emphasis) or the FFE preset; HDMI: the HDMI level)
  bool thunderbolt = false;  // Type-C in Thunderbolt mode: the PHY is the Thunderbolt controller's, nothing is written
  bool hobl = false;         // eDP: the HOBL table is in use (combo CL_DW10 override)
  // Skylake class: the VBT asks for an I-boost (child `iboost`), and its value (1, 3 or 7; 0 takes the table's).
  bool vbt_iboost = false;
  uint8_t vbt_iboost_value = 0;
  bool ddi_a_4_lanes = false;   // DDI_BUF_CTL.DDI_A_4_LANES: port A drives port E's lanes, which take the same I-boost
};

// The BXT/GLK DPIO PHY and channel of a port (12.6.2), and the base of its PHY registers.
void bxt_port_phy(const DisplayInfo& info, uint8_t port, uint32_t* phy, uint32_t* channel);
// The lane offset inside a BXT channel: lanes 0-1 at +0/+0x80, lanes 2-3 at +0x200/+0x280.
constexpr uint32_t bxt_lane_offset(uint32_t lane) { return (lane >> 1) * 0x200u + (lane & 1u) * 0x80u; }

// The DISPIO_CR_TX_BMU_CR0 balance-leg field of a port and its disable bit.
constexpr uint32_t balance_leg_shift(uint32_t port) { return 8u + 3u * port; }
constexpr uint32_t balance_leg_mask(uint32_t port) { return 7u << balance_leg_shift(port); }
constexpr uint32_t balance_leg_disable(uint32_t port) { return 1u << (23u + port); }

class IntelDisplaySklSignalLevels {
 public:
  IntelDisplaySklSignalLevels(driver::IRegisterSpace& registers, const DisplayInfo& info, IntelDisplaySklDekel* dekel)
      : r_(registers), info_(info), dekel_(dekel) {}

  // Skylake class (12.4.1): DP entries 0..count-1 into DDI_BUF_TRANS_LO/HI with the balance-leg bit when the VBT asks for I-boost.
  [[nodiscard]] SignalStatus load_dp_buffers(uint8_t port, const BufTransView& view, bool vbt_iboost);
  // Skylake class: the HDMI level's row into entry 9.
  [[nodiscard]] SignalStatus load_hdmi_buffer(uint8_t port, const BufTransView& view, uint8_t level, bool vbt_iboost);
  // The levels of `request` on the port's PHY with `view` (the table select_buf_trans chose).
  [[nodiscard]] SignalStatus apply(const BufTransView& view, const SignalLevelRequest& request);

 private:
  SignalStatus skylake(const BufTransView& view, const SignalLevelRequest& q);
  SignalStatus broxton(const BufTransView& view, const SignalLevelRequest& q);
  SignalStatus combo(const BufTransView& view, const SignalLevelRequest& q);
  SignalStatus mg(const BufTransView& view, const SignalLevelRequest& q);
  SignalStatus dekel(const BufTransView& view, const SignalLevelRequest& q);
  SignalStatus synopsys(const BufTransView& view, const SignalLevelRequest& q);
  bool dekel_rmw(uint32_t tc, uint32_t offset, uint32_t clear, uint32_t set);
  void set_iboost(uint8_t port, uint32_t value);

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  IntelDisplaySklDekel* dekel_;
};

}  // namespace hardware::intel_display_skl
