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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {

using namespace reg::gmu;

void AdrenoGmuInterrupts::unmask_gmu_line() {
  map_->gmu_write(kGmuAoHostInterruptClr, kAllMasked);
  map_->gmu_write(kGmuAoHostInterruptMask, kAoMask);
}

void AdrenoGmuInterrupts::unmask_hfi_line() {
  map_->gmu_write(kGmuGmu2hostIntrClr, kAllMasked);
  map_->gmu_write(kGmuGmu2hostIntrMask, kHfiMask);
}

void AdrenoGmuInterrupts::mask_all() {
  map_->gmu_write(kGmuAoHostInterruptMask, kAllMasked);
  map_->gmu_write(kGmuGmu2hostIntrMask, kAllMasked);
}

bool AdrenoGmuInterrupts::on_gmu_line() {
  if (!map_) [[unlikely]] return false;
  const uint32_t status = map_->gmu_read(kGmuAoHostInterruptStatus);
  if (status == 0) return false;
  map_->gmu_write(kGmuAoHostInterruptClr, status);
  if (status & kAoWdogBite) {
    add(watchdog_);
    __atomic_or_fetch(&faults_, kFaultWatchdog, __ATOMIC_RELEASE);
  }
  if (status & kAoFenceErr) {
    add(fence_errors_);
    __atomic_store_n(&last_fence_status_, map_->gmu_read(kGmuAhbFenceStatus), __ATOMIC_RELAXED);
  }
  if (status & kAoHostAhbBusError) add(bus_errors_);
  return true;
}

bool AdrenoGmuInterrupts::on_hfi_line() {
  if (!map_) [[unlikely]] return false;
  const uint32_t info = map_->gmu_read(kGmuGmu2hostIntrInfo);
  if (info == 0) return false;
  map_->gmu_write(kGmuGmu2hostIntrClr, info);
  const uint32_t fault_bits = info & kHfiUnmasked;
  if (fault_bits) {
    add(cm3_faults_);
    __atomic_or_fetch(&cm3_bits_seen_, fault_bits, __ATOMIC_RELAXED);
    __atomic_or_fetch(&faults_, kFaultCm3, __ATOMIC_RELEASE);
  }
  return true;
}

GpuInterruptGuard begin_gpu_interrupt(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, driver::ITimeSource& time,
                                      bool hardware_scheduling) {
  GpuInterruptGuard guard;
  if (power == PowerControl::Wrapper) return guard;
  set_keepalive(map, true);
  guard.keepalive_taken = true;
  if (hardware_scheduling && generation(chip) == Generation::A8xx) return guard;
  if (wait_fence_allow(map, time)) return guard;
  guard.serviced = false;
  guard.fence_value = map.gmu_read(kGmuAoAhbFenceCtrl);
  guard.unmasked_status = map.gmu_read(kGmuRbbmIntUnmaskedStatus);
  guard.gmu_fault = generation(chip) == Generation::A8xx;
  set_keepalive(map, false);
  guard.keepalive_taken = false;
  return guard;
}

void end_gpu_interrupt(AdrenoGmuRegisterMap& map, GpuInterruptGuard& guard, bool hard_fault) {
  if (!guard.keepalive_taken || hard_fault) return;
  set_keepalive(map, false);
  guard.keepalive_taken = false;
}

}  // namespace hardware::adreno_gmu
