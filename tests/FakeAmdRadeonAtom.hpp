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

// A made-up video BIOS for the Radeon ATOM display tests: it knows which command tables exist and their revisions, records every run
// with the parameter bytes it was given (into the test's EventLog too, as "atom <index> <hex bytes>", so table runs and register
// accesses share one order), lets a test answer a run (write the outputs, the scratch), and fails the n-th run on request.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"

namespace drivertest {

struct FakeAmdRadeonAtom final : hardware::amd_radeon::IAmdRadeonAtomRunner {
  using AtomArgs = hardware::amd_radeon::AtomArgs;
  using AtomCall = hardware::amd_radeon::AtomCall;
  struct Run {
    uint32_t index;
    std::vector<uint8_t> args;   // the structure's bytes as given
  };

  std::map<uint32_t, std::pair<uint8_t, uint8_t>> tables;   // index -> (frev, crev); a missing index is a missing table
  std::vector<Run> runs;
  std::vector<uint8_t> scratch = std::vector<uint8_t>(1024, 0);
  std::function<void(uint32_t index, AtomArgs& args, std::vector<uint8_t>& scratch)> answer;
  int fail_run = -1;                     // the run (0-based) that fails
  AtomCall fail_with = AtomCall::Failed;
  EventLog* log = nullptr;

  void table(uint32_t index, uint8_t frev, uint8_t crev) { tables[index] = {frev, crev}; }

  bool table_revision(uint32_t index, uint8_t* frev, uint8_t* crev) override {
    std::lock_guard<std::mutex> guard(mutex_);
    auto it = tables.find(index);
    if (it == tables.end()) return false;
    if (frev) *frev = it->second.first;
    if (crev) *crev = it->second.second;
    return true;
  }

  AtomCall run(uint32_t index, AtomArgs& args, uint32_t scratch_offset, ByteView out) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (args.bad()) return AtomCall::BadArgument;
    if (tables.find(index) == tables.end()) return AtomCall::NoTable;
    const ConstByteView bytes = args.view();
    Run r{index, std::vector<uint8_t>(bytes.data(), bytes.data() + bytes.size())};
    runs.push_back(r);
    if (log) log->add("atom " + std::to_string(index) + " " + text(r.args));
    if (fail_run >= 0 && static_cast<int>(runs.size()) - 1 == fail_run) return fail_with;
    if (answer) answer(index, args, scratch);
    if (scratch_offset > scratch.size() || out.size() > scratch.size() - scratch_offset) return AtomCall::BadArgument;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = scratch[scratch_offset + i];
    return AtomCall::Ok;
  }
  using IAmdRadeonAtomRunner::run;

  static std::string text(const std::vector<uint8_t>& bytes) {
    std::string s;
    char b[4];
    for (uint8_t v : bytes) {
      snprintf(b, sizeof b, "%02x", v);
      s += b;
    }
    return s;
  }
  // The runs of one table.
  std::vector<Run> of(uint32_t index) const {
    std::vector<Run> v;
    for (const Run& r : runs)
      if (r.index == index) v.push_back(r);
    return v;
  }
  static uint32_t u8(const Run& r, uint32_t at) { return at < r.args.size() ? r.args[at] : 0xdead; }
  static uint32_t u16(const Run& r, uint32_t at) { return at + 1 < r.args.size() ? r.args[at] | (r.args[at + 1] << 8) : 0xdead; }
  static uint32_t u32(const Run& r, uint32_t at) {
    return at + 3 < r.args.size() ? r.args[at] | (r.args[at + 1] << 8) | (r.args[at + 2] << 16) | (uint32_t{r.args[at + 3]} << 24) : 0xdead;
  }

 private:
  std::mutex mutex_;
};

}  // namespace drivertest
