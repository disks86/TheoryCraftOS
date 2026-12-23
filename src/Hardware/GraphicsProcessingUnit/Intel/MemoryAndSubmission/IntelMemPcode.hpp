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

// The pcode mailbox (docs/Hardware/Intel/MemoryAndSubmission.md 6.5): commands to the power-management firmware through three registers,
// from gen 6 on. The mailbox registers need no forcewake (6.1). One command at a time: the instance's mutex serializes callers.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {

enum class PcodeStatus : uint8_t {
  Ok,
  Busy,                     // the mailbox was in use when the command was to be issued: nothing was written
  Timeout,                  // the busy bit did not clear in time
  Dead,                     // the mailbox read all-ones
  Unsupported,              // gen 2 to 5: there is no pcode mailbox
  // Error codes the firmware returned in bits 7:0 of the mailbox:
  IllegalCommand,
  FirmwareTimeout,          // the firmware itself timed out
  IllegalData,
  IllegalSubcommand,
  Locked,
  MinFrequencyRatioOutOfRange,
  Rejected,
  Unimplemented,            // gen 6: 0xff
  UnknownError,             // a code the document does not list
};
const char* pcode_status_name(PcodeStatus status);

class IntelMemPcode {
 public:
  static constexpr uint32_t kMailbox = 0x138124;
  static constexpr uint32_t kData0 = 0x138128;
  static constexpr uint32_t kData1 = 0x13812c;
  static constexpr uint32_t kReady = 1u << 31;          // busy: set by the driver, cleared by the firmware when done
  static constexpr uint32_t kErrorMask = 0xFF;
  // Commands used by this document (the full list is in the Registers companion).
  static constexpr uint8_t kWriteRc6Vids = 0x4, kReadRc6Vids = 0x5;
  static constexpr uint8_t kWriteMinFrequencyTable = 0x8, kReadMinFrequencyTable = 0x9;
  static constexpr uint8_t kReadOverclockParams = 0xc;
  static constexpr uint8_t kDynamicDutyCycleControl = 0x1a;   // Haswell and later: refines the efficient frequency
  // Wait schedules of 6.5 step 4.
  static constexpr uint64_t kReadBusyPollUs = 500, kReadSleepPollUs = 20'000;
  static constexpr uint64_t kWriteBusyPollUs = 250, kWriteDefaultTimeoutUs = 1'000;
  static constexpr uint64_t kSleepIntervalUs = 100;

  IntelMemPcode(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const IntelMemDevice& device);
  IntelMemPcode(const IntelMemPcode&) = delete;
  IntelMemPcode& operator=(const IntelMemPcode&) = delete;

  // The mailbox word for a command with its sub-parameters (bits 15:8 and 23:16).
  static constexpr uint32_t command(uint8_t command, uint8_t param1 = 0, uint8_t param2 = 0) {
    return uint32_t{command} | (uint32_t{param1} << 8) | (uint32_t{param2} << 16);
  }

  // A read: `*data0` is the argument going in and the result coming out; `data1`, if given, the second argument and second result.
  [[nodiscard]] PcodeStatus read(uint32_t mailbox_command, uint32_t* data0, uint32_t* data1 = nullptr);
  // A write: busy-polls 250 us, then waits up to `timeout_us` in all.
  [[nodiscard]] PcodeStatus write(uint32_t mailbox_command, uint32_t data0, uint32_t data1 = 0, uint64_t timeout_us = kWriteDefaultTimeoutUs);

  // The firmware's error code (bits 7:0 of the mailbox after a command) as this generation decodes it.
  PcodeStatus decode_error(uint32_t code) const;

 private:
  PcodeStatus run(uint32_t mailbox_command, uint32_t data0, uint32_t data1, uint64_t busy_us, uint64_t total_us);

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  IntelMemDevice device_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::intel_mem
