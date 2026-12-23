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

// A UVD block for the Evergreen bring-up tests (docs/Hardware/AMD/EvergreenNorthernIslands.md 13.1, RadeonKmsCore.md 13.1): the VCPU
// reports running, the ring is read from the address the driver gave (UVD_RBC_RB_BASE with the buffer's bits 39:32 from
// UVD_LMI_EXT40_ADDR) and each register write it carries is executed: UVD_CONTEXT_ID is stored; a VCPU command 0 on the ring is a fence
// (UVD_CONTEXT_ID written to DATA1:DATA0), inside an IB it hands over a message (whose address and first words are recorded); command 2
// is the trap; UVD_RBC_IB_SIZE runs the IB at UVD_RBC_IB_BASE. The UPLL acknowledges its control requests, and the IGP clock status bits
// read as set, so the clocks of either path come up.
#pragma once
#include <stdint.h>
#include <functional>
#include <vector>
#include "FakeAmdEvergreenEngines.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdEvergreenUvd {
 public:
  static constexpr uint32_t kStatus = 0xF6BC, kRbBase = 0xF68C, kRbRptr = 0xF690, kRbWptr = 0xF694, kRbCntl = 0xF6A4;
  static constexpr uint32_t kIbBase = 0xF684, kIbSize = 0xF688, kContextId = 0xF6F4, kExt40 = 0xF498, kChipId = 0xF4D4;
  static constexpr uint32_t kCmd = 0xEF0C, kData0 = 0xEF10, kData1 = 0xEF14, kNoOp = 0xEFFC, kSemaCmd = 0xEF08;
  static constexpr uint32_t kUpllFunc = 0x718;

  FakeAmdEvergreenUvd(RegisterModel& mmio, FakeAmdEvergreenMemory& memory) : mmio_(mmio), memory_(memory) {
    mmio_.define(kStatus).on_read([this](uint64_t) -> uint64_t { return responding ? 2u : 0u; });
    mmio_.define(kRbWptr).on_write([this](uint64_t v) { run(static_cast<uint32_t>(v)); });
    mmio_.define(kUpllFunc).on_write([this](uint64_t v) {
      const uint32_t value = static_cast<uint32_t>(v);
      mmio_.poke(kUpllFunc, (value & 8) != 0 && upll_acknowledges ? (value | 0xC0000000u) : (value & ~0xC0000000u));
    });
    for (const uint32_t status : {0x614u, 0x61Cu, 0x624u}) mmio_.poke(status, 1);   // CG_DCLK/VCLK/ECLK_STATUS
  }

  bool responding = true;          // the VCPU reports running
  bool upll_acknowledges = true;
  bool drop_fences = false;        // fences are not written (the IB test then times out)
  std::function<void()> on_trap;

  uint32_t traps() const { return traps_; }
  uint32_t fences() const { return fences_; }
  uint32_t bad_addresses() const { return bad_addresses_; }
  const std::vector<uint64_t>& messages() const { return messages_; }        // message addresses handed over in IBs
  const std::vector<uint32_t>& message_types() const { return message_types_; }
  const std::vector<uint32_t>& semaphore_commands() const { return semaphore_commands_; }

 private:
  uint64_t high_bits() const { return (mmio_.peek(kExt40) & 0xFF) << 32; }
  void run(uint32_t wptr) {
    const uint32_t bufsz = static_cast<uint32_t>(mmio_.peek(kRbCntl) & 0x1F);
    if (bufsz < 4) return;
    const uint32_t words = (1u << bufsz) / 4;
    const uint64_t base = high_bits() | (mmio_.peek(kRbBase) & 0xFFFFFFFFu);
    uint32_t rptr = static_cast<uint32_t>(mmio_.peek(kRbRptr)) & (words - 1);
    const uint32_t end = wptr & (words - 1);
    while (rptr != end) {
      const uint32_t header = load(base + uint64_t{rptr} * 4);
      const uint32_t value = load(base + uint64_t{(rptr + 1) & (words - 1)} * 4);
      execute(header, value, false);
      rptr = (rptr + 2) & (words - 1);
    }
    mmio_.poke(kRbRptr, rptr);
  }
  void execute(uint32_t header, uint32_t value, bool in_ib) {
    const uint32_t reg = (header & 0xFFFF) << 2;
    if (reg == kNoOp) return;
    mmio_.poke(reg, value);
    if (reg == kSemaCmd) semaphore_commands_.push_back(value);
    if (reg == kIbSize) run_ib(high_bits() | (mmio_.peek(kIbBase) & 0xFFFFFFFFu), value);
    if (reg != kCmd) return;
    const uint64_t address = ((mmio_.peek(kData1) & 0xFF) << 32) | (mmio_.peek(kData0) & 0xFFFFFFFFu);
    if (value == 0 && !in_ib) {
      if (address != 0 && !drop_fences) {
        store(address, static_cast<uint32_t>(mmio_.peek(kContextId)));
        ++fences_;
      }
    } else if (value == 0) {
      messages_.push_back(address);
      message_types_.push_back(load(address + 4));
    } else if (value == 2) {
      ++traps_;
      if (on_trap) on_trap();
    }
  }
  void run_ib(uint64_t address, uint32_t words) {
    for (uint32_t i = 0; i + 1 < words; i += 2) execute(load(address + uint64_t{i} * 4), load(address + uint64_t{i + 1} * 4), true);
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
  uint32_t traps_ = 0, fences_ = 0, bad_addresses_ = 0;
  std::vector<uint64_t> messages_;
  std::vector<uint32_t> message_types_;
  std::vector<uint32_t> semaphore_commands_;
};

}  // namespace drivertest
