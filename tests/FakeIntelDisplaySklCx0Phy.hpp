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

// A model of the C10/C20/LT PHY message bus (docs/Hardware/Intel/DisplaySkylakeAndLater.md 6.3, 12.6.5, 12.6.6), written from the
// document's register description, not from the driver: per port and PHY lane, a 4 KiB byte register file behind the M2P/P2M
// registers, and the C20 16-bit context SRAM behind the indirect address/data bytes.
//
// Assumptions of this model:
//   - A transaction completes in the write that starts it: TRANSACTION_PENDING reads back clear at once (unless stuck_pending).
//   - Reads answer type 4 (read ack) with the byte; committed writes answer type 5 (write ack); uncommitted writes set no response.
//   - P2M_MSGBUS_STATUS bits 31 and 15 are write-one-to-clear, the rest read-only.
//   - TRANSACTION_RESET clears the control register at once (unless stuck_reset).
//   - C20 SRAM: the word is stored when its low data byte (0xC04) is written; a read loads 0xC09/0xC08 when the low read-address byte
//     (0xC06) is written.
//   - A P2P write (bit 24) behaves like a committed write and its acknowledge appears in the normal status register.
//   - Version 35 (LT PHY) has no C20 SRAM: its bytes at 0xC02-0xC09 are plain registers.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklMsgBus.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelDisplaySklCx0Phy {
 public:
  using Bus = hardware::intel_display_skl::IntelDisplaySklMsgBus;
  enum class Failure : uint8_t { None, NoResponse, TimerExpired, Error, WrongResponse, StuckPending };
  struct Transaction {
    uint8_t port, lane;
    uint32_t command;   // 1, 2, 3; 2 with p2p = true for a P2P write
    bool p2p;
    uint16_t address;
    uint8_t data;
  };

  RegisterModel& r;
  uint8_t version;
  std::vector<Transaction> log;
  uint32_t fail_count = 0;          // the next fail_count transactions fail with `failure`
  uint32_t fail_skip = 0;           // ... after this many more have succeeded
  Failure failure = Failure::None;
  bool stuck_reset = false;
  uint32_t resets = 0;

  FakeIntelDisplaySklCx0Phy(RegisterModel& registers, uint8_t display_version) : r(registers), version(display_version) {
    static constexpr uint8_t kPorts[] = {0, 1, 3, 4, 5, 6};
    for (uint8_t port : kPorts) {
      for (uint8_t lane = 0; lane < 2; ++lane) {
        const uint32_t control = Bus::control_offset(version, port, lane);
        r.define(control).on_write([this, port, lane, control](uint64_t v) { on_control(port, lane, control, uint32_t(v)); });
        r.define(control + 8).write_one_to_clear(Bus::kResponseReady | Bus::kErrorSet).read_only(~uint64_t(Bus::kResponseReady | Bus::kErrorSet));
      }
    }
  }

  uint8_t& reg(uint8_t port, uint8_t lane, uint16_t address) { return file_[key(port, lane)][address & 0xFFF]; }
  uint16_t& sram(uint8_t port, uint8_t lane, uint16_t address) { return sram_[key(port, lane)][address]; }
  uint32_t count(uint32_t command) const {
    uint32_t n = 0;
    for (const Transaction& t : log) n += t.command == command;
    return n;
  }

 private:
  static uint32_t key(uint8_t port, uint8_t lane) { return uint32_t(port) * 2u + lane; }

  void respond(uint32_t status, uint32_t type, uint8_t data, bool error) {
    r.poke(status, Bus::kResponseReady | (type << Bus::kCommandShift) | (uint32_t{data} << 16) | (error ? Bus::kErrorSet : 0u));
  }

  void on_control(uint8_t port, uint8_t lane, uint32_t control, uint32_t v) {
    std::lock_guard<std::mutex> guard(mutex_);   // (poke takes the model's own lock; the model never calls back into this one)
    const uint32_t status = control + 8;
    if (v & Bus::kTransactionReset) {
      ++resets;
      if (!stuck_reset) r.poke(control, 0);
      return;
    }
    const bool p2p = (v & Bus::kP2pPending) != 0;
    if (!(v & Bus::kPending) && !p2p) return;
    const uint32_t command = (v >> Bus::kCommandShift) & 0xFu;
    const uint16_t address = uint16_t(v & 0xFFFu);
    const uint8_t data = uint8_t(v >> 16);
    log.push_back({port, lane, command, p2p, address, data});
    Failure f = Failure::None;
    if (fail_skip) {
      --fail_skip;
    } else if (fail_count) {
      --fail_count;
      f = failure;
    }
    if (f == Failure::StuckPending) return;   // pending stays set
    r.poke(control, v & ~(Bus::kPending | Bus::kP2pPending));
    if (f == Failure::NoResponse || f == Failure::TimerExpired) {
      if (f == Failure::TimerExpired) r.poke_bits(Bus::timer_offset(version, port, lane), Bus::kTimerTimedOut);
      return;
    }
    const bool error = f == Failure::Error;
    auto& file = file_[key(port, lane)];
    if (command == Bus::kCommandRead) {
      respond(status, f == Failure::WrongResponse ? Bus::kResponseWriteAck : Bus::kResponseReadAck, file[address], error);
      return;
    }
    if (command != Bus::kCommandWriteCommitted && command != Bus::kCommandWriteUncommitted) return;
    if (!error) {
      file[address] = data;
      if (version < 35) c20_side_effects(port, lane, address);   // the LT PHY has no C20 SRAM: 0xC02-0xC09 are its own registers
    }
    if (command == Bus::kCommandWriteCommitted) respond(status, f == Failure::WrongResponse ? Bus::kResponseReadAck : Bus::kResponseWriteAck, 0, error);
    else if (error) r.poke(status, Bus::kErrorSet);
  }

  void c20_side_effects(uint8_t port, uint8_t lane, uint16_t address) {
    auto& file = file_[key(port, lane)];
    auto& words = sram_[key(port, lane)];
    if (address == Bus::kC20WrDataL) {
      const uint16_t at = uint16_t(file[Bus::kC20WrAddressH] << 8 | file[Bus::kC20WrAddressL]);
      words[at] = uint16_t(file[Bus::kC20WrDataH] << 8 | file[Bus::kC20WrDataL]);
    } else if (address == Bus::kC20RdAddressL) {
      const uint16_t at = uint16_t(file[Bus::kC20RdAddressH] << 8 | file[Bus::kC20RdAddressL]);
      const uint16_t word = words[at];
      file[Bus::kC20RdDataH] = uint8_t(word >> 8);
      file[Bus::kC20RdDataL] = uint8_t(word);
    }
  }

  std::map<uint32_t, std::map<uint16_t, uint8_t>> file_;
  std::map<uint32_t, std::map<uint16_t, uint16_t>> sram_;
  std::mutex mutex_;
};

}  // namespace drivertest
