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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGp.hpp"

namespace hardware::mali_utgard {

const char* processor_status_name(ProcessorStatus status) {
  switch (status) {
    case ProcessorStatus::Ok: return "ok";
    case ProcessorStatus::SoftResetTimeout: return "soft reset timed out";
    case ProcessorStatus::BusStopTimeout: return "bus stop timed out";
    case ProcessorStatus::HardResetTimeout: return "hard reset timed out";
  }
  return "?";
}

bool plan_heap_growth(uint32_t end_offset, uint32_t backed_bytes, uint32_t buffer_bytes, HeapGrowth* out) {
  HeapGrowth growth;
  growth.backed_bytes = backed_bytes;
  if (end_offset >= backed_bytes) {
    if (backed_bytes >= buffer_bytes) [[unlikely]] return false;   // fully backed and used: the job fails (10.5)
    uint64_t next = backed_bytes == 0 ? kHeapInitialBytes : uint64_t{backed_bytes} * 2;
    next = next < buffer_bytes ? next : buffer_bytes;
    growth.backed_bytes = static_cast<uint32_t>(next);
    growth.grow = true;
  }
  *out = growth;
  return true;
}

void MaliUtgardGp::start_soft_reset() {
  __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
  gp_.write32(reg::kGpIntMask, 0);
  gp_.write32(reg::kGpIntClear, reg::kGpIrqResetCompleted);
  gp_.write32(reg::kGpCmd, reg::kGpCmdSoftReset);
  soft_reset_pending_ = true;
}

ProcessorStatus MaliUtgardGp::wait_soft_reset() {
  if (!soft_reset_pending_) return ProcessorStatus::Ok;
  if (!gp_.poll32(reg::kGpIntRawstat, reg::kGpIrqResetCompleted, reg::kGpIrqResetCompleted, time_, kSoftResetTimeoutUs, kBusyIntervalUs)) [[unlikely]]
    return ProcessorStatus::SoftResetTimeout;
  gp_.write32(reg::kGpIntClear, reg::kGpIrqMaskAll);
  gp_.write32(reg::kGpIntMask, reg::kGpIrqMaskUsed);
  soft_reset_pending_ = false;
  __atomic_store_n(&armed_, true, __ATOMIC_RELEASE);
  return ProcessorStatus::Ok;
}

ProcessorStatus MaliUtgardGp::hard_reset() {
  __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
  gp_.write32(reg::kGpPerfCnt0Limit, kScratchMarker);
  gp_.write32(reg::kGpIntMask, 0);
  gp_.write32(reg::kGpCmd, reg::kGpCmdStopBus);
  if (!gp_.poll32(reg::kGpStatus, reg::kGpStatusBusStopped, reg::kGpStatusBusStopped, time_, kHardResetTimeoutUs, kHardResetIntervalUs)) [[unlikely]]
    return ProcessorStatus::BusStopTimeout;
  gp_.write32(reg::kGpCmd, reg::kGpCmdReset);
  const bool held = driver::IRegisterSpace::poll(time_, kHardResetTimeoutUs, kHardResetIntervalUs, [&] {
    gp_.write32(reg::kGpPerfCnt0Limit, kScratchProbe);
    return gp_.read32(reg::kGpPerfCnt0Limit) == kScratchProbe;
  });
  if (!held) [[unlikely]] return ProcessorStatus::HardResetTimeout;
  gp_.write32(reg::kGpPerfCnt0Limit, 0);
  gp_.write32(reg::kGpIntClear, reg::kGpIrqMaskAll);
  gp_.write32(reg::kGpIntMask, reg::kGpIrqMaskUsed);
  soft_reset_pending_ = false;
  __atomic_store_n(&armed_, true, __ATOMIC_RELEASE);
  return ProcessorStatus::Ok;
}

GpStartError MaliUtgardGp::start(const GpJob& job, uint32_t heap_backed_bytes) {
  const bool vs = job.vs_start != job.vs_end, plbu = job.plbu_start != job.plbu_end;
  if (job.vs_start > job.vs_end || job.plbu_start > job.plbu_end || job.heap_start > job.heap_end || (!vs && !plbu)) [[unlikely]] return GpStartError::BadJob;
  uint32_t heap_end = job.heap_end;
  if (heap_backed_bytes != 0) {
    if (heap_backed_bytes > ~uint32_t{0} - job.heap_start) [[unlikely]] return GpStartError::BadJob;
    heap_end = job.heap_start + heap_backed_bytes;
  }
  const uint32_t command = (vs ? reg::kGpCmdStartVs : 0u) | (plbu ? reg::kGpCmdStartPlbu : 0u);
  if (wait_soft_reset() != ProcessorStatus::Ok) [[unlikely]] return GpStartError::ResetTimeout;
  gp_.write32(reg::kGpVsclStartAddr, job.vs_start);
  gp_.write32(reg::kGpVsclEndAddr, job.vs_end);
  gp_.write32(reg::kGpPlbuclStartAddr, job.plbu_start);
  gp_.write32(reg::kGpPlbuclEndAddr, job.plbu_end);
  gp_.write32(reg::kGpPlbuAllocStartAddr, job.heap_start);
  gp_.write32(reg::kGpPlbuAllocEndAddr, heap_end);
  heap_start_ = job.heap_start;
  heap_end_ = heap_end;
  plbu_start_ = job.plbu_start;
  __atomic_store_n(&failed_status_, 0u, __ATOMIC_RELEASE);
  gp_.write32(reg::kGpCmd, reg::kGpCmdUpdatePlbuAlloc);
  gp_.write32(reg::kGpCmd, command);
  return GpStartError::None;
}

GpEvent MaliUtgardGp::handle_interrupt() {
  if (!armed()) return GpEvent::NotMine;
  const uint32_t stat = gp_.read32(reg::kGpIntStat);
  if (stat == 0) return GpEvent::NotMine;
  const uint32_t status = gp_.read32(reg::kGpStatus);
  GpEvent event;
  const uint32_t errors = stat & reg::kGpIrqMaskError;
  if (errors != 0) {
    // No further GP interrupts until it is resumed or reset (10.2).
    gp_.write32(reg::kGpIntMask, 0);
    event = errors == reg::kGpIrqPlbuOutOfMem ? GpEvent::OutOfMemory : GpEvent::Failed;
    if (event == GpEvent::Failed) __atomic_store_n(&failed_status_, stat, __ATOMIC_RELEASE);
  } else {
    const bool ended = (stat & (reg::kGpIrqVsEndCmdLst | reg::kGpIrqPlbuEndCmdLst)) != 0;
    const bool active = (status & (reg::kGpStatusVsActive | reg::kGpStatusPlbuActive)) != 0;
    event = ended && !active ? GpEvent::Done : GpEvent::Partial;
  }
  gp_.write32(reg::kGpIntClear, stat);
  return event;
}

bool MaliUtgardGp::resume_heap(uint32_t heap_va, uint32_t backed_bytes) {
  const uint64_t end = uint64_t{heap_va} + backed_bytes;
  if (end > 0xFFFFFFFFu || end <= heap_end_) [[unlikely]] return false;
  heap_start_ = heap_end_;
  heap_end_ = static_cast<uint32_t>(end);
  gp_.write32(reg::kGpIntMask, reg::kGpIrqMaskUsed);
  gp_.write32(reg::kGpPlbuAllocStartAddr, heap_start_);
  gp_.write32(reg::kGpPlbuAllocEndAddr, heap_end_);
  gp_.write32(reg::kGpCmd, reg::kGpCmdUpdatePlbuAlloc);
  return true;
}

void MaliUtgardGp::quiesce() {
  __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
  gp_.write32(reg::kGpIntMask, 0);
}

}  // namespace hardware::mali_utgard
