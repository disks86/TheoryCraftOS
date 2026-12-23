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

// Host tests only: a Gen8 GT's register BAR (docs/Hardware/Intel/Gen8Broadwell.md 5 and 6) for the Gen8 unit's tests, written from the
// document, with the memory-and-submission unit's forcewake and uncore objects on top.
//
// Model assumptions (each a reading of the document, not a measurement):
//  1. A forcewake request register is masked (bits 31:16 enable 15:0); its acknowledge mirrors the request's bit 0 at once, unless the
//     test sets `wells_answer` false (the acknowledge then stays 0: a well that never wakes).
//  2. GT_THREAD_STATUS (0x13805c) reads 0 (no thread busy) and GTFIFOCTL (0x120008) shows 64 free entries in bits 6:0.
//  3. Every other register is plain storage that reads 0 until written or poked; set_dead(true) makes every read all-ones.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace drivertest {

class FakeIntelGen8Gt {
 public:
  explicit FakeIntelGen8Gt(EventLog* log = nullptr) : regs("bar0", 0x200000, log) {
    regs.define(0x13805c).reset_value(0);
    regs.define(0x120008).on_read([](uint64_t v) -> uint64_t { return (v & ~uint64_t{0x7F}) | 64; });
  }

  void add_well(uint32_t request, uint32_t ack) {
    regs.define(request).on_write([this, request, ack](uint64_t v) {
      const uint32_t mask = static_cast<uint32_t>(v) >> 16;
      uint32_t now = 0;
      {
        std::lock_guard<std::mutex> g(m_);
        uint32_t& r = requested_[request];
        r = (r & ~mask) | (static_cast<uint32_t>(v) & mask & 0xFFFFu);
        if (mask == 0 && v == 0) r = 0;
        now = r;
      }
      regs.poke(ack, wells_answer ? (now & 1u) : 0u);
    });
    std::lock_guard<std::mutex> g(m_);
    requested_[request] = 0;
    acks_.push_back(ack);
  }

  RegisterModel regs;
  bool wells_answer = true;

 private:
  std::mutex m_;
  std::map<uint32_t, uint32_t> requested_;
  std::vector<uint32_t> acks_;
};

// The register model with the forcewake and uncore objects of the memory-and-submission unit for one Gen8 device.
struct IntelGen8Rig {
  explicit IntelGen8Rig(uint16_t device_id, uint8_t revision = 0, bool edram = false)
      : info(*hardware::intel_gen8::gen8_find_device(device_id)),
        device(hardware::intel_gen8::gen8_mem_device(info, revision, edram)),
        fw(gt.regs, time, config(device)),
        uncore(gt.regs, time, fw, device) {
    using namespace hardware::intel_mem;
    for (uint32_t i = 0; i < kDomainCount; ++i) {
      ForcewakeRegisters r;
      if (fw.registers_of(static_cast<Domain>(i), &r)) gt.add_well(r.request, r.ack);
    }
  }
  static hardware::intel_mem::IntelMemForcewake::Config config(const hardware::intel_mem::IntelMemDevice& d) {
    hardware::intel_mem::IntelMemForcewake::Config c;
    c.device = d;
    return c;
  }

  const hardware::intel_gen8::Gen8DeviceInfo& info;
  hardware::intel_mem::IntelMemDevice device;
  FakeIntelGen8Gt gt;
  FakeDriverTime time;
  hardware::intel_mem::IntelMemForcewake fw;
  hardware::intel_mem::IntelMemUncore uncore;
};

}  // namespace drivertest
