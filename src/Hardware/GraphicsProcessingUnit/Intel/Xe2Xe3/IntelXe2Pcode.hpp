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

// The pcode mailbox of Xe2/Xe3 devices (docs/Hardware/Intel/Xe2Xe3.md 6.5) and what pcode publishes in its scratch registers for
// survivability mode (15.6).
//
// One command at a time (the instance's mutex): check the mailbox is idle, write the two data words, write the command with the busy
// bit, wait for the busy bit to clear (10 ms unless the caller passes more), read the data back, decode the error code. The
// request-and-wait loop repeats a command until its reply matches, with 1 ms per try, a pause of 10 us doubling, 3 ms in all and then a
// second loop of up to 50 ms in 10 us steps. The discrete ready wait (command 0x7E) runs the same loop for up to 180 s.
//
// The mailbox registers need no forcewake (6.2). Not for interrupt context: the waits may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_xe2 {

enum class PcodeStatus : uint8_t {
  Ok,
  Busy,                  // the mailbox was busy before the command was written
  Timeout,               // the busy bit did not clear in time (or a request-and-wait loop ran out)
  Dead,                  // the mailbox read all-ones: the device is not answering
  IllegalCommand,        // error 0x01
  PcodeTimedOut,         // error 0x02: pcode itself timed out
  IllegalData,           // 0x03
  IllegalSubcommand,     // 0x04
  Locked,                // 0x06
  FrequencyOutOfRange,   // 0x10
  Rejected,              // 0x11
  UnknownError,          // any other nonzero code
};
const char* pcode_status_name(PcodeStatus status);
// Error code (bits 7:0 of the mailbox after completion) to status.
PcodeStatus pcode_error(uint32_t code);

// The commands of 6.5 and their sub-commands (the xe_pcode_api.h rows of the Registers companion).
namespace pcode {
inline constexpr uint8_t kWriteMinFreqTable = 0x08, kReadMinFreqTable = 0x09;
inline constexpr uint8_t kThermalInfo = 0x25;
inline constexpr uint8_t kLateBinding = 0x5C;
inline constexpr uint8_t kFrequencyConfig = 0x6E;
inline constexpr uint8_t kPowerSetup = 0x7C;
inline constexpr uint8_t kFanSpeedControl = 0x7D, kFanReadCount = 0x04;
inline constexpr uint8_t kDiscreteStatus = 0x7E, kDiscreteGetInitStatus = 0x00;
inline constexpr uint32_t kDiscreteInitComplete = 1u << 0;
inline constexpr uint32_t kDiscreteLinkDowngrade = 1u << 31;
}  // namespace pcode

struct PcodeCommand {
  uint8_t command = 0;
  uint8_t param1 = 0;    // sub-command
  uint8_t param2 = 0;
  uint32_t data0 = 0;
  uint32_t data1 = 0;
};

struct PcodeReply {
  uint32_t data0 = 0;
  uint32_t data1 = 0;
};

class IntelXe2Pcode {
 public:
  static constexpr uint64_t kDefaultTimeoutUs = 10'000;
  static constexpr uint64_t kTryTimeoutUs = 1'000;           // each try of a request-and-wait loop
  static constexpr uint64_t kFirstPauseUs = 10;
  static constexpr uint64_t kMaxPauseUs = 100'000;           // a pause never grows past the poll cap of 6.1
  static constexpr uint64_t kRequestBaseUs = 3'000;
  static constexpr uint64_t kRequestBusyWaitUs = 50'000;
  static constexpr uint64_t kBusyWaitStepUs = 10;
  static constexpr uint64_t kDiscreteReadyUs = 180'000'000;  // 180 s

  IntelXe2Pcode(IntelXe2Mmio& mmio, driver::ITimeSource& time) : mmio_(mmio), time_(time) {}
  IntelXe2Pcode(const IntelXe2Pcode&) = delete;
  IntelXe2Pcode& operator=(const IntelXe2Pcode&) = delete;

