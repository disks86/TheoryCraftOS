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

// Holds every forcewake well of a GT for a register sequence (engine bring-up, submission, reset) and lets them go at the end
// (docs/Hardware/Intel/MemoryAndSubmission.md 6.2). The accesses inside still go through IntelMemUncore, whose own references nest.
#pragma once
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {

class IntelMemWellHold {
 public:
  explicit IntelMemWellHold(IntelMemForcewake& fw) : fw_(fw), mask_(fw.domains()) {
    status_ = mask_ ? fw_.get(mask_) : ForcewakeStatus::Ok;
  }
  ~IntelMemWellHold() {
    if (status_ == ForcewakeStatus::Ok && mask_) fw_.put(mask_);
  }
  IntelMemWellHold(const IntelMemWellHold&) = delete;
  IntelMemWellHold& operator=(const IntelMemWellHold&) = delete;

  // Ok, or why the wells could not be woken (nothing is held then).
  MemStatus status() const {
    if (status_ == ForcewakeStatus::Ok) return MemStatus::Ok;
    return status_ == ForcewakeStatus::Dead ? MemStatus::Dead : MemStatus::NoWake;
  }

 private:
  IntelMemForcewake& fw_;
  DomainMask mask_;
  ForcewakeStatus status_;
};

}  // namespace hardware::intel_mem
