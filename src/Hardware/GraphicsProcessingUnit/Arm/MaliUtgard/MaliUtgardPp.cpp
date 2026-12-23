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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPp.hpp"

namespace hardware::mali_utgard {

void MaliUtgardPp::issue_soft_reset(driver::IRegisterSpace& space) {
  space.write32(reg::kPpIntMask, 0);
  // Every raw bit is set while masked; the reset clears them, so seeing only RESET_COMPLETED afterwards proves it happened (7.5).
  space.write32(reg::kPpIntRawstat, reg::kPpIrqMaskAll);
  space.write32(reg::kPpCtrl, reg::kPpCtrlSoftReset);
}

void MaliUtgardPp::start_soft_reset() {
  __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
  issue_soft_reset(pp_);
  soft_reset_pending_ = true;
}

void MaliUtgardPp::soft_reset_issued() {
  __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
  soft_reset_pending_ = true;
}

ProcessorStatus MaliUtgardPp::wait_soft_reset() {
  if (!soft_reset_pending_) return ProcessorStatus::Ok;
  const bool done = driver::IRegisterSpace::poll(time_, kSoftResetTimeoutUs, kBusyIntervalUs, [&] {
    return (pp_.read32(reg::kPpStatus) & reg::kPpStatusRenderingActive) == 0 && pp_.read32(reg::kPpIntRawstat) == reg::kPpIrqResetCompleted;
  });
  if (!done) [[unlikely]] return ProcessorStatus::SoftResetTimeout;
  pp_.write32(reg::kPpIntClear, reg::kPpIrqMaskAll);
  pp_.write32(reg::kPpIntMask, reg::kPpIrqMaskUsed);
  soft_reset_pending_ = false;
  __atomic_store_n(&armed_, true, __ATOMIC_RELEASE);
  return ProcessorStatus::Ok;
}

ProcessorStatus MaliUtgardPp::hard_reset() {
  __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
  pp_.write32(reg::kPpPerfCnt0Limit, MaliUtgardGp::kScratchMarker);
  pp_.write32(reg::kPpIntMask, 0);
  pp_.write32(reg::kPpCtrl, reg::kPpCtrlStopBus);
  if (!pp_.poll32(reg::kPpStatus, reg::kPpStatusBusStopped, reg::kPpStatusBusStopped, time_, kHardResetTimeoutUs, kHardResetIntervalUs)) [[unlikely]]
    return ProcessorStatus::BusStopTimeout;
  pp_.write32(reg::kPpCtrl, reg::kPpCtrlForceReset);
  const bool held = driver::IRegisterSpace::poll(time_, kHardResetTimeoutUs, kHardResetIntervalUs, [&] {
    pp_.write32(reg::kPpPerfCnt0Limit, MaliUtgardGp::kScratchProbe);
    return pp_.read32(reg::kPpPerfCnt0Limit) == MaliUtgardGp::kScratchProbe;
  });
  if (!held) [[unlikely]] return ProcessorStatus::HardResetTimeout;
  pp_.write32(reg::kPpPerfCnt0Limit, 0);
  pp_.write32(reg::kPpIntClear, reg::kPpIrqMaskAll);
  pp_.write32(reg::kPpIntMask, reg::kPpIrqMaskUsed);
  soft_reset_pending_ = false;
  __atomic_store_n(&armed_, true, __ATOMIC_RELEASE);
  return ProcessorStatus::Ok;
}

void MaliUtgardPp::write_frame(driver::IRegisterSpace& space, const PpFrame& frame) {
  uint32_t offset = 0;
  for (const uint32_t word : frame.frame) {
    space.write32(offset, word);
    offset += 4;
  }
  for (uint32_t unit = 0; unit < kPpWbUnits; ++unit) {
    offset = reg::pp_wb(unit);
    for (const uint32_t word : frame.wb[unit]) {
      space.write32(offset, word);
      offset += 4;
    }
  }
}

ProcessorStatus MaliUtgardPp::start(const PpFrame& frame, uint32_t tile_list, uint32_t stack) {
  PpFrame own = frame;
  own.frame[kPpFrameWordTileList] = tile_list;
  own.frame[kPpFrameWordStack] = stack;
  const ProcessorStatus reset = wait_soft_reset();
  if (reset != ProcessorStatus::Ok) [[unlikely]] return reset;
  write_frame(pp_, own);
  job_started();
  start_rendering(pp_);
  return ProcessorStatus::Ok;
}

void MaliUtgardPp::write_own_words(uint32_t tile_list, uint32_t stack) {
  pp_.write32(4 * kPpFrameWordStack, stack);
  if (tile_list != 0) pp_.write32(4 * kPpFrameWordTileList, tile_list);
}

PpEvent MaliUtgardPp::take(uint32_t interrupt_status, uint32_t status) {
  PpEvent event = PpEvent::Done;
  if (interrupt_status & reg::kPpIrqMaskError) {
    __atomic_store_n(&failed_pp_status_, status, __ATOMIC_RELEASE);
    __atomic_store_n(&failed_status_, interrupt_status, __ATOMIC_RELEASE);
    pp_.write32(reg::kPpIntMask, 0);   // masked until the hard reset (14)
    event = PpEvent::Failed;
  }
  pp_.write32(reg::kPpIntClear, interrupt_status);
  return event;
}

PpEvent MaliUtgardPp::handle_interrupt() {
  if (!armed()) return PpEvent::NotMine;
  const uint32_t interrupt_status = pp_.read32(reg::kPpIntStatus);
  if (interrupt_status == 0) return PpEvent::NotMine;
  const uint32_t status = (interrupt_status & reg::kPpIrqMaskError) ? pp_.read32(reg::kPpStatus) : 0;
  return take(interrupt_status, status);
}

PpEvent MaliUtgardPp::poll_merged() {
  if (!armed()) return PpEvent::NotMine;
  const uint32_t status = pp_.read32(reg::kPpStatus);   // first, so a change between the two reads is not lost (10.6)
  const uint32_t interrupt_status = pp_.read32(reg::kPpIntStatus);
  if (interrupt_status != 0) return take(interrupt_status, status);
  return (status & reg::kPpStatusRenderingActive) ? PpEvent::Running : PpEvent::Done;
}

void MaliUtgardPp::quiesce() {
  __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
  pp_.write32(reg::kPpIntMask, 0);
}

}  // namespace hardware::mali_utgard
