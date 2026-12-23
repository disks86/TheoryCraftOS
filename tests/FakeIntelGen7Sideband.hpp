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

// Host tests only: the Bay Trail IOSF sideband as the power code sees it (IIntelMemSideband: Punit, NC, CCK), as plain storage per unit
// and register, with a log of every write and a switch that makes transactions fail. Written from docs/Hardware/Intel/
// Gen7IvyBridgeHaswell.md section 6 ("IOSF sideband"), not from the driver.
//
// Assumptions: a register reads what was last written or poked (0 if never); a failing transaction changes nothing.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <utility>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"

namespace drivertest {

class FakeIntelGen7Sideband final : public hardware::intel_mem::IIntelMemSideband {
 public:
  struct Access {
    Unit unit;
    uint32_t reg;
    uint32_t value;
    bool write;
  };
  bool read(Unit unit, uint32_t reg, uint32_t* value) override {
    std::lock_guard<std::mutex> g(m_);
    if (!spend()) return false;
    auto it = scripted_.find({unit, reg});
    if (it != scripted_.end() && !it->second.empty()) {
      *value = it->second.front();
      it->second.erase(it->second.begin());
    } else {
      *value = regs_[{unit, reg}];
    }
    log_.push_back({unit, reg, *value, false});
    return true;
  }
  bool write(Unit unit, uint32_t reg, uint32_t value) override {
    std::lock_guard<std::mutex> g(m_);
    if (!spend()) return false;
    regs_[{unit, reg}] = value;
    log_.push_back({unit, reg, value, true});
    return true;
  }
  void poke(Unit unit, uint32_t reg, uint32_t value) {
    std::lock_guard<std::mutex> g(m_);
    regs_[{unit, reg}] = value;
  }
  uint32_t peek(Unit unit, uint32_t reg) {
    std::lock_guard<std::mutex> g(m_);
    return regs_[{unit, reg}];
  }
  // The next reads of a register return these values first.
  void script(Unit unit, uint32_t reg, std::vector<uint32_t> values) {
    std::lock_guard<std::mutex> g(m_);
    scripted_[{unit, reg}] = std::move(values);
  }
  std::vector<std::pair<uint32_t, uint32_t>> writes_to(Unit unit) {
    std::lock_guard<std::mutex> g(m_);
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const Access& a : log_)
      if (a.write && a.unit == unit) out.push_back({a.reg, a.value});
    return out;
  }
  size_t transactions() {
    std::lock_guard<std::mutex> g(m_);
    return log_.size();
  }
  void clear_log() {
    std::lock_guard<std::mutex> g(m_);
    log_.clear();
  }
  // After `n` more successful transactions every one fails (n = -1: never).
  void fail_after(int n) {
    std::lock_guard<std::mutex> g(m_);
    budget_ = n;
  }
  bool fail_all = false;

 private:
  bool spend() {   // (m_ held)
    if (fail_all || budget_ == 0) return false;
    if (budget_ > 0) --budget_;
    return true;
  }

  std::mutex m_;
  std::map<std::pair<Unit, uint32_t>, uint32_t> regs_;
  std::map<std::pair<Unit, uint32_t>, std::vector<uint32_t>> scripted_;
  std::vector<Access> log_;
  int budget_ = -1;
};

}  // namespace drivertest
