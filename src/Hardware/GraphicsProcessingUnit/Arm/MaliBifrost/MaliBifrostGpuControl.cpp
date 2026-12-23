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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostGpuControl.hpp"

namespace hardware::mali_bifrost {

using namespace gpu_control;

const char* reset_result_name(ResetResult result) {
  switch (result) {
    case ResetResult::Soft: return "soft reset";
    case ResetResult::Hard: return "hard reset (the soft reset did not complete)";
    case ResetResult::Failed: return "reset did not complete";
    case ResetResult::ProtectedModeStuck: return "protected mode still active after reset";
  }
  return "unknown";
}

bool MaliBifrostGpuControl::reset_with(uint32_t command, uint64_t interval_us, uint64_t timeout_us) {
  registers_.write32(reg::kGpuCmd, command);
  return registers_.poll32(reg::kGpuIntRawstat, reg::kGpuIrqResetCompleted, reg::kGpuIrqResetCompleted, time_, timeout_us, interval_us);
}

ResetResult MaliBifrostGpuControl::reset(uint32_t issues) {
  // TMIX_8463 (G71): wait for L2 to leave any power transition first. kbase bounds the busy wait and resets whatever it found, so a timeout here is not
  // an error of its own.
  if (has(issues, Issue::Tmix8463))
    (void)registers_.poll32(reg::kL2PwrtransLo, 0xFFFFFFFFu, 0, time_, kL2TransitionTimeoutUs, kL2TransitionIntervalUs);
  registers_.write32(reg::kGpuIntMask, 0);
  registers_.write32(reg::kGpuIntClear, reg::kGpuIrqResetCompleted);
  ResetResult result = ResetResult::Soft;
  if (!reset_with(reg::kGpuCmdSoftReset, kSoftResetIntervalUs, kSoftResetTimeoutUs)) [[unlikely]] {
    if (!reset_with(reg::kGpuCmdHardReset, kHardResetIntervalUs, kHardResetTimeoutUs)) [[unlikely]] return ResetResult::Failed;
    result = ResetResult::Hard;
  }
  registers_.write32(reg::kGpuIntClear, kIrqAll);
  // kbase: the reset is the only way out of protected mode, and must have left it.
  if (registers_.read32(reg::kGpuStatus) & reg::kGpuStatusProtectedModeActive) [[unlikely]] return ResetResult::ProtectedModeStuck;
  registers_.write32(reg::kGpuIntMask, kIrqEnabled);
  return result;
}

PowerResult MaliBifrostGpuControl::power_on(uint32_t l2, uint32_t shaders, uint32_t tiler) {
  PowerResult result;
  registers_.write32(reg::kL2PwronLo, l2);
  result.l2_ready = registers_.poll32(reg::kL2ReadyLo, 0xFFFFFFFFu, l2, time_, kL2OnTimeoutUs, kL2OnIntervalUs, &result.l2_seen);
  registers_.write32(reg::kShaderPwronLo, shaders);
  result.shaders_ready = registers_.poll32(reg::kShaderReadyLo, 0xFFFFFFFFu, shaders, time_, kShaderOnTimeoutUs, kShaderOnIntervalUs, &result.shaders_seen);
  registers_.write32(reg::kTilerPwronLo, tiler);
  result.tiler_ready = registers_.poll32(reg::kTilerReadyLo, 0xFFFFFFFFu, tiler, time_, kTilerOnTimeoutUs, kTilerOnIntervalUs, &result.tiler_seen);
  return result;
}

PowerOffResult MaliBifrostGpuControl::power_off(uint32_t l2, uint32_t shaders, uint32_t tiler, uint32_t issues) {
  PowerOffResult result;
  // TTRX_921: cache-line evictions can be lost when shader cores power off; clean and invalidate L2 first.
  if (has(issues, Issue::Ttrx921) && shaders != 0) result.clean_done = clean_caches(true);
  registers_.write32(reg::kShaderPwroffLo, shaders);
  result.shaders_off = registers_.poll32(reg::kShaderPwrtransLo, 0xFFFFFFFFu, 0, time_, kShaderOffTimeoutUs, kShaderOffIntervalUs);
  registers_.write32(reg::kTilerPwroffLo, tiler);
  result.tiler_off = registers_.poll32(reg::kTilerPwrtransLo, 0xFFFFFFFFu, 0, time_, kTilerOffTimeoutUs, kTilerOffIntervalUs);
  registers_.write32(reg::kL2PwroffLo, l2);
  result.l2_off = registers_.poll32(reg::kL2PwrtransLo, 0xFFFFFFFFu, 0, time_, kL2OffTimeoutUs, kL2OffIntervalUs);
  return result;
}

bool MaliBifrostGpuControl::wait_for_completion_bit(uint32_t bit, uint32_t* counter, uint32_t before, uint64_t timeout_us) {
  return wait_for(timeout_us, kCleanIntervalUs, [&] {
    if (__atomic_load_n(counter, __ATOMIC_ACQUIRE) != before) return true;
    // The routine will not see the bit when a fault masked every GPU interrupt (section 14) or while the routine is quiet (before the device is up, or
    // during power-down): the waiter then takes it from RAWSTAT itself.
    const bool routine_blind = __atomic_load_n(&quiet_, __ATOMIC_ACQUIRE) || (registers_.read32(reg::kGpuIntMask) & bit) == 0;
    if (routine_blind && (registers_.read32(reg::kGpuIntRawstat) & bit) != 0) {
      registers_.write32(reg::kGpuIntClear, bit);
      return true;
    }
    return false;
  });
}

bool MaliBifrostGpuControl::clean_caches(bool invalidate) {
  const uint32_t before = __atomic_load_n(&clean_done_, __ATOMIC_ACQUIRE);
  registers_.write32(reg::kGpuIntClear, reg::kGpuIrqCleanCachesCompleted);
  registers_.write32(reg::kGpuCmd, invalidate ? reg::kGpuCmdCleanInvCaches : reg::kGpuCmdCleanCaches);
  return wait_for_completion_bit(reg::kGpuIrqCleanCachesCompleted, &clean_done_, before, kCleanTimeoutUs);
}

void MaliBifrostGpuControl::cycle_counter_get() {
  if (__atomic_fetch_add(&cycle_users_, 1u, __ATOMIC_ACQ_REL) == 0) registers_.write32(reg::kGpuCmd, reg::kGpuCmdCycleCountStart);
}

void MaliBifrostGpuControl::cycle_counter_put() {
  uint32_t users = __atomic_load_n(&cycle_users_, __ATOMIC_ACQUIRE);
  if (users == 0) [[unlikely]] return;   // (an unbalanced put: nothing runs that it could stop)
  if (__atomic_sub_fetch(&cycle_users_, 1u, __ATOMIC_ACQ_REL) == 0) registers_.write32(reg::kGpuCmd, reg::kGpuCmdCycleCountStop);
}

void MaliBifrostGpuControl::cycle_counter_drop() {
  uint32_t users = __atomic_load_n(&cycle_users_, __ATOMIC_ACQUIRE);
  if (users == 0) [[unlikely]] return;
  (void)__atomic_sub_fetch(&cycle_users_, 1u, __ATOMIC_ACQ_REL);
}

void MaliBifrostGpuControl::cycle_counter_restart() {
  if (__atomic_load_n(&cycle_users_, __ATOMIC_ACQUIRE) != 0) registers_.write32(reg::kGpuCmd, reg::kGpuCmdCycleCountStart);
}

uint64_t MaliBifrostGpuControl::read_live(uint32_t low) {
  // HI, LO, HI; a carry between the two HI reads means LO wrapped meanwhile: read again (three tries, then the last reading stands).
  uint32_t high = registers_.read32(low + 4);
  uint32_t value = 0;
  for (uint32_t attempt = 0; attempt < 3; ++attempt) {
    value = registers_.read32(low);
    const uint32_t again = registers_.read32(low + 4);
    if (again == high) break;
    high = again;
  }
  return uint64_t{high} << 32 | value;
}

uint64_t MaliBifrostGpuControl::cycle_count() { return read_live(reg::kCycleCountLo); }
uint64_t MaliBifrostGpuControl::timestamp() { return read_live(reg::kTimestampLo); }
bool MaliBifrostGpuControl::protected_mode_active() { return (registers_.read32(reg::kGpuStatus) & reg::kGpuStatusProtectedModeActive) != 0; }

bool MaliBifrostGpuControl::handle_interrupt() {
  if (__atomic_load_n(&quiet_, __ATOMIC_ACQUIRE)) return false;
  const uint32_t status = registers_.read32(reg::kGpuIntStat);
  // A powered-off or vanished GPU reads all-ones: not a cause this routine can act on (the line is shared).
  if (status == 0 || status == 0xFFFFFFFFu) return false;
  if (status & (reg::kGpuIrqFault | reg::kGpuIrqMultipleFault)) {
    const uint32_t fault = registers_.read32(reg::kGpuFaultStatus);
    const uint64_t address = registers_.read64_split(reg::kGpuFaultAddressLo);
    uint32_t sequence = __atomic_load_n(&fault_sequence_, __ATOMIC_ACQUIRE);
    if ((sequence & 1) == 0 && __atomic_compare_exchange_n(&fault_sequence_, &sequence, sequence + 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      __atomic_store_n(&fault_status_, fault, __ATOMIC_RELAXED);
      __atomic_store_n(&fault_address_, address, __ATOMIC_RELAXED);
      __atomic_store_n(&fault_multiple_, (status & reg::kGpuIrqMultipleFault) != 0, __ATOMIC_RELAXED);
      __atomic_store_n(&fault_sequence_, sequence + 2, __ATOMIC_RELEASE);
    }
    __atomic_fetch_add(&fault_count_, 1u, __ATOMIC_ACQ_REL);
    // Mask everything, or a fault that stays asserted becomes an interrupt storm.
    registers_.write32(reg::kGpuIntMask, 0);
  }
  if (status & reg::kGpuIrqCleanCachesCompleted) __atomic_fetch_add(&clean_done_, 1u, __ATOMIC_ACQ_REL);
  if (status & reg::kGpuIrqPerfcntSampleCompleted) __atomic_fetch_add(&sample_done_, 1u, __ATOMIC_ACQ_REL);
  registers_.write32(reg::kGpuIntClear, status);
  return true;
}

GpuFault MaliBifrostGpuControl::last_fault() const {
  GpuFault fault;
  for (;;) {
    const uint32_t before = __atomic_load_n(&fault_sequence_, __ATOMIC_ACQUIRE);
    if (before & 1) continue;   // a record is being written (a few stores): look again
    // Acquire loads (not relaxed loads and a fence, which TSan cannot model): the second sequence read cannot move above them.
    fault.status = __atomic_load_n(&fault_status_, __ATOMIC_ACQUIRE);
    fault.address = __atomic_load_n(&fault_address_, __ATOMIC_ACQUIRE);
    fault.multiple = __atomic_load_n(&fault_multiple_, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&fault_sequence_, __ATOMIC_ACQUIRE) == before) break;
  }
  fault.count = __atomic_load_n(&fault_count_, __ATOMIC_ACQUIRE);
  return fault;
}

void MaliBifrostGpuControl::restore_interrupt_mask() { registers_.write32(reg::kGpuIntMask, kIrqEnabled); }

}  // namespace hardware::mali_bifrost
