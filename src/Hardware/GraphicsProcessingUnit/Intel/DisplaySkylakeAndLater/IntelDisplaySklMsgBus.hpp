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

// The C10/C20 (and, on version 35, LT) PHY message bus of display version 14 and later (docs/Hardware/Intel/DisplaySkylakeAndLater.md
// 6.3, 12.6.5, 12.6.6). The PHYs are not memory mapped: every PHY byte is read or written through a master interface per port and PHY
// lane ("lane 0" = TX lanes 0-1, "lane 1" = TX lanes 2-3):
//
//   M2P_MSGBUS_CTL   [31] pending, [30:27] command (1 write uncommitted, 2 write committed, 3 read), [24] P2P pending, [23:16] data,
//                    [15] transaction reset, [11:0] PHY address
//   P2M_MSGBUS_STATUS (M2P + 8) [31] response ready (W1C), [30:27] response (4 read ack, 5 write ack), [23:16] data, [15] error (W1C)
//   MSGBUS_TIMER     [31] timed out, [23:0] timer, 0xA000 before any transaction
//
// Preconditions the caller keeps (6.3): DC5/DC6 blocked and PSR paused for the whole PHY sequence; only the lanes that belong to the
// display are touched (display_lane_mask()). The object serialises its own transactions with a mutex, so callers on several threads
// (two ports being enabled at once) are safe; callers must not hold a spin lock (the waits may sleep).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] MsgBusStatus : uint8_t {
  Ok,
  InvalidPort,          // no message bus for this port / lane on this version
  PendingTimeout,       // TRANSACTION_PENDING (or P2P pending) did not clear in 1 ms (step 1, or after a write)
  NoResponse,           // RESPONSE_READY never set and MSGBUS_TIMER.TIMED_OUT clear: the PHY did not answer at all
  ResponseTimeout,      // RESPONSE_READY never set and the bus timer expired
  ErrorResponse,        // ERROR_SET in P2M_MSGBUS_STATUS
  UnexpectedResponse,   // a response type other than the one the command expects
  ResetTimeout,         // TRANSACTION_RESET did not read back clear
  DeviceNotAnswering,   // the control register read all-ones
};
const char* msgbus_status_name(MsgBusStatus status);

// PHY lanes as a mask (bit 0 = lane 0, bit 1 = lane 1).
inline constexpr uint8_t kCx0Lane0 = 1u << 0, kCx0Lane1 = 1u << 1, kCx0BothLanes = kCx0Lane0 | kCx0Lane1;

class IntelDisplaySklMsgBus {
 public:
  static constexpr uint32_t kPending = 1u << 31, kP2pPending = 1u << 24, kTransactionReset = 1u << 15;
  static constexpr uint32_t kCommandShift = 27, kCommandWriteUncommitted = 1, kCommandWriteCommitted = 2, kCommandRead = 3;
  static constexpr uint32_t kResponseReady = 1u << 31, kErrorSet = 1u << 15;
  static constexpr uint32_t kResponseReadAck = 4, kResponseWriteAck = 5;
  static constexpr uint32_t kTimerTimedOut = 1u << 31, kTimerValueMask = 0xFFFFFFu, kTimerValue = 0xA000u;
  static constexpr uint64_t kTimeoutUs = 1'000;        // XELPDP_MSGBUS_TIMEOUT_MS
  static constexpr uint64_t kP2pSettleUs = 150;        // 12.6.6: wait after a P2P write before clearing the flags
  static constexpr uint32_t kTries = 3;
  static constexpr uint32_t kPhyAddressMask = 0xFFFu;

  // C20 SRAM and C10 vendor registers (PHY addresses, PhyRegisters companion).
  static constexpr uint16_t kC20WrAddressL = 0xC02, kC20WrAddressH = 0xC03, kC20WrDataL = 0xC04, kC20WrDataH = 0xC05;
  static constexpr uint16_t kC20RdAddressL = 0xC06, kC20RdAddressH = 0xC07, kC20RdDataL = 0xC08, kC20RdDataH = 0xC09;
  static constexpr uint16_t kC10VdrControl1 = 0xC70;
  static constexpr uint8_t kC10VdrUpdateCfg = 1u << 0, kC10VdrMasterLane = 1u << 1, kC10VdrMsgbusAccess = 1u << 2;

  IntelDisplaySklMsgBus(driver::IRegisterSpace& registers, driver::ITimeSource& time, uint8_t display_version)
      : r_(registers), time_(time), version_(display_version) {}

