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

// The pcode (punit) mailbox through which the display tells the power-management firmware about CD clock, SAGV and memory latency
// (docs/Hardware/Intel/DisplaySkylakeAndLater.md 6.2): GEN6_PCODE_MAILBOX (0x138124), GEN6_PCODE_DATA (0x138128), GEN6_PCODE_DATA1
// (0x13812C).
//
//   1. READY set: the mailbox is busy, fail.
//   2. DATA0, DATA1 (or 0).
//   3. MAILBOX = READY | PARAM2 << 16 | PARAM1 << 8 | command.
//   4. Wait for READY to clear: 500 µs busy first, then sleeps up to 20 ms for reads; 1 ms by default for writes.
//   5. DATA0/DATA1 hold the reply; MAILBOX [7:0] the error code (0 success).
//
// One mailbox serves the whole GPU, so every transaction holds the object's mutex: two threads (a CD clock change and a SAGV update) never
// interleave their register writes. Callers must not hold a spin lock (the waits may sleep).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

// The mailbox's error codes (MAILBOX [7:0] after completion, version 7+ encoding), plus the driver's own outcomes.
enum class [[nodiscard]] PcodeStatus : uint8_t {
  Ok,
  Busy,                 // READY was set before the request: someone else's transaction is running (step 1)
  TimedOut,             // READY did not clear in time (step 4)
  IllegalCommand,       // code 1
  FirmwareTimeout,      // code 2: pcode timed out internally
  IllegalData,          // code 3
  IllegalSubcommand,    // code 4
  Locked,               // code 6
  OutOfRange,           // code 0x10: frequency or ratio out of range
  Rejected,             // code 0x11
  UnknownError,         // any other non-zero code
  NotAcknowledged,      // request(): the reply never matched within the time allowed
  DeviceNotAnswering,   // MAILBOX read all-ones
};
const char* pcode_status_name(PcodeStatus status);

// Commands the display uses (6.2), with PARAM1/PARAM2 already placed where a command has them.
namespace pcode {
inline constexpr uint32_t kLoadHdcpKeys = 0x5;
inline constexpr uint32_t kReadMemLatency = 0x6;
inline constexpr uint32_t kCdclkControl = 0x7;
inline constexpr uint32_t kCdclkPrepareForChange = 0x3, kCdclkReadyForChange = 0x1;
inline constexpr uint32_t kMemSubsystemInfo = 0xD;
inline constexpr uint32_t kMemSsReadGlobalInfo = 0x0 << 8;
constexpr uint32_t mem_ss_read_qgv_point(uint32_t point) { return (1u << 8) | ((point & 0xFFu) << 16); }
inline constexpr uint32_t kMemSsReadPsfGvInfo = 0x2 << 8;
inline constexpr uint32_t kSagvDeMemSsConfig = 0xE;
inline constexpr uint32_t kExitTcCold = 0x12;
inline constexpr uint32_t kDeWriteFreqReq = 0x17;
inline constexpr uint32_t kSagvControl = 0x21;
inline constexpr uint32_t kSagvDisable = 0x0, kSagvEnable = 0x3, kSagvIsDisabled = 0x1;
inline constexpr uint32_t kReadSagvBlockTimeUs = 0x23;
inline constexpr uint32_t kTcCold = 0x26;
inline constexpr uint32_t kDg1Status = 0x7E;
// DG1_PCODE_STATUS sub-command and reply: the document defers both to the Registers companion, which lacks them; the values are taken
// from the reference header and listed as a gap in the status file (PARAM1 0 = "get init status", reply bit 0 = "init complete").
inline constexpr uint32_t kDg1UncoreGetInitStatus = 0x0 << 8;
inline constexpr uint32_t kDg1UncoreInitStatusComplete = 0x1;
// The DG2 form of the CD clock notification (DATA0 of kCdclkControl): CD clock in MHz [25:16] (at most 653), active pipes [30:28], voltage
// level [1:0], bit 27 = CD clock valid, bit 31 = pipe count valid.
constexpr uint32_t display_to_pcode(uint32_t cdclk_mhz, bool cdclk_valid, uint32_t pipes, bool pipes_valid, uint32_t voltage) {
  return ((cdclk_mhz & 0x3FFu) << 16) | (cdclk_valid ? 1u << 27 : 0u) | ((pipes & 7u) << 28) | (pipes_valid ? 1u << 31 : 0u) | (voltage & 3u);
}
inline constexpr uint32_t kDisplayToPcodeCdclkMax = 0x28D;
}  // namespace pcode

class IntelDisplaySklPcode {
 public:
  static constexpr uint32_t kMailbox = 0x138124, kData0 = 0x138128, kData1 = 0x13812C;
  static constexpr uint32_t kReady = 1u << 31;
  static constexpr uint64_t kBusyWaitUs = 500, kReadTimeoutUs = 20'000, kDefaultWriteTimeoutUs = 1'000;

  IntelDisplaySklPcode(driver::IRegisterSpace& registers, driver::ITimeSource& time) : r_(registers), time_(time) {}

  // A read command: DATA0 (and DATA1) in from *data0 / *data1, the reply back in them. `mbox` is command | PARAM1 << 8 | PARAM2 << 16.
  // data1 may be null (DATA1 is written 0 and not read back).
  [[nodiscard]] PcodeStatus read(uint32_t mbox, uint32_t* data0, uint32_t* data1);
  // A write command with `value` in DATA0, waiting `timeout_us` for completion.
  [[nodiscard]] PcodeStatus write(uint32_t mbox, uint32_t value, uint64_t timeout_us = kDefaultWriteTimeoutUs);
  // "Request until acknowledged" (6.2): repeats the request until (reply & reply_mask) == reply_value, every 10 µs for `timeout_base_ms`,
  // then with longer pauses for up to 50 ms more. A mailbox error ends it at once with that error.
  [[nodiscard]] PcodeStatus request(uint32_t mbox, uint32_t request, uint32_t reply_mask, uint32_t reply_value, uint32_t timeout_base_ms);
  // Discrete parts (DG1 and later): waits until pcode reports it is initialised (DG1_PCODE_STATUS), for up to `timeout_ms` (Linux
  // allows 180 s). TimedOut if it never does.
  [[nodiscard]] PcodeStatus wait_initialised(uint32_t timeout_ms);

  // The error code of a completed transaction as a status (0 -> Ok).
  static PcodeStatus status_of(uint32_t code);

 private:
  // One transaction with the mutex held. `timeout_us` for READY to clear (with the 500 µs busy phase first).
  PcodeStatus transact(uint32_t mbox, uint32_t* data0, uint32_t* data1, uint64_t timeout_us, bool read_reply);

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::intel_display_skl
