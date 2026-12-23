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
// KGSL's GMU virtual register bank (docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md section 5): a 4 KiB buffer in the GMU's non-cached window whose GMU
// address goes to GENERAL_11 before the core is released (section 3). The host writes the configuration indices and reads the counters the
// firmware keeps there (preemption counts). Linux has no such buffer; a GMU instance that follows KGSL creates one and passes its address to
// the firmware start (GmuStartInput::kgsl.vrb_address).
//
// Every dword is one atomic 32-bit access, cleaned to memory after a host write and invalidated before a host read, because the GMU does not see
// the CPU's caches. Not locked: the GMU instance owns it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMemory.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_gmu {

class AdrenoGmuVrb {
 public:
  static constexpr uint32_t kBytes = 4096;
  static constexpr uint32_t kDwords = kBytes / 4;
  // Dword indices (Hfi.md section 5).
  enum Index : uint32_t {
    kSupportedDwords = 0,         // written at create(): 1024
    kWarmbootScratch = 1,         // GMU address of the warm-boot scratch buffer
    kTraceBuffer = 2,             // GMU address of the trace buffer
    kHwFenceShadowEntries = 3,
    kClNoFaultToleranceTimeoutMs = 4,
    kPreemptTotal = 5,            // written by the GMU
    kPreemptLevel0 = 6, kPreemptLevel1A = 7, kPreemptLevel1B = 8,
    kLimitsTraceBuffer = 9,       // GMU address of the power-limits trace buffer
    kContextRecordKiB = 10, kContextRecordAqeKiB = 11, kContextRecordGmemKiB = 12,
    kCxDebugFault = 17,           // non-zero: fault on CX debug-controller interrupts
  };

  enum class Status : uint8_t { Ok, AlreadyCreated, MapFailed };

  // Maps the bank in the non-cached window of `buffers` (allocated) and writes index 0.
  [[nodiscard]] Status create(AdrenoGmuBuffers& buffers);
  // Gives the bank back to `buffers` (which must be the one create() used).
  void destroy(AdrenoGmuBuffers& buffers);
  bool present() const { return !memory_.empty(); }
  uint32_t gmu_address() const { return gmu_address_; }

  // False for an index past the bank or before create().
  [[nodiscard]] bool write(uint32_t index, uint32_t value);
  [[nodiscard]] Optional<uint32_t> read(uint32_t index) const;

  // The preemption counters the firmware keeps (indices 5-8).
  struct PreemptCounts {
    uint32_t total = 0, level0 = 0, level1a = 0, level1b = 0;
  };
  [[nodiscard]] Optional<PreemptCounts> preempt_counts() const;

 private:
  ByteView memory_;
  uint32_t gmu_address_ = 0;
};

}  // namespace hardware::adreno_gmu
