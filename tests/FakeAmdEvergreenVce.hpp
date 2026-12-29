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

// A made-up VCE 1.0 block on the board's MMIO (docs/Hardware/AMD/RadeonKmsCore.md 13.2, as Aruba carries it): the firmware signature
// check (FW_REG_STATUS reports done, and pass when LMI_FW_START_KEYSEL holds `expected_key`), a VCPU that reports loaded (or never), and
// two rings that execute their commands from GPU memory when the write pointer moves: NO_OP, END, TRAP, IB (the IB's packets are
// recorded by type), FENCE (the sequence number written to the address), SEMAPHORE (recorded).
//
// Assumptions of this model: commands are read in place, one ring at a time; the ring size register holds words, as the driver
// writes it; an IB's packets are [size in bytes, type, ...] and are walked only to record their types.
#pragma once
#include <stdint.h>
#include <functional>
#include <vector>
#include "FakeAmdEvergreenEngines.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdEvergreenVce {
 public:
  static constexpr uint32_t kStatus = 0x20004, kFwRegStatus = 0x20E10, kKeysel = 0x20E18;
  static constexpr uint32_t kBaseLo[2] = {0x20180, 0x2016C}, kBaseHi[2] = {0x20184, 0x20170}, kSize[2] = {0x20188, 0x20174};
  static constexpr uint32_t kRptr[2] = {0x2018C, 0x20178}, kWptr[2] = {0x20190, 0x2017C};
  static constexpr uint32_t kEclkStatus = 0x624;   // CG_ECLK_STATUS (the clock code polls it)

  FakeAmdEvergreenVce(RegisterModel& mmio, FakeAmdEvergreenMemory& memory) : mmio_(mmio), memory_(memory) {
    mmio_.define(kStatus).on_read([this](uint64_t value) -> uint64_t {
      return (value & ~uint64_t{2}) | (vcpu_loads ? 2u : 0u);
    });
    mmio_.define(kFwRegStatus).on_read([this](uint64_t) -> uint64_t {
      ++fw_reads_;
      const bool pass = mmio_.peek(kKeysel) == expected_key;
      return 0x800u | (pass ? 0x8u : 0u);
    });
    for (uint32_t n = 0; n < 2; ++n) {
      mmio_.define(kWptr[n]).on_write([this, n](uint64_t v) { run(n, static_cast<uint32_t>(v)); });
    }
  }

  bool vcpu_loads = true;
  bool rings_run = true;           // false: the read pointer never moves
  bool drop_fences = false;        // fences are not written (the IB test then times out)
  uint32_t expected_key = 0x100;   // the key of the image's first signature entry
  std::function<void()> on_trap;

  uint32_t fences(uint32_t n) const { return fences_[n]; }
  uint32_t ends(uint32_t n) const { return ends_[n]; }
  uint32_t traps() const { return traps_; }
  uint32_t ibs() const { return ibs_; }
  uint32_t bad_addresses() const { return bad_addresses_; }
  uint32_t fw_reads() const { return fw_reads_; }
  uint32_t semaphores() const { return semaphores_; }
  const std::vector<uint32_t>& ib_packet_types() const { return ib_packet_types_; }
  const std::vector<uint64_t>& fence_addresses() const { return fence_addresses_; }

 private:
  void run(uint32_t n, uint32_t wptr) {
    if (!rings_run) return;
    const uint32_t words = static_cast<uint32_t>(mmio_.peek(kSize[n]));
    if (words == 0 || (words & (words - 1)) != 0) return;
    const uint64_t base = (mmio_.peek(kBaseHi[n]) << 32) | (mmio_.peek(kBaseLo[n]) & 0xFFFFFFFFu);
    uint32_t rptr = static_cast<uint32_t>(mmio_.peek(kRptr[n])) & (words - 1);
    const uint32_t end = wptr & (words - 1);
    auto word = [&](uint32_t i) { return load(base + uint64_t{(rptr + i) & (words - 1)} * 4); };
    while (rptr != end) {
      const uint32_t command = word(0);
      uint32_t length = 1;
      if (command == 1) {
        ++ends_[n];
      } else if (command == 4) {
        ++traps_;
        if (on_trap) on_trap();
      } else if (command == 2) {
        run_ib(uint64_t{word(1)} | (uint64_t{word(2)} << 32), word(3));
        length = 4;
      } else if (command == 3) {
        const uint64_t address = uint64_t{word(1)} | (uint64_t{word(2)} << 32);
        fence_addresses_.push_back(address);
        if (!drop_fences) {
          store(address, word(3));
          ++fences_[n];
        }
        length = 4;
      } else if (command == 6) {
        ++semaphores_;
        length = 4;   // the END after a signal is a command of its own
      }
      rptr = (rptr + length) & (words - 1);
    }
    mmio_.poke(kRptr[n], rptr);
  }
  void run_ib(uint64_t address, uint32_t words) {
    ++ibs_;
    uint32_t at = 0;
    while (at + 1 < words) {
      const uint32_t bytes = load(address + uint64_t{at} * 4);
      if (bytes < 8 || (bytes & 3) != 0) break;
      ib_packet_types_.push_back(load(address + uint64_t{at + 1} * 4));
      at += bytes / 4;
    }
  }
  uint32_t load(uint64_t a) {
    uint32_t v = 0;
    if (!memory_.read32(a, &v)) ++bad_addresses_;
    return v;
  }
  void store(uint64_t a, uint32_t v) {
    if (!memory_.write32(a, v)) ++bad_addresses_;
  }

  RegisterModel& mmio_;
  FakeAmdEvergreenMemory& memory_;
  uint32_t fences_[2] = {}, ends_[2] = {};
  uint32_t traps_ = 0, ibs_ = 0, semaphores_ = 0, bad_addresses_ = 0, fw_reads_ = 0;
  std::vector<uint32_t> ib_packet_types_;
  std::vector<uint64_t> fence_addresses_;
};

}  // namespace drivertest
