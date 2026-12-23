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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"

namespace hardware::intel_mem {

const char* pcode_status_name(PcodeStatus status) {
  switch (status) {
    case PcodeStatus::Ok: return "ok";
    case PcodeStatus::Busy: return "mailbox busy";
    case PcodeStatus::Timeout: return "mailbox timed out";
    case PcodeStatus::Dead: return "mailbox reads all-ones";
    case PcodeStatus::Unsupported: return "no pcode mailbox";
    case PcodeStatus::IllegalCommand: return "illegal command";
    case PcodeStatus::FirmwareTimeout: return "pcode timed out";
    case PcodeStatus::IllegalData: return "illegal data";
    case PcodeStatus::IllegalSubcommand: return "illegal subcommand";
    case PcodeStatus::Locked: return "locked";
    case PcodeStatus::MinFrequencyRatioOutOfRange: return "minimum frequency table ratio out of range";
    case PcodeStatus::Rejected: return "rejected";
    case PcodeStatus::Unimplemented: return "unimplemented command";
    case PcodeStatus::UnknownError: return "unknown pcode error";
  }
  return "unknown";
}

IntelMemPcode::IntelMemPcode(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const IntelMemDevice& device)
    : bar0_(bar0), time_(time), device_(device) {}

PcodeStatus IntelMemPcode::decode_error(uint32_t code) const {
  code &= kErrorMask;
  if (code == 0) return PcodeStatus::Ok;
  if (device_.graphics_version < 700) {
    switch (code) {
      case 0x1: return PcodeStatus::IllegalCommand;
      case 0x2: return PcodeStatus::MinFrequencyRatioOutOfRange;
      case 0x3: return PcodeStatus::FirmwareTimeout;
      case 0xff: return PcodeStatus::Unimplemented;
      default: return PcodeStatus::UnknownError;
    }
  }
  switch (code) {
    case 0x1: return PcodeStatus::IllegalCommand;
    case 0x2: return PcodeStatus::FirmwareTimeout;
    case 0x3: return PcodeStatus::IllegalData;
    case 0x4: return PcodeStatus::IllegalSubcommand;
    case 0x6: return PcodeStatus::Locked;
    case 0x10: return PcodeStatus::MinFrequencyRatioOutOfRange;
    case 0x11: return PcodeStatus::Rejected;
    default: return PcodeStatus::UnknownError;
  }
}

PcodeStatus IntelMemPcode::run(uint32_t mailbox_command, uint32_t data0, uint32_t data1, uint64_t busy_us, uint64_t total_us) {
  if (device_.graphics_version < 600) [[unlikely]] return PcodeStatus::Unsupported;
  // 1. The mailbox must be free.
  const uint32_t before = bar0_.read32(kMailbox);
  if (before == 0xFFFFFFFFu) [[unlikely]] return PcodeStatus::Dead;
  if ((before & kReady) != 0) [[unlikely]] return PcodeStatus::Busy;
  // 2, 3. Arguments, then the command with the busy bit.
  bar0_.write32(kData0, data0);
  bar0_.write32(kData1, data1);
  bar0_.write32(kMailbox, kReady | (mailbox_command & ~kReady));
  // 4. Busy-poll, then the slower wait for the rest of the time.
  uint32_t last = 0;
  bool done = bar0_.poll32(kMailbox, kReady, 0, time_, busy_us, 1, &last);
  if (!done && last != 0xFFFFFFFFu) done = bar0_.poll32(kMailbox, kReady, 0, time_, total_us > busy_us ? total_us - busy_us : 0, kSleepIntervalUs, &last);
  if (last == 0xFFFFFFFFu) [[unlikely]] return PcodeStatus::Dead;
  if (!done) [[unlikely]] return PcodeStatus::Timeout;
  // 5. The error code.
  return decode_error(last & kErrorMask);
}

PcodeStatus IntelMemPcode::read(uint32_t mailbox_command, uint32_t* data0, uint32_t* data1) {
  kernel::ScopedMutex lock(mutex_);
  const PcodeStatus status = run(mailbox_command, *data0, data1 ? *data1 : 0, kReadBusyPollUs, kReadBusyPollUs + kReadSleepPollUs);
  if (status != PcodeStatus::Ok) [[unlikely]] return status;
  *data0 = bar0_.read32(kData0);
  if (data1) *data1 = bar0_.read32(kData1);
  return PcodeStatus::Ok;
}

PcodeStatus IntelMemPcode::write(uint32_t mailbox_command, uint32_t data0, uint32_t data1, uint64_t timeout_us) {
  kernel::ScopedMutex lock(mutex_);
  return run(mailbox_command, data0, data1, kWriteBusyPollUs, kWriteBusyPollUs + timeout_us);
}

}  // namespace hardware::intel_mem
