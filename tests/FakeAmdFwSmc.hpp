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

// A model of the SMU 7 SMC behind its index/data pair (docs/Hardware/AMD/FirmwarePspSmu.md sections 5.3, 6.9 and 7.4), on a RegisterModel:
//   - the indirect space: a write to the index register selects an SMC address; the data register reads and writes that address; with the
//     auto-increment bit set in the access-control register, each data access moves the index on by 4;
//   - the SMC itself: SMC_SYSCON_RESET_CNTL.rst_reg going from 1 to 0 with the clock on starts the uploaded image. In non-protected mode
//     the start sets FIRMWARE_FLAGS.INTERRUPTS_ENABLED when address 0 holds the jump 0xE0008040; in protected mode it sets
//     RCU_UC_EVENTS.INTERRUPTS_ENABLED, the Test message (argument 0x20000) then sets SMU_STATUS.SMU_DONE and SMU_PASS (if `pass`), and the
//     next reset pulse sets FIRMWARE_FLAGS.INTERRUPTS_ENABLED;
//   - the message mailbox (SMC_MESSAGE_0 / SMC_RESP_0 / SMC_MSG_ARG_0) answers 1 and records the messages.
// Assumptions of this model: RCU_UC_EVENTS.boot_seq_done is set from the start; the SMC answers at once.
#pragma once
#include <functional>
#include <map>
#include <vector>
#include "RegisterModel.hpp"

namespace amd_fw_test {

class FakeAmdFwSmc {
 public:
  struct Layout {
    uint32_t index, data, access_cntl, auto_increment;
    uint32_t message = 0x94, response = 0x95, argument = 0xA4;
  };

  FakeAmdFwSmc(drivertest::RegisterModel& mmio, Layout layout) : m_(mmio), l_(layout) {
    m_.define(4ull * l_.index).on_write([this](uint64_t v) { index_ = static_cast<uint32_t>(v); });
    m_.define(4ull * l_.data)
        .on_write([this](uint64_t v) {
          store(index_, static_cast<uint32_t>(v));
          step();
        })
        .on_read([this](uint64_t) -> uint64_t {
          const uint32_t v = load(index_);
          step();
          return v;
        });
    m_.poke(4ull * l_.response, 1);
    m_.define(4ull * l_.message).on_write([this](uint64_t v) {
      messages.push_back(static_cast<uint32_t>(v));
      arguments.push_back(static_cast<uint32_t>(m_.peek(4ull * l_.argument)));
      if (static_cast<uint32_t>(v) == 0x100 && arguments.back() == 0x20000 && protected_started_) {
        mem[kSmuStatus] = 1u | (pass ? 2u : 0u);
      }
      uint32_t response = message_response;
      if (on_message) response = on_message(static_cast<uint32_t>(v), arguments.back(), response);
      m_.poke(4ull * l_.response, response);
    });
    mem[kRcuUcEvents] = 0x80;   // boot_seq_done
  }

  static constexpr uint32_t kResetCntl = 0x80000000, kClockCntl = 0x80000004, kPc = 0x80000370, kRcuUcEvents = 0xC0000004,
                            kSmuStatus = 0xE0003088, kSmuFirmware = 0xE00030A4, kFirmwareFlags = 0x3F000;

  std::map<uint32_t, uint32_t> mem;   // SMC address (dword aligned) -> value
  std::vector<uint32_t> messages, arguments;
  uint32_t message_response = 1;
  // Called for every message with its argument register and the response about to be given; returns the response (and may change mem,
  // e.g. SMC_SYSCON_MSG_ARG_0 for a query).
  std::function<uint32_t(uint32_t message, uint32_t argument, uint32_t response)> on_message;
  bool pass = true;
  bool never_start = false;
  int starts = 0;
  std::vector<uint32_t> uploaded;   // the dwords written from 0x20000 with auto-increment, in order

  uint32_t load(uint32_t address) const {
    auto it = mem.find(address & ~3u);
    return it == mem.end() ? 0 : it->second;
  }

 private:
  void step() {
    if (m_.peek(4ull * l_.access_cntl) & l_.auto_increment) index_ += 4;
  }
  void store(uint32_t address, uint32_t value) {
    address &= ~3u;
    if (m_.peek(4ull * l_.access_cntl) & l_.auto_increment) uploaded.push_back(value);
    const uint32_t old = load(address);
    mem[address] = value;
    if (address == kResetCntl && (old & 1) && !(value & 1)) reset_released();
  }
  void reset_released() {
    if (never_start || (load(kClockCntl) & 1)) return;
    ++starts;
    const bool protected_mode = (load(kSmuFirmware) & (1u << 16)) != 0;
    if (!protected_mode) {
      if (load(0) == 0xE0008040u) mem[kFirmwareFlags] = 1;
      return;
    }
    if (!protected_started_) {
      protected_started_ = true;
      mem[kRcuUcEvents] |= 1u << 16;
      return;
    }
    mem[kFirmwareFlags] = 1;   // the reset pulse after a passed start
  }

  drivertest::RegisterModel& m_;
  Layout l_;
  uint32_t index_ = 0;
  bool protected_started_ = false;
};

}  // namespace amd_fw_test
