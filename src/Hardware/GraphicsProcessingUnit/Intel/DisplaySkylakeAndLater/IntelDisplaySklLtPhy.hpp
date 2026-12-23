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

// The LT PHY of display version 35 (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.6.6): the same message bus and per-port
// PORT_CLOCK_CTL / PORT_BUF_CTL1-3 registers as the C10/C20 PHYs (IntelDisplaySklCx0Phy has their offsets and bits), plus
// XE3PLPD_PORT_BUF_CTL5 (BUF_CTL1 + 0x34: MacCLK reset bit 11, MacCLK rate [4:0]), the PHY pulse status bits 27/26 of BUF_CTL2
// (write one to clear), and the peer-to-peer writes of IntelDisplaySklMsgBus::p2p_write.
//
//   lane reset   MacCLK rate 0x1F, PHY mode DP, ready/active states, owned lanes to the reset state, MacCLK reset released,
//                PCLK request on lane 0 (2 ms), forward clock ungated, pipe reset released and pulse status cleared, current status
//                clear (2 ms), pulse status set (1 ms) and cleared
//   PLL enable   lane reset, reversal and clock control, P2 ready, the PLL (unless DP at 162000 with the PHY's default rate code),
//                the rate update by P2P write and the MacCLK handshake, P0, the transmitter enables by P2P write
//   PLL disable  pulse status, pipe reset, PCLK request dropped, MacCLK reset
//   levels       swing level and swing bit, pre-/main/post-cursor per DDI lane (IPhyLevels)
//
// Preconditions and threading as for IntelDisplaySklCx0Phy: ICx0PhyHooks brackets each sequence and the clock change; one mode
// set per port at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCx0Phy.hpp"

namespace hardware::intel_display_skl {

class IntelDisplaySklLtPhy final : public IPhyLevels {
 public:
  static constexpr uint64_t kMacclkOnUs = 2'000, kMacclkOffUs = 10, kResetStartUs = 10, kResetEndUs = 2'000, kCalibrationUs = 1'000;
  static constexpr uint64_t kPollUs = 1;
  // PHY addresses (12.6.6).
  static constexpr uint16_t kVdr0Config = 0xC02, kVdr1Config = 0xC03, kVdr2Config = 0xCC3, kGroupBase = 0xC04, kRateUpdate = 0xCC4;
  static constexpr uint16_t kTxPreCursor = 0x402, kTxMainCursor = 0x403, kTxPostCursor = 0x404, kTxSwing = 0x408, kTxEnable = 0x40A;
  static constexpr uint8_t kModeDp = 3, kModeHdmi20 = 4, kModeHdmiFrl = 5;

  IntelDisplaySklLtPhy(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklMsgBus& bus,
                       ICx0PhyHooks* hooks = nullptr)
      : r_(registers), time_(time), info_(info), bus_(bus), hooks_(hooks) {}

  static uint32_t buf_ctl5(uint8_t port);
  // The transmitters to enable (bit per TX: lane 0 TX0, TX1, lane 1 TX2, TX3), step 6 of the PLL enable.
  static uint8_t tx_enable_mask(uint8_t lanes, bool reversal, bool dp_alt, bool pin_assignment_d);
  [[nodiscard]] bool is_lt(uint8_t port) const;

  [[nodiscard]] Cx0Status lane_reset(const Cx0PortConfig& config);
  [[nodiscard]] Cx0Status enable_pll(const Cx0PortConfig& config, const pll_tables::LtState& state);
  [[nodiscard]] Cx0Status disable_pll(uint8_t port);
  // The transmitter enables alone.
  [[nodiscard]] Cx0Status program_lanes(const Cx0PortConfig& config);
  // A PLL found running: the configuration bytes and groups as the PHY holds them, and its port clock.
  struct Readout {
    bool pll_enabled = false;
    bool reversal = false;
    uint32_t clock_select = 0;
    pll_tables::LtState state{};
    uint32_t port_clock = 0;
    uint32_t valfreq = 0;
  };
  [[nodiscard]] Cx0Status readout(uint8_t port, Readout* out);

  void set_port_mode(uint8_t port, bool dp_alt, bool pin_assignment_d);
  bool set_levels(const BufTransView& view, const SignalLevelRequest& request) override;
  [[nodiscard]] Cx0Status apply_levels(const BufTransView& view, const SignalLevelRequest& request);

  MsgBusStatus last_bus_status(uint8_t port) const { return port < kPortCount ? last_bus_[port] : MsgBusStatus::InvalidPort; }
  // How often enable_pll found the PHY already at the wanted default rate and left the PLL alone.
  uint32_t pll_kept() const { return __atomic_load_n(&pll_kept_, __ATOMIC_RELAXED); }

 private:
  [[nodiscard]] Cx0Status bus(uint8_t port, MsgBusStatus status);
  [[nodiscard]] uint8_t owned(uint8_t port) const { return port < kPortCount ? owned_[port] : kCx0BothLanes; }
  [[nodiscard]] Cx0Status sequence_enable(const Cx0PortConfig& config, const pll_tables::LtState& state);
  [[nodiscard]] Cx0Status program_pll(uint8_t port, const pll_tables::LtState& state);
  [[nodiscard]] Cx0Status rate_update(const Cx0PortConfig& config);
  void drop_clocks(uint8_t port);
  [[nodiscard]] uint32_t clock_select_mask() const { return 0x1Fu << 12; }

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklMsgBus& bus_;
  ICx0PhyHooks* hooks_;
  MsgBusStatus last_bus_[kPortCount] = {};
  uint8_t owned_[kPortCount] = {kCx0BothLanes, kCx0BothLanes, kCx0BothLanes, kCx0BothLanes, kCx0BothLanes,
                                kCx0BothLanes, kCx0BothLanes, kCx0BothLanes, kCx0BothLanes};
  uint32_t pll_kept_ = 0;
};

}  // namespace hardware::intel_display_skl