  // The register offsets of 6.3 for a port (Port numbering of IntelDisplaySklPlatform.hpp: A = 0, B = 1, TC1 = 3 ... TC4 = 6) and lane
  // (0 or 1); 0xFFFFFFFF where there is none. Ports A/B are at 0x64040 + 0x100 x port below version 20, and use the Type-C formula with
  // index 7/8 from version 20.
  static uint32_t control_offset(uint8_t version, uint8_t port, uint8_t lane);
  static uint32_t status_offset(uint8_t version, uint8_t port, uint8_t lane);
  static uint32_t timer_offset(uint8_t version, uint8_t port, uint8_t lane);

  // Which PHY lanes belong to the display: lane 0 only in DP-alt mode with pin assignment D (lane 1 carries USB), else both.
  static constexpr uint8_t display_lane_mask(bool dp_alt_mode, bool pin_assignment_d) { return dp_alt_mode && pin_assignment_d ? kCx0Lane0 : kCx0BothLanes; }

  // Programs the bus timer of the lanes to 0xA000 (before the first transaction of a sequence).
  [[nodiscard]] MsgBusStatus init_timers(uint8_t port, uint8_t lane_mask);
  // One PHY byte from `lane` (bit 0 of a mask: the first lane of a mask is read when several are given).
  [[nodiscard]] MsgBusStatus read(uint8_t port, uint8_t lane_mask, uint16_t address, uint8_t* value);
  // Writes `value` to every lane of the mask; committed writes are acknowledged by the PHY.
  [[nodiscard]] MsgBusStatus write(uint8_t port, uint8_t lane_mask, uint16_t address, uint8_t value, bool committed);
  // Per lane: read, (old & ~clear) | set, write only if different.
  [[nodiscard]] MsgBusStatus rmw(uint8_t port, uint8_t lane_mask, uint16_t address, uint8_t clear, uint8_t set, bool committed);
  // The version 35 peer-to-peer write (12.6.6) on every lane of the mask, write-committed. Its own status register
  // (XE3PLPD_PORT_P2M_MSGBUS_STATUS_P2P) is the control register + 0x60.
  [[nodiscard]] MsgBusStatus p2p_write(uint8_t port, uint8_t lane_mask, uint16_t address, uint8_t value);
  static uint32_t p2p_status_offset(uint8_t version, uint8_t port, uint8_t lane);

  // C20 context SRAM (16-bit words through 8-bit registers).
  [[nodiscard]] MsgBusStatus c20_sram_write(uint8_t port, uint8_t lane_mask, uint16_t address, uint16_t value);
  [[nodiscard]] MsgBusStatus c20_sram_read(uint8_t port, uint8_t lane_mask, uint16_t address, uint16_t* value);
  // C10 vendor registers: MSGBUS_ACCESS before writing them, UPDATE_CFG (with MASTER_LANE on the master lane for the PLL) after.
  [[nodiscard]] MsgBusStatus c10_vdr_begin(uint8_t port, uint8_t lane_mask);
  [[nodiscard]] MsgBusStatus c10_vdr_commit(uint8_t port, uint8_t lane_mask, bool master_lane_pll);

  // Bus reset of one lane: TRANSACTION_RESET, wait for it to clear, clear the response flags.
  [[nodiscard]] MsgBusStatus bus_reset(uint8_t port, uint8_t lane);

 private:
  struct Lane {
    uint32_t control, status, timer, p2p_status;
  };
  bool lane_of(uint8_t port, uint8_t lane, Lane* out) const;
  MsgBusStatus reset_locked(const Lane& l);
  void clear_response(const Lane& l) { r_.write32(l.status, kResponseReady | kErrorSet); }
  MsgBusStatus wait_response(const Lane& l, uint32_t expected, uint32_t* status);
  MsgBusStatus read_once(const Lane& l, uint16_t address, uint8_t* value);
  MsgBusStatus write_once(const Lane& l, uint16_t address, uint8_t value, bool committed);
  MsgBusStatus p2p_once(const Lane& l, uint16_t address, uint8_t value);
  MsgBusStatus read_locked(const Lane& l, uint16_t address, uint8_t* value);
  MsgBusStatus write_locked(const Lane& l, uint16_t address, uint8_t value, bool committed);
  MsgBusStatus finish(const Lane& l, MsgBusStatus status);
  bool lanes_of(uint8_t port, uint8_t lane_mask, uint16_t address, Lane (&lanes)[2]) const;
  MsgBusStatus write_lanes_locked(const Lane (&lanes)[2], uint8_t lane_mask, uint16_t address, uint8_t value, bool committed);
  MsgBusStatus rmw_lanes_locked(const Lane (&lanes)[2], uint8_t lane_mask, uint16_t address, uint8_t clear, uint8_t set, bool committed);

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  uint8_t version_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::intel_display_skl
