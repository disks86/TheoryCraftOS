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

// Host tests only: the GPU family unit's side of the radeon video clocks (hardware::amd_video::AmdVideoClockPlatform), written from
// docs/Hardware/AMD/VideoCodecs.Legacy.md 1.10 and 2.4.
//
// Assumptions of this model:
// - The SMC space is plain storage, except that a PLL control register named with pll_control() answers CTLACK and CTLACK2 (bits 30
//   and 31) while its CTLREQ (bit 3) is set, unless `never_ack`, and a status register named with clock_status() reads bit 0 set
//   unless `status_stuck`.
// - The AtomBIOS answers post divider = clock / 10000 + 1 (any rule will do: the tests check that the answer is written), or refuses
//   when `atom_refuses`.
// - The SMU acknowledges every message unless `smu_refuses`.
// Every call is a line in the shared EventLog ("smc w 0xc0030600 0x4", "atom 1 40000", "smu 0x12e 0x3").
#pragma once
#include <stdint.h>
#include <map>
#include <set>
#include <string>
#include "DriverEventLog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRadeonClocks.hpp"

namespace drivertest {

class FakeAmdVideoClockPlatform final : public hardware::amd_video::AmdVideoClockPlatform {
 public:
  explicit FakeAmdVideoClockPlatform(EventLog* log = nullptr) : log_(log) {}

  uint32_t smc_read(uint32_t address) override {
    uint32_t value = smc[address];
    if (controls.count(address)) {
      const bool ack = !never_ack && (value & 8) != 0;
      value = ack ? (value | 0xC0000000u) : (value & ~0xC0000000u);
    }
    if (statuses.count(address)) value = status_stuck ? (value & ~1u) : (value | 1u);
    ++smc_reads;
    add("smc r " + hex(address) + " " + hex(value));
    return value;
  }
  void smc_write(uint32_t address, uint32_t value) override {
    smc[address] = value;
    writes.emplace_back(address, value);
    add("smc w " + hex(address) + " " + hex(value));
  }
  bool atom_post_divider(hardware::amd_video::AtomDividerMode mode, uint32_t clock, uint32_t* post_divider) override {
    add("atom " + std::to_string(static_cast<uint32_t>(mode)) + " " + std::to_string(clock));
    ++atom_queries;
    if (atom_refuses) return false;
    *post_divider = atom_answer_override ? atom_answer_override : clock / 10000 + 1;
    return true;
  }
  bool smu_message(uint16_t message, bool has_argument, uint32_t argument) override {
    add("smu " + hex(message) + (has_argument ? " " + hex(argument) : std::string()));
    return !smu_refuses;
  }

  void pll_control(uint32_t address) { controls.insert(address); }
  void clock_status(uint32_t address) { statuses.insert(address); }

  std::map<uint32_t, uint32_t> smc;
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  std::set<uint32_t> controls, statuses;
  bool never_ack = false, status_stuck = false, atom_refuses = false, smu_refuses = false;
  uint32_t atom_answer_override = 0;
  uint32_t atom_queries = 0, smc_reads = 0;

 private:
  void add(const std::string& line) {
    if (log_) log_->add(line);
  }
  EventLog* log_;
};

}  // namespace drivertest
