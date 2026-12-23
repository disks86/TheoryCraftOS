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

// The Valleyview and Cherryview DPIO PHY lanes of the DisplayPort and HDMI ports (docs/Hardware/Intel/DisplayLegacy.md section 12.21):
// which PHY and channel a port uses, the lane programming before the PLL and before the port is enabled, the signal levels (voltage
// swing and pre-emphasis as the PHY's de-emphasis, margin and transition-scale values), the Cherryview data lane soft reset and lane
// power-down overrides, and the wait for the lanes to report ready. Everything goes through the IOSF sideband (section 6.2): a failed
// sideband transaction ends the sequence with SidebandFailed (or DeviceGone) and the registers written before it stay written.
//
// Locking: the sideband serializes each transaction; one port's sequence runs under the family unit's mode-set lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPower.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// Ports by number as elsewhere in the unit: 1 B, 2 C, 3 D.
inline constexpr uint8_t kPortB = 1, kPortC = 2, kPortD = 3;

// Section 12.21: channel 0 serves port B, channel 1 port C (PHY 0); Cherryview port D is channel 0 of PHY 1.
struct DpioPort {
  IosfUnit unit;
  uint8_t phy;
  uint8_t channel;
};
[[nodiscard]] Optional<DpioPort> dpio_port(Platform platform, uint8_t port);

// The lanes of a 4-lane channel that a link of `lanes` lanes leaves unused (a 4-bit mask): 1 lane 0xE, 2 lanes 0xC, 4 lanes 0.
[[nodiscard]] constexpr uint8_t dpio_unused_lanes(uint32_t lanes) {
  return static_cast<uint8_t>(~((1u << (lanes > 4 ? 4 : lanes)) - 1u) & 0xFu);
}

// --- Valleyview

// The DisplayPort signal level table of section 12.21 (swing + pre-emphasis <= 3). Empty for a combination outside the table.
struct VlvSignalLevel {
  uint32_t pcs_dw9 = 0;   // pre-emphasis
  uint32_t tx_dw4 = 0;    // de-emphasis
  uint32_t tx_dw2 = 0;    // unique transition scale
  uint32_t tx3_dw4 = 0;   // lane 3's own de-emphasis (VLV_TX3_DW4), written after the group value; 0: none
};
// The HDMI levels of section 12.12: TX_DW4 0x2B245F5F, PCS_DW9 0x00002000, TX_DW2 0x5578B83A, lane 3 TX_DW4 0x2B247878.
inline constexpr VlvSignalLevel kVlvHdmiSignalLevel{0x00002000u, 0x2B245F5Fu, 0x5578B83Au, 0x2B247878u};
[[nodiscard]] Optional<VlvSignalLevel> vlv_dp_signal_level(uint8_t swing, uint8_t pre_emphasis);

// Before the PLL is enabled (DP and HDMI): lanes in reset, the clock and data-width settings, PCS_DW12/TX_DW11/TX_DW14.
[[nodiscard]] DisplayStatus vlv_phy_pre_pll_enable(const DisplayIo& io, uint8_t port);
// Before the port is enabled: the used clock channel of `pipe` (0 A, 1 B) and PCS_DW14/PCS_DW23.
[[nodiscard]] DisplayStatus vlv_phy_pre_encoder_enable(const DisplayIo& io, uint8_t port, uint8_t pipe);
// After the port is disabled: PCS_DW0 = 0, PCS_DW1 = 0x00E00060.
[[nodiscard]] DisplayStatus vlv_phy_post_disable(const DisplayIo& io, uint8_t port);
// The seven writes of the signal level sequence (TX_DW5 = 0 first, TX_DW5 = DPIO_TX_OCALINIT_EN last), plus lane 3's TX_DW4 after the
// group TX_DW4 when `tx3_dw4` is set (HDMI).
[[nodiscard]] DisplayStatus vlv_set_signal_level(const DisplayIo& io, uint8_t port, const VlvSignalLevel& level);

// --- Cherryview

// De-emphasis and margin of section 12.21 (DisplayPort table; HDMI is kChvHdmiSignalLevel).
struct ChvSignalLevel {
  uint8_t deemphasis = 128;
  uint8_t margin = 52;
  bool unique_transition_scale = false;
};
inline constexpr ChvSignalLevel kChvHdmiSignalLevel{128, 102, false};
inline constexpr uint8_t kChvUniqueTransitionScale = 0x9A;
[[nodiscard]] Optional<ChvSignalLevel> chv_dp_signal_level(uint8_t swing, uint8_t pre_emphasis);

// Before the PLL is enabled (port of `pipe`, link of `lanes`): the common lane 2 override for channel 0 used by pipe B (`*cl2_taken`
// is set when this call took it, so post-PLL-disable must release it), the unused lanes power-gated, the data lane reset asserted, the
// left/right clock distribution and the used clock channel. `control` is the display's DISPLAY_PHY_CONTROL copy.
[[nodiscard]] DisplayStatus chv_phy_pre_pll_enable(const DisplayIo& io, uint8_t port, uint8_t pipe, uint32_t lanes, ChvPhyControl& control,
                                                   bool* cl2_taken);
// After the PLL is disabled: the clock distribution cleared, the lane override released, and the common lane 2 override released
// when `release_cl2` (the value chv_phy_pre_pll_enable returned in *cl2_taken).
[[nodiscard]] DisplayStatus chv_phy_post_pll_disable(const DisplayIo& io, uint8_t port, uint8_t pipe, ChvPhyControl& control,
                                                     bool release_cl2);
// Before the port is enabled: TX FIFO reset source, the UPAR latency bits, the lane stagger for `port_clock_khz`, then the data lane
// reset deasserted.
[[nodiscard]] DisplayStatus chv_phy_pre_encoder_enable(const DisplayIo& io, uint8_t port, uint32_t lanes, uint32_t port_clock_khz);
// The data lane soft reset: `reset` asserts it (lane resets and the clock soft reset cleared), otherwise deasserts it; PCS23 as well
// for more than two lanes. CHV_PCS_REQ_SOFTRESET_EN is set either way.
[[nodiscard]] DisplayStatus chv_data_lane_soft_reset(const DisplayIo& io, uint8_t port, uint32_t lanes, bool reset);
// The signal level programming of section 12.21 for each of `lanes` lanes.
[[nodiscard]] DisplayStatus chv_set_signal_level(const DisplayIo& io, uint8_t port, uint32_t lanes, const ChvSignalLevel& level);
// The lane stagger value for a port clock (section 12.21).
[[nodiscard]] constexpr uint32_t chv_lane_stagger(uint32_t port_clock_khz) {
  return port_clock_khz > 270000 ? 0x18u : port_clock_khz > 135000 ? 0xDu : port_clock_khz > 67500 ? 7u : port_clock_khz > 33750 ? 4u : 2u;
}

// --- Both

// After the port is enabled: waits up to 1 s until the port's lane status field (ports B and C in DPLL(A), port D in DPIO_PHY_STATUS)
// equals `expected`: 0 on Valleyview, the unused-lane mask on Cherryview (powered-down lanes report "not ready"). Timeout otherwise.
inline constexpr uint64_t kDpioLaneReadyTimeoutUs = 1000000;
[[nodiscard]] DisplayStatus vlv_wait_lanes_ready(const DisplayIo& io, uint8_t port, uint8_t expected);

}  // namespace hardware::intel_display_legacy
