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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPcode.hpp"

namespace hardware::intel_display_skl {

const char* pcode_status_name(PcodeStatus status) {
  switch (status) {
    case PcodeStatus::Ok: return "ok";
    case PcodeStatus::Busy: return "mailbox busy";
    case PcodeStatus::TimedOut: return "mailbox timed out";
    case PcodeStatus::IllegalCommand: return "illegal command";
    case PcodeStatus::FirmwareTimeout: return "pcode timeout";
    case PcodeStatus::IllegalData: return "illegal data";
    case PcodeStatus::IllegalSubcommand: return "illegal subcommand";
    case PcodeStatus::Locked: return "locked";
    case PcodeStatus::OutOfRange: return "out of range";
    case PcodeStatus::Rejected: return "rejected";
    case PcodeStatus::UnknownError: return "unknown error";
    case PcodeStatus::NotAcknowledged: return "not acknowledged";
    case PcodeStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

PcodeStatus IntelDisplaySklPcode::status_of(uint32_t code) {
  switch (code & 0xFFu) {
    case 0x00: return PcodeStatus::Ok;
    case 0x01: return PcodeStatus::IllegalCommand;
    case 0x02: return PcodeStatus::FirmwareTimeout;
    case 0x03: return PcodeStatus::IllegalData;
    case 0x04: return PcodeStatus::IllegalSubcommand;
    case 0x06: return PcodeStatus::Locked;
    case 0x10: return PcodeStatus::OutOfRange;
    case 0x11: return PcodeStatus::Rejected;
    default: return PcodeStatus::UnknownError;
  }
}

PcodeStatus IntelDisplaySklPcode::transact(uint32_t mbox, uint32_t* data0, uint32_t* data1, uint64_t timeout_us, bool read_reply) {
  const uint32_t before = r_.read32(kMailbox);
  if (before == 0xFFFFFFFFu) [[unlikely]] return PcodeStatus::DeviceNotAnswering;
  if (before & kReady) [[unlikely]] return PcodeStatus::Busy;
  r_.write32(kData0, data0 ? *data0 : 0);
  r_.write32(kData1, data1 ? *data1 : 0);
  r_.write32(kMailbox, kReady | (mbox & ~kReady));
  // 500 µs of short polls first (most commands finish within them), then millisecond sleeps up to the timeout.
  uint32_t last = 0;
  const uint64_t busy = timeout_us < kBusyWaitUs ? timeout_us : kBusyWaitUs;
  bool done = r_.poll32(kMailbox, kReady, 0, time_, busy, 10, &last);
  if (!done && timeout_us > busy) done = r_.poll32(kMailbox, kReady, 0, time_, timeout_us - busy, 1'000, &last);
  if (!done) [[unlikely]] return last == 0xFFFFFFFFu ? PcodeStatus::DeviceNotAnswering : PcodeStatus::TimedOut;
  if (read_reply) {
    if (data0) *data0 = r_.read32(kData0);
    if (data1) *data1 = r_.read32(kData1);
  }
  return status_of(last & 0xFFu);
}

PcodeStatus IntelDisplaySklPcode::read(uint32_t mbox, uint32_t* data0, uint32_t* data1) {
  kernel::ScopedMutex hold(mutex_);
  return transact(mbox, data0, data1, kReadTimeoutUs, true);
}

PcodeStatus IntelDisplaySklPcode::write(uint32_t mbox, uint32_t value, uint64_t timeout_us) {
  kernel::ScopedMutex hold(mutex_);
  uint32_t data0 = value, data1 = 0;
  return transact(mbox, &data0, &data1, timeout_us, false);
}

PcodeStatus IntelDisplaySklPcode::request(uint32_t mbox, uint32_t request, uint32_t reply_mask, uint32_t reply_value, uint32_t timeout_base_ms) {
  static constexpr uint64_t kExtraUs = 50'000;
  const uint64_t start = time_.now_us();
  const uint64_t base_us = uint64_t{timeout_base_ms} * 1'000;
  for (;;) {
    uint32_t reply = request;
    PcodeStatus status;
    {
      kernel::ScopedMutex hold(mutex_);
      status = transact(mbox, &reply, nullptr, kReadTimeoutUs, true);
    }
    if (status != PcodeStatus::Ok) [[unlikely]] return status;
    if ((reply & reply_mask) == reply_value) return PcodeStatus::Ok;
    const uint64_t spent = time_.now_us() - start;
    if (spent >= base_us + kExtraUs) [[unlikely]] return PcodeStatus::NotAcknowledged;
    // Every 10 µs within the base time; after it, with pauses that let other work run (the "preemption allowed" phase).
    time_.delay_us(spent < base_us ? 10 : 1'000);
  }
}

PcodeStatus IntelDisplaySklPcode::wait_initialised(uint32_t timeout_ms) {
  const uint64_t start = time_.now_us();
  const uint64_t limit = uint64_t{timeout_ms} * 1'000;
  for (;;) {
    uint32_t data = 0;
    const PcodeStatus status = read(pcode::kDg1Status | pcode::kDg1UncoreGetInitStatus, &data, nullptr);
    // Busy or a firmware that does not answer yet are both "not initialised yet"; a hard error code is final.
    if (status == PcodeStatus::Ok && (data & pcode::kDg1UncoreInitStatusComplete) != 0) return PcodeStatus::Ok;
    if (status != PcodeStatus::Ok && status != PcodeStatus::Busy && status != PcodeStatus::TimedOut) [[unlikely]] return status;
    if (time_.now_us() - start >= limit) [[unlikely]] return PcodeStatus::TimedOut;
    time_.delay_us(10'000);
  }
}

}  // namespace hardware::intel_display_skl
