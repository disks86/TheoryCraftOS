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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardGpuInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

namespace hardware::mali_midgard {

bool MaliMidgardGpuInterrupt::top_half() {
  if (!powered()) return false;
  if (registers_.read32(reg::kGpuIrqStatus) == 0) return false;
  registers_.write32(reg::kGpuIrqMask, 0);
  return true;
}

uint32_t MaliMidgardGpuInterrupt::bottom_half(MaliMidgardPerfCounters* counters) {
  if (!powered()) return 0;
  // Step 1: GPU_FAULT_STATUS first, then the pending bits. RAWSTAT is read (not STATUS): the top half masked the line.
  const uint32_t fault_status = registers_.read32(reg::kGpuFaultStatus);
  uint32_t status = registers_.read32(reg::kGpuIrqRawstat) & MaliMidgardControl::kGpuIrqMaskRunning;
  if (status == 0) {
    if (!faults_masked()) registers_.write32(reg::kGpuIrqMask, MaliMidgardControl::kGpuIrqMaskRunning);
    return 0;
  }
  // Step 2: a fault is reported and the GPU interrupts stay masked until the next reset.
  if ((status & kFaultBits) != 0) {
    GpuFault fault;
    fault.fault_status = fault_status;
    fault.address = registers_.read64_split(reg::kGpuFaultAddressLo);
    fault.multiple = (status & reg::kGpuIrqMultipleGpuFaults) != 0;
    {
      kernel::ScopedMutex guard(fault_lock_);
      last_fault_ = fault;
      __atomic_add_fetch(&fault_count_, 1u, __ATOMIC_ACQ_REL);
    }
    __atomic_store_n(&faults_masked_, true, __ATOMIC_RELEASE);
  }
  // Steps 3 and 4: the counter bits belong to whoever holds the cache lock (it polls RAWSTAT for them); with nobody holding it they are
  // handed to the counters (an idle session ignores them) and cleared.
  if ((status & kCounterBits) != 0) {
    if (cache_lock_.try_lock()) {
      if (counters) (void)counters->handle_gpu_interrupt(status & kCounterBits);
      cache_lock_.unlock();
    } else {
      status &= ~kCounterBits;
    }
  }
  // Step 5.
  if (status != 0) registers_.write32(reg::kGpuIrqClear, status);
  registers_.write32(reg::kGpuIrqMask, faults_masked() ? 0u : MaliMidgardControl::kGpuIrqMaskRunning);
  return status;
}

bool MaliMidgardGpuInterrupt::clean_invalidate_caches() {
  kernel::ScopedMutex guard(cache_lock_);
  registers_.write32(reg::kGpuIrqClear, reg::kGpuIrqCleanCachesCompleted);
  registers_.write32(reg::kGpuCommand, reg::kGpuCommandCleanInvCaches);
  const bool done = registers_.poll32(reg::kGpuIrqRawstat, reg::kGpuIrqCleanCachesCompleted, reg::kGpuIrqCleanCachesCompleted, time_, kCleanLimitUs,
                                      kCleanStepUs);
  registers_.write32(reg::kGpuIrqClear, reg::kGpuIrqCleanCachesCompleted);
  if (!done) [[unlikely]] return false;
  __atomic_add_fetch(&cleans_, 1u, __ATOMIC_ACQ_REL);
  return true;
}

PerfStatus MaliMidgardGpuInterrupt::sample_counters(MaliMidgardPerfCounters& counters, uint64_t dump_gpu_va, MaliMidgardPerfCounters::Pump pump,
                                                    void* pump_context) {
  kernel::ScopedMutex guard(cache_lock_);
  return counters.sample(dump_gpu_va, pump, pump_context);
}

bool MaliMidgardGpuInterrupt::last_fault(GpuFault* out) {
  if (!out) [[unlikely]] return false;
  kernel::ScopedMutex guard(fault_lock_);
  if (fault_count_ == 0) return false;
  *out = last_fault_;
  return true;
}

}  // namespace hardware::mali_midgard
