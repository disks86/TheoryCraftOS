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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardMmu.hpp"

namespace hardware::mali_utgard {

const char* mmu_status_name(MmuStatus status) {
  switch (status) {
    case MmuStatus::Ok: return "ok";
    case MmuStatus::ResetTimeout: return "MMU reset timed out";
    case MmuStatus::EnableTimeout: return "MMU paging did not come on";
    case MmuStatus::StallTimeout: return "MMU did not stall";
    case MmuStatus::UnstallTimeout: return "MMU did not leave the stall";
    case MmuStatus::NeedsReset: return "MMU needs a reset";
  }
  return "?";
}

MmuStatus MaliUtgardMmu::hard_reset() {
  // (Disarmed only: the reset masks the MMU's interrupts itself. Recovery writes INT_MASK = 0 first with quiesce(), 15.3 step 5.)
  __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
  // DTE_ADDR may only change while the MMU is stalled, paging is off or a fault is active (5.3): a translating MMU is stalled first, as the vendor
  // driver wraps the reset (7.6). The stall is skipped when it cannot be had; the reset ends it either way.
  (void)stall();
  mmu_.write32(reg::kMmuDteAddr, kResetMarker);
  mmu_.write32(reg::kMmuCommand, reg::kMmuCommandHardReset);
  if (!mmu_.poll32(reg::kMmuDteAddr, ~uint32_t{0}, 0, time_, kPollTimeoutUs, kPollIntervalUs)) [[unlikely]] return MmuStatus::ResetTimeout;
  return MmuStatus::Ok;
}

MmuStatus MaliUtgardMmu::initialize(uint32_t directory) {
  const MmuStatus reset = hard_reset();
  if (reset != MmuStatus::Ok) [[unlikely]] return reset;
  mmu_.write32(reg::kMmuIntMask, kInterrupts);
  mmu_.write32(reg::kMmuDteAddr, directory);
  __atomic_store_n(&armed_, true, __ATOMIC_RELEASE);
  mmu_.write32(reg::kMmuCommand, reg::kMmuCommandEnablePaging);
  if (!mmu_.poll32(reg::kMmuStatus, reg::kMmuStatusPagingEnabled, reg::kMmuStatusPagingEnabled, time_, kPollTimeoutUs, kPollIntervalUs)) [[unlikely]] {
    quiesce();   // an MMU that is not translating must not report faults as if it were
    return MmuStatus::EnableTimeout;
  }
  return MmuStatus::Ok;
}

MmuStatus MaliUtgardMmu::stall() {
  const uint32_t status = mmu_.read32(reg::kMmuStatus);
  if ((status & reg::kMmuStatusPagingEnabled) == 0 || (status & reg::kMmuStatusPageFaultActive) != 0) return MmuStatus::NeedsReset;
  mmu_.write32(reg::kMmuCommand, reg::kMmuCommandEnableStall);
  bool gave_up = false;
  const bool stalled = driver::IRegisterSpace::poll(time_, kPollTimeoutUs, kPollIntervalUs, [&] {
    const uint32_t now = mmu_.read32(reg::kMmuStatus);
    // A fault that appears, or paging that turns off, ends the wait: the MMU will not stall now (5.3).
    if ((now & reg::kMmuStatusPageFaultActive) != 0 || (now & reg::kMmuStatusPagingEnabled) == 0) {
      gave_up = true;
      return true;
    }
    return (now & reg::kMmuStatusStallActive) != 0 && (now & reg::kMmuStatusStallNotActive) == 0;
  });
  if (gave_up) [[unlikely]] return MmuStatus::NeedsReset;
  if (!stalled) [[unlikely]] return MmuStatus::StallTimeout;
  return MmuStatus::Ok;
}

MmuStatus MaliUtgardMmu::unstall() {
  mmu_.write32(reg::kMmuCommand, reg::kMmuCommandDisableStall);
  if (!mmu_.poll32(reg::kMmuStatus, reg::kMmuStatusStallActive, 0, time_, kPollTimeoutUs, kPollIntervalUs)) [[unlikely]] return MmuStatus::UnstallTimeout;
  return MmuStatus::Ok;
}

MmuStatus MaliUtgardMmu::switch_to(uint32_t directory) {
  const MmuStatus stalled = stall();
  if (stalled != MmuStatus::Ok) [[unlikely]] {
    // A stall that timed out may still take effect later: undo it so the MMU is not left stalled.
    if (stalled == MmuStatus::StallTimeout) (void)unstall();
    return stalled;
  }
  mmu_.write32(reg::kMmuDteAddr, directory);
  mmu_.write32(reg::kMmuCommand, reg::kMmuCommandZapCache);
  return unstall();
}

void MaliUtgardMmu::release_fault(uint32_t flush_directory) {
  mmu_.write32(reg::kMmuDteAddr, flush_directory);
  mmu_.write32(reg::kMmuCommand, reg::kMmuCommandPageFaultDone);
}

bool MaliUtgardMmu::handle_interrupt() {
  if (!armed()) return false;
  const uint32_t status = mmu_.read32(reg::kMmuIntStatus);
  if (status == 0) return false;
  uint64_t record = 0;
  if (status & reg::kMmuIntPageFault) {
    const uint32_t address = mmu_.read32(reg::kMmuPageFaultAddr);
    const uint32_t mmu_status = mmu_.read32(reg::kMmuStatus);
    record = uint64_t{address} | uint64_t{reg::mmu_status_bus_id(mmu_status)} << 32 |
             uint64_t{(mmu_status & reg::kMmuStatusPageFaultIsWrite) != 0} << 37 | uint64_t{1} << 38;
  }
  record |= uint64_t{(status & reg::kMmuIntReadBusError) != 0} << 39;
  mmu_.write32(reg::kMmuIntMask, 0);
  mmu_.write32(reg::kMmuIntClear, status);
  __atomic_store_n(&last_fault_, record, __ATOMIC_RELEASE);
  __atomic_fetch_add(&faults_, 1, __ATOMIC_ACQ_REL);
  return true;
}

void MaliUtgardMmu::quiesce() {
  __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
  mmu_.write32(reg::kMmuIntMask, 0);
}

MmuFault MaliUtgardMmu::last_fault() const {
  const uint64_t record = __atomic_load_n(&last_fault_, __ATOMIC_ACQUIRE);
  MmuFault fault;
  fault.address = static_cast<uint32_t>(record);
  fault.bus_id = static_cast<uint8_t>(record >> 32 & 0x1F);
  fault.write = (record >> 37 & 1) != 0;
  fault.page_fault = (record >> 38 & 1) != 0;
  fault.bus_error = (record >> 39 & 1) != 0;
  return fault;
}

}  // namespace hardware::mali_utgard
