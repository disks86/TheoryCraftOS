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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGfxReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRlc.hpp"

namespace hardware::amd_navi1x {

namespace g = reg::gc;

GfxResetStatus soft_reset_gfx(AmdNavi1xGc& gc, uint32_t* planned) {
  const uint32_t status = gc.read(g::kGrbmStatus);
  const uint32_t status2 = gc.read(g::kGrbmStatus2);
  if (status == 0xFFFFFFFFu) [[unlikely]] return GfxResetStatus::kDeviceLost;
  const uint32_t bits = plan_gfx_soft_reset(status, status2);
  if (planned != nullptr) *planned = bits;
  if (bits == 0) return GfxResetStatus::kIdle;
  rlc_stop(gc);
  if (cp_gfx_halt(gc, true) != CpStatus::kOk) [[unlikely]] return GfxResetStatus::kGuardedWriteFailed;
  cp_compute_halt(gc, true);
  (void)gc.update(g::kGrbmSoftReset, bits, bits);
  (void)gc.read(g::kGrbmSoftReset);
  gc.time().delay_us(kSoftResetSettleUs);
  (void)gc.update(g::kGrbmSoftReset, bits, 0);
  (void)gc.read(g::kGrbmSoftReset);
  gc.time().delay_us(kSoftResetSettleUs);
  return GfxResetStatus::kOk;
}

bool wait_for_gfx_idle(AmdNavi1xGc& gc, uint32_t timeout_us) {
  uint32_t last = 0;
  const bool idle = gc.space().poll32(g::kGrbmStatus, g::kGrbmStatus_GuiActive.mask(), 0, gc.time(), timeout_us, 1, &last);
  return idle && last != 0xFFFFFFFFu;
}

PreemptStatus preempt_gfx_queue(AmdNavi1xKiq& kiq, amd_core::AmdCoreRing& gfx_ring, uint32_t sequence, driver::ITimeSource& time) {
  if (!gfx_ring.config().use_doorbell || gfx_ring.trail_slot() == 0xFFFFFFFFu) [[unlikely]] return PreemptStatus::kBadArgument;
  amd_core::UnmapQueue unmap;
  unmap.action = amd_core::UnmapAction::kPreemptNoUnmap;
  unmap.engine = amd_core::KiqEngine::kGfx;
  unmap.doorbell_slot = gfx_ring.config().doorbell_slot;
  unmap.fence_address = gfx_ring.slot_address(gfx_ring.trail_slot());
  unmap.fence_value = sequence;
  if (kiq.unmap_queue(unmap) != KiqStatus::kOk) [[unlikely]] return PreemptStatus::kKiqFailed;
  const uint64_t start = time.now_us();
  for (;;) {
    if (gfx_ring.writeback().read(gfx_ring.trail_slot()) == sequence) return PreemptStatus::kOk;
    if (time.now_us() - start >= kPreemptTimeoutUs) break;
    time.delay_us(1);
  }
  return PreemptStatus::kTimeout;
}

}  // namespace hardware::amd_navi1x
