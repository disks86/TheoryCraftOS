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

// Software hang detection and the register part of recovery on an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 15 "Hang detection and recovery"):
//
//   AdrenoA5xxHangCheck   the 500 ms check while work is outstanding: the current ring's fence against its last submitted seqno; when the fence has not
//                         moved, progress is read from CP_IB1_BASE, CP_IB1_BUFSZ, CP_IB2_BASE, CP_IB2_BUFSZ and RBBM_PERFCTR_SP_0 (ALU cycles), and a
//                         change gives the job one more period, at most 3 in a row; otherwise the GPU is hung
//   read_scratch()        CP_SCRATCH_REG[0..7], logged at recovery (the fence is in 2, Mesa's markers in 6 and 7)
//   soft_reset()          RBBM_SW_RESET_CMD = 1, read back to post the write, = 0
//
// The rest of recovery (blame, power cycle, full init, resubmission) is the device's, with AdrenoA5xxScheduler's recovery steps. Not synchronized.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRings.hpp"

namespace hardware::adreno_a5xx {

inline constexpr uint64_t kHangCheckPeriodUs = 500'000;
inline constexpr uint32_t kHangProgressPeriods = 3;
inline constexpr uint32_t kScratchRegisters = 8;

// The registers that show the CP still working on a job.
struct ProgressSnapshot {
  uint64_t ib1_base = 0, ib2_base = 0;
  uint32_t ib1_size = 0, ib2_size = 0;
  uint64_t sp_alu_cycles = 0;
  bool operator==(const ProgressSnapshot& o) const {
    return ib1_base == o.ib1_base && ib2_base == o.ib2_base && ib1_size == o.ib1_size && ib2_size == o.ib2_size && sp_alu_cycles == o.sp_alu_cycles;
  }
};
ProgressSnapshot read_progress(driver::IRegisterSpace& gpu);

enum class HangVerdict : uint8_t {
  NotDue,     // less than 500 ms since the last check
  Idle,       // nothing outstanding on the current ring
  Progress,   // the fence moved
  Working,    // the fence stood still but the CP registers moved: one more period
  Hung,       // recover
};
const char* hang_verdict_name(HangVerdict verdict);

class AdrenoA5xxHangCheck {
 public:
  // Starts counting from `now_us` (after an init, or when work is submitted to an idle GPU) with the current ring's fence as it is now. The progress
  // snapshot starts empty, so the first check that finds the fence unmoved compares against zeros.
  void restart(uint64_t now_us, uint32_t ring, uint32_t fence);
  // The check of section 15 when it is due. `fence` is the current ring's memptrs fence, `last_submitted` its last seqno.
  [[nodiscard]] HangVerdict check(driver::IRegisterSpace& gpu, uint64_t now_us, uint32_t ring, uint32_t fence, uint32_t last_submitted);
  uint32_t extra_periods() const { return extra_; }

 private:
  uint64_t last_check_us_ = 0;
  uint32_t ring_ = 0;
  uint32_t fence_ = 0;
  uint32_t extra_ = 0;
  ProgressSnapshot snapshot_;
};

// CP_SCRATCH_REG[0..7].
void read_scratch(driver::IRegisterSpace& gpu, uint32_t (&out)[kScratchRegisters]);
// RBBM_SW_RESET_CMD: 1, read back (posts the write), 0. Resets the whole GPU core; the full hardware init must follow.
void soft_reset(driver::IRegisterSpace& gpu);

}  // namespace hardware::adreno_a5xx
