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

// The hang check and recovery of docs/Hardware/Qualcomm/AdrenoA6xx.md 10.3 and 15.6, over AdrenoCommandStream's AdrenoCsHangCheck and recover().
//
// Kept in a translation unit of its own: AdrenoCsFault.hpp and AdrenoCsInit.hpp (which AdrenoCsCp.hpp includes) both define adreno_cs::CpPipe, so no
// file can include both (integration request R3 of the status file). This header names neither.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_cs {
class AdrenoCsHangCheck;
}

namespace hardware::adreno_a6xx {

// 10.3: every 250 ms with the IB1/IB2 base and remaining size as the progress snapshot, at most 3 extra periods. No A6xx entry sets the IFPC
// feature bit (section 4, bit 7), so the snapshot is always trusted.
class AdrenoA6xxHangMonitor {
 public:
  enum class Verdict : uint8_t { Idle, Progress, Extended, Hung };
  // False: out of memory.
  [[nodiscard]] bool init(allocators::IAllocator& allocator);
  bool ready() const { return check_.get() != nullptr; }
  uint32_t period_ms() const;
  // One check: `completed` is memptrs.fence, `issued` the last sequence number submitted; the IB registers are read from `registers`.
  Verdict check(driver::IRegisterSpace& registers, uint32_t completed, uint32_t issued);
  void reset();
  void release() { check_ = UniquePointer<adreno_cs::AdrenoCsHangCheck>(); }

 private:
  UniquePointer<adreno_cs::AdrenoCsHangCheck> check_;
};

// What recovery needs from the device (the steps of AdrenoCs 15.3 that belong to the GPU driver).
class IAdrenoA6xxRecoveryHost {
 public:
  virtual void count_fault(bool found, uint64_t cookie) = 0;
  // 15.6 step 1 (SQE halt while GX is on; the state capture).
  virtual void capture() = 0;
  // 15.6 steps 2-5: bus halt and software reset, power off and on, section 7.
  [[nodiscard]] virtual bool reinitialize() = 0;
  virtual void retired(uint64_t cookie, uint32_t seqno) = 0;
  virtual void resubmit(uint64_t cookie, uint32_t seqno) = 0;

 protected:
  ~IAdrenoA6xxRecoveryHost() = default;
};

struct AdrenoA6xxRecoveryResult {
  bool reinitialized = false;
  bool blamed_found = false;
  uint64_t blamed_cookie = 0;
  uint32_t retired = 0, resubmitted = 0;
};
// Recovery of ring 0: blame the job at fence + 1, capture, count it completed, reinitialise, retire, resubmit the rest in order.
[[nodiscard]] AdrenoA6xxRecoveryResult run_recovery(adreno_cs::AdrenoCsRingSchedule& schedule, adreno_cs::Memptrs& memptrs, IAdrenoA6xxRecoveryHost& host);

}  // namespace hardware::adreno_a6xx
