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

// Host tests only: the pieces the memory tests of the Intel memory-and-submission unit share.
//
//  - FakeIntelMemGtt: the GTT half of BAR 0 (or gen 3's BAR 3) as plain storage of entries, recording every write with its width, so a
//    test sees exactly which entries were written and that 64-bit entries went as one 64-bit write (9.2). Assumption: the window
//    accepts 4-byte accesses on a 4-byte format and 8-byte accesses on an 8-byte one; any other width is a violation.
//  - IntelMemRig: a GT register model (tests/FakeIntelMemGt.hpp) with every forcewake well of the platform following its request, the
//    forcewake and uncore objects of the unit on top, and a driver clock.
#pragma once
#include <stdint.h>
#include <mutex>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace drivertest {

class FakeIntelMemGtt final : public hardware::driver::IRegisterSpace {
 public:
  FakeIntelMemGtt(uint64_t entries, uint8_t entry_bytes) : entry_bytes_(entry_bytes), entries_(entries, 0) {}

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> g(m_);
    if (!check(offset, bytes)) return ~uint64_t{0};
    ++reads_;
    if (dead_) return bytes == 8 ? ~uint64_t{0} : 0xFFFFFFFFu;
    return entries_[offset / entry_bytes_];
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> g(m_);
    if (!check(offset, bytes)) return;
    ++writes_;
    if (dead_) return;
    entries_[offset / entry_bytes_] = bytes == 8 ? value : (value & 0xFFFFFFFFu);
  }
  uint64_t length() const override { return entries_.size() * entry_bytes_; }

  uint64_t entry(uint64_t index) {
    std::lock_guard<std::mutex> g(m_);
    return entries_.at(index);
  }
  void poke(uint64_t index, uint64_t value) {
    std::lock_guard<std::mutex> g(m_);
    entries_.at(index) = value;
  }
  // Suspend: the contents are lost.
  void wipe() {
    std::lock_guard<std::mutex> g(m_);
    for (uint64_t& e : entries_) e = 0;
  }
  uint64_t writes() {
    std::lock_guard<std::mutex> g(m_);
    return writes_;
  }
  uint64_t reads() {
    std::lock_guard<std::mutex> g(m_);
    return reads_;
  }
  std::vector<std::string> violations() {
    std::lock_guard<std::mutex> g(m_);
    return violations_;
  }
  void set_dead(bool dead) {
    std::lock_guard<std::mutex> g(m_);
    dead_ = dead;
  }

 private:
  bool check(uint64_t offset, uint8_t bytes) {
    if (bytes != entry_bytes_ || offset % entry_bytes_ != 0 || offset / entry_bytes_ >= entries_.size()) {
      violations_.push_back("gtt access " + std::to_string(offset) + " width " + std::to_string(bytes));
      return false;
    }
    return true;
  }
  std::mutex m_;
  uint8_t entry_bytes_;
  std::vector<uint64_t> entries_;
  uint64_t writes_ = 0, reads_ = 0;
  bool dead_ = false;
  std::vector<std::string> violations_;
};

// A GT with the unit's forcewake and uncore objects. `media_gt` builds the media GT's objects over the same register model.
struct IntelMemRig {
  explicit IntelMemRig(hardware::intel_mem::Platform platform, bool media_gt = false)
      : IntelMemRig(hardware::intel_mem::make_device(platform), media_gt) {}
  explicit IntelMemRig(const hardware::intel_mem::IntelMemDevice& d, bool media_gt = false)
      : device(d), fw(gt.regs, time, config(d, media_gt)), uncore(gt.regs, time, fw, d, media_gt) {
    using namespace hardware::intel_mem;
    for (uint32_t i = 0; i < kDomainCount; ++i) {
      ForcewakeRegisters r;
      if (fw.registers_of(static_cast<Domain>(i), &r)) gt.add_well(r.request, r.ack);
    }
  }
  static hardware::intel_mem::IntelMemForcewake::Config config(const hardware::intel_mem::IntelMemDevice& d, bool media_gt) {
    hardware::intel_mem::IntelMemForcewake::Config c;
    c.device = d;
    c.media_gt = media_gt;
    return c;
  }

  hardware::intel_mem::IntelMemDevice device;
  FakeIntelMemGt gt;
  FakeDriverTime time;
  hardware::intel_mem::IntelMemForcewake fw;
  hardware::intel_mem::IntelMemUncore uncore;
};

}  // namespace drivertest
