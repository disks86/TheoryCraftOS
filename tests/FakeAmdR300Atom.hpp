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

// A recording AtomBIOS command-table runner for the R300 unit's tests: the tables it "has" with their revisions, every call with its
// parameter bytes, and a scripted result per table. It runs nothing: the table contents belong to the BIOS, and these tests check only
// what the driver passes (R300.PowerAgp.md 4.2, 6; R300.md 7.1 step 6).
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"

namespace drivertest {

class FakeAmdR300Atom final : public hardware::amd_radeon::IAmdRadeonAtomRunner {
 public:
  struct Call {
    uint32_t index;
    std::vector<uint8_t> args;
  };

  void add_table(uint32_t index, uint8_t frev, uint8_t crev, hardware::amd_radeon::AtomCall result = hardware::amd_radeon::AtomCall::Ok) {
    std::lock_guard<std::mutex> g(lock_);
    tables_[index] = Table{frev, crev, result};
  }

  bool table_revision(uint32_t index, uint8_t* frev, uint8_t* crev) override {
    std::lock_guard<std::mutex> g(lock_);
    auto it = tables_.find(index);
    if (it == tables_.end()) return false;
    *frev = it->second.frev;
    *crev = it->second.crev;
    return true;
  }

  hardware::amd_radeon::AtomCall run(uint32_t index, hardware::amd_radeon::AtomArgs& args, uint32_t, ::ByteView) override {
    std::lock_guard<std::mutex> g(lock_);
    Call call{index, {}};
    for (uint32_t i = 0; i < args.size(); ++i) call.args.push_back(static_cast<uint8_t>(args.get8(i)));
    calls_.push_back(call);
    auto it = tables_.find(index);
    if (it == tables_.end()) return hardware::amd_radeon::AtomCall::NoTable;
    if (args.bad()) return hardware::amd_radeon::AtomCall::BadArgument;
    return it->second.result;
  }
  using hardware::amd_radeon::IAmdRadeonAtomRunner::run;

  std::vector<Call> calls() const { std::lock_guard<std::mutex> g(lock_); return calls_; }
  void clear() { std::lock_guard<std::mutex> g(lock_); calls_.clear(); }

 private:
  struct Table {
    uint8_t frev, crev;
    hardware::amd_radeon::AtomCall result;
  };
  mutable std::mutex lock_;
  std::map<uint32_t, Table> tables_;
  std::vector<Call> calls_;
};

}  // namespace drivertest