  // One command; `reply` (may be null) gets both data words after completion, also on an error code. `timeout_us` is the wait for
  // the busy bit.
  [[nodiscard]] PcodeStatus run(const PcodeCommand& command, PcodeReply* reply = nullptr, uint64_t timeout_us = kDefaultTimeoutUs);

  // Repeats `command` until it reports no error and (data0 & mask) == expected (6.5 step 4). The first loop lasts `base_us`, then the
  // busy-wait loop up to kRequestBusyWaitUs. Returns Ok, Dead, or Timeout (also when every try returned an error code).
  [[nodiscard]] PcodeStatus request_and_wait(const PcodeCommand& command, uint32_t mask, uint32_t expected,
                                             uint64_t base_us = kRequestBaseUs, PcodeReply* reply = nullptr);

  // 6.5 command 0x7E, 7.1 step 5: on a discrete part, waits until pcode reports its initialisation complete. `link_downgrade` (may be
  // null) gets bit 31 of the final reply. Ok, Timeout or Dead.
  [[nodiscard]] PcodeStatus wait_discrete_ready(uint64_t timeout_us = kDiscreteReadyUs, bool* link_downgrade = nullptr);

  // How many commands were written to the mailbox (for tests and diagnostics).
  uint32_t commands_sent() const { return __atomic_load_n(&commands_sent_, __ATOMIC_RELAXED); }

 private:
  PcodeStatus run_locked(const PcodeCommand& command, PcodeReply* reply, uint64_t timeout_us);
  // One loop of request-and-wait: tries until `budget_us` has passed. `doubling` selects the doubling pause (first loop) or a fixed
  // kBusyWaitStepUs (second loop).
  PcodeStatus loop_locked(const PcodeCommand& command, uint32_t mask, uint32_t expected, uint64_t budget_us, bool doubling,
                          PcodeReply* reply);

  IntelXe2Mmio& mmio_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
  uint32_t commands_sent_ = 0;
};

// --- 15.6: the scratch words pcode publishes, and the survivability decision

enum class BootStatus : uint8_t { NoFailure, CriticalFailure, NonCriticalFailure };

struct PcodeScratch {
  uint32_t words[8] = {};       // PCODE_SCRATCH(0..7); a word not flagged as valid by word 0 stays 0
  BootStatus boot = BootStatus::NoFailure;
  uint8_t boot_code = 0;        // bits 3:1 of word 0
  uint8_t breadcrumb_version = 0;
  bool fdo_mode = false;        // flash-descriptor override: the flash is writable directly (15.8)
  bool history = false;         // word 1 holds a postcode history
  bool overflow = false;        // word 2 holds the history's overflow
  bool auxinfo = false;         // words 3 to 7 hold auxiliary data

  // The postcode history (word 1), newest first: postcode(0) is the newest.
  uint8_t postcode(uint32_t index) const { return index < 4 ? static_cast<uint8_t>(words[1] >> (8 * index)) : 0; }
};
PcodeScratch decode_scratch(uint32_t word0);
// Reads word 0 and, as its flags say, the history, overflow and auxiliary words.
PcodeScratch read_scratch(IntelXe2Mmio& mmio);

enum class SurvivabilityDecision : uint8_t {
  Normal,       // bring the GTs up
  Enter,        // enter survivability mode (15.6)
  FailProbe,    // fail the probe without entering the mode
};
// 15.6 "Entering at boot". `pcode_ready` is the outcome of wait_discrete_ready(); `forced` is the administrator's switch;
// `virtual_function` never enters the mode. Only for discrete parts (Battlemage and later).
SurvivabilityDecision decide_survivability(bool pcode_ready, const PcodeScratch& scratch, bool forced, bool virtual_function);

// Battlemage `BMG_PCIE_CAP` (0x138340): the PCIe link can be downgraded (bits 1:0 = 2).
bool pcie_link_downgrade_capable(IntelXe2Mmio& mmio);

}  // namespace hardware::intel_xe2
