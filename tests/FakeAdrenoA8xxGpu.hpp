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

// A model of the A8xx GPU register block (kgsl_3d0_reg_memory) as the host sees it through the pipe and slice aperture, written from
// docs/Hardware/Qualcomm/AdrenoA8xx.md section 6 ("Pipe and slice aperture") and section 5 ("Field layouts used by the kernel").
//
// Assumptions of this model (each a reading of the document, not a hardware fact):
//   A1  Every register has one copy per pipe (pipe ids 0-7); pipe 0 (NONE) is the global copy. A register that is really global is therefore
//       caught when the driver writes it through a pipe: the value lands in that pipe's copy and the test that looks at the global copy fails.
//   A2  SLICEID selects a slice's copy only while USESLICEID (bit 23) is set; with USESLICEID 0 the slice field is ignored (the document's open
//       question "SLICEID with USESLICEID = 0"; switch `slice_without_use` makes the model honour SLICEID anyway, to show the driver does not depend on it).
//   A3  CP_APERTURE_CNTL_HOST (0x81c) itself is global and reads back what was written; it resets to 0 with power_cycle().
//   A4  Only 32-bit, aligned accesses exist; anything else is a violation.
//   A5  Reads of a register never written return 0, unless a reset value or a read hook says otherwise.
//   A6  Registers listed in `unbanked` have one copy whatever the aperture says (the RBBM interrupt registers the fast interrupt routine reaches
//       without the aperture lock). The list is empty by default, so A1 holds unless a test names them.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeAdrenoA8xxGpu final : public hardware::driver::IRegisterSpace {
 public:
  static constexpr uint32_t kApertureHost = 0x0081c;

  struct Access {
    bool write;
    uint32_t reg;        // dword offset
    uint32_t value;
    uint32_t aperture;   // CP_APERTURE_CNTL_HOST when the access happened
  };

  explicit FakeAdrenoA8xxGpu(uint64_t bytes = 0x6d000) : bytes_(bytes) {}

  bool slice_without_use = false;   // A2 switch
  std::set<uint32_t> unbanked;      // A6 (set before the driver runs)
  // Called on a read with (reg, pipe, slice, value); returns the value the read sees.
  std::function<uint32_t(uint32_t, uint32_t, uint32_t, uint32_t)> on_read;
  // Called after a write with (reg, pipe, slice, value).
  std::function<void(uint32_t, uint32_t, uint32_t, uint32_t)> on_write;

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::function<uint32_t(uint32_t, uint32_t, uint32_t, uint32_t)> hook;
    uint32_t reg, pipe, slice, value;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (!check(offset, bytes, "read")) return ~uint64_t{0} & 0xffffffffu;
      reg = static_cast<uint32_t>(offset / 4);
      bank(reg, &pipe, &slice);
      value = get(reg, pipe, slice);
      hook = on_read;
    }
    if (hook) value = hook(reg, pipe, slice, value);
    std::lock_guard<std::mutex> guard(mutex_);
    accesses_.push_back({false, reg, value, aperture_});
    return value;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t raw) override {
    std::function<void(uint32_t, uint32_t, uint32_t, uint32_t)> hook;
    uint32_t reg, pipe, slice;
    const uint32_t value = static_cast<uint32_t>(raw);
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (!check(offset, bytes, "write")) return;
      reg = static_cast<uint32_t>(offset / 4);
      accesses_.push_back({true, reg, value, aperture_});
      if (reg == kApertureHost) {
        aperture_ = value;
        return;
      }
      bank(reg, &pipe, &slice);
      values_[std::make_tuple(reg, pipe, slice)] = value;
      hook = on_write;
    }
    if (hook) hook(reg, pipe, slice, value);
  }
  uint64_t length() const override { return bytes_; }

  // --- The test's side.
  // The copy of `reg` in `pipe` (and `slice` when the access used USESLICEID).
  uint32_t peek(uint32_t reg, uint32_t pipe = 0, uint32_t slice = 0) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return get(reg, pipe, slice);
  }
  bool written(uint32_t reg, uint32_t pipe = 0, uint32_t slice = 0) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return values_.count(std::make_tuple(reg, pipe, slice)) != 0;
  }
  void poke(uint32_t reg, uint32_t value, uint32_t pipe = 0, uint32_t slice = 0) {
    std::lock_guard<std::mutex> guard(mutex_);
    values_[std::make_tuple(reg, pipe, slice)] = value;
  }
  uint32_t aperture() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return aperture_;
  }
  // GX lost power: every register and the aperture are back at reset (0).
  void power_cycle() {
    std::lock_guard<std::mutex> guard(mutex_);
    values_.clear();
    aperture_ = 0;
  }
  std::vector<Access> accesses() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return accesses_;
  }
  // The writes other than to the aperture register, in order.
  std::vector<Access> register_writes() const {
    std::vector<Access> out;
    for (const Access& a : accesses())
      if (a.write && a.reg != kApertureHost) out.push_back(a);
    return out;
  }
  std::vector<uint32_t> aperture_writes() const {
    std::vector<uint32_t> out;
    for (const Access& a : accesses())
      if (a.write && a.reg == kApertureHost) out.push_back(a.value);
    return out;
  }
  // The writes of one register as (value, pipe) pairs, in order.
  std::vector<std::pair<uint32_t, uint32_t>> writes_to(uint32_t reg) const {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const Access& a : accesses())
      if (a.write && a.reg == reg) out.push_back({a.value, (a.aperture >> 12) & 0xf});
    return out;
  }
  void clear_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    accesses_.clear();
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }

 private:
  bool check(uint64_t offset, uint8_t bytes, const char* kind) {
    if (bytes != 4 || (offset & 3) != 0 || offset > bytes_ || bytes_ - offset < 4) {
      violations_.push_back(std::string(kind) + " at " + std::to_string(offset) + " width " + std::to_string(bytes));
      return false;
    }
    return true;
  }
  void bank(uint32_t reg, uint32_t* pipe, uint32_t* slice) const {
    if (unbanked.count(reg) != 0) {
      *pipe = 0;
      *slice = 0;
      return;
    }
    *pipe = (aperture_ >> 12) & 0xf;
    const bool use = (aperture_ >> 23) & 1;
    *slice = (use || slice_without_use) ? ((aperture_ >> 16) & 0x7) : 0;
  }
  uint32_t get(uint32_t reg, uint32_t pipe, uint32_t slice) const {
    const auto found = values_.find(std::make_tuple(reg, pipe, slice));
    return found == values_.end() ? 0 : found->second;
  }

  uint64_t bytes_;
  mutable std::mutex mutex_;
  std::map<std::tuple<uint32_t, uint32_t, uint32_t>, uint32_t> values_;
  uint32_t aperture_ = 0;
  std::vector<Access> accesses_;
  std::vector<std::string> violations_;
};

}  // namespace drivertest
