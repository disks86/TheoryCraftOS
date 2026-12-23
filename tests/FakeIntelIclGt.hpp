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

// Host tests only: a Gen11 GT register model, written from docs/Hardware/Intel/Gen11IceLake.md (not from the unit's code), on top of
// the intel_mem rig (tests/FakeIntelMemRig.hpp: the BAR model with the forcewake wells, the unit's forcewake and uncore objects).
//
// Assumptions of this model (each one a reading of the document):
//  1. Masked registers (section 5: "masked" in the tables, 16.2/16.3 "(masked)") keep bits 15:0 only; a write changes the bits whose enable
//     bit (31:16) is set and reads give bits 15:0 with 31:16 as 0.
//  2. Multicast registers (6.2): a write reaches every instance; a read returns the instance the MCR selector (0xFDC bits 26:24) names, and
//     0 when that subslice is fused off (`subslice_mask`). For the L3 bank range 0xB100-0xB3FF the same field names the L3 bank, live
//     when its bit is set in ~MIRROR_FUSE3 & 0xF (`l3_bank_mask`). Each instance keeps its own value only through writes (all instances
//     equal), so a poke_instance() makes one instance differ.
//  3. The fuse registers (5.4) hold what the test pokes and are read-only.
//  4. Everything else is plain storage.
#pragma once
#include <stdint.h>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include "FakeIntelMemRig.hpp"

namespace drivertest {

class FakeIntelIclGt {
 public:
  explicit FakeIntelIclGt(hardware::intel_mem::Platform platform) : rig(platform) {}
  explicit FakeIntelIclGt(const hardware::intel_mem::IntelMemDevice& device) : rig(device) {}

  // A forcewake well that never acknowledges (the uncore then reports a failed access).
  void wedge(hardware::intel_mem::Domain domain) {
    hardware::intel_mem::ForcewakeRegisters r;
    if (rig.fw.registers_of(domain, &r)) rig.gt.well(r.request).mode = FakeIntelMemGt::Mode::Never;
  }

  RegisterModel& regs() { return rig.gt.regs; }

  // Assumption 1.
  void masked(uint32_t offset) {
    auto value = std::make_shared<uint32_t>(0);
    masked_.insert(offset);
    regs().define(offset)
        .on_write([this, offset, value](uint64_t v) {
          const uint32_t enable = static_cast<uint32_t>(v >> 16);
          *value = (*value & ~enable) | (static_cast<uint32_t>(v) & enable & 0xFFFFu);
          regs().poke(offset, *value);
        });
  }
  bool is_masked(uint32_t offset) const { return masked_.count(offset) != 0; }

  // Assumption 2. `l3`: the register is in the L3 bank range.
  void multicast(uint32_t offset, bool l3 = false) {
    regs().define(offset).on_read([this, offset, l3](uint64_t v) -> uint64_t {
      const uint32_t selector = static_cast<uint32_t>(regs().peek(0xFDC));
      const uint32_t instance = (selector >> 24) & 7u;
      const uint32_t live = l3 ? l3_bank_mask : subslice_mask;
      std::lock_guard<std::mutex> g(m_);
      steered_reads_[offset].push_back(instance);
      if ((live & (1u << instance)) == 0) return 0;
      auto it = instance_values_.find({offset, instance});
      return it == instance_values_.end() ? v : it->second;
    });
  }
  // One instance of a multicast register differs from the stored value (a write that did not reach it).
  void poke_instance(uint32_t offset, uint32_t instance, uint32_t value) {
    std::lock_guard<std::mutex> g(m_);
    instance_values_[{offset, instance}] = value;
  }
  std::vector<uint32_t> steered_reads(uint32_t offset) {
    std::lock_guard<std::mutex> g(m_);
    return steered_reads_[offset];
  }

  // Assumption 3.
  void fuses(uint32_t vebox_vdbox_disable, uint32_t slice_enable, uint32_t subslice_disable, uint32_t eu_disable, uint32_t mirror_fuse3) {
    struct F {
      uint32_t offset, value;
    } const items[] = {{0x9140, vebox_vdbox_disable}, {0x9138, slice_enable}, {0x913C, subslice_disable}, {0x9134, eu_disable},
                       {0x9118, mirror_fuse3}};
    for (const F& f : items) regs().define(f.offset).reset_value(f.value).read_only();
    subslice_mask = ~subslice_disable & 0xFFu;
    l3_bank_mask = ~mirror_fuse3 & 0xFu;
  }

  uint32_t subslice_mask = 0xFF;
  uint32_t l3_bank_mask = 0xF;
  IntelMemRig rig;

 private:
  std::mutex m_;
  std::set<uint32_t> masked_;
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> instance_values_;
  std::map<uint32_t, std::vector<uint32_t>> steered_reads_;
};

}  // namespace drivertest
