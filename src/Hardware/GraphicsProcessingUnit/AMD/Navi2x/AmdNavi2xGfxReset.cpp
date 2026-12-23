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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfxReset.hpp"

namespace hardware::amd_navi2x {

namespace gc = reg::gc;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kPulseUs = 50;
// 10.2: the busy bits that plan CP | GFX.
constexpr uint32_t kGfxBusy = gc::kGrbmStatus_PaBusy.mask() | gc::kGrbmStatus_ScBusy.mask() | gc::kGrbmStatus_BciBusy.mask() |
                              gc::kGrbmStatus_SxBusy.mask() | gc::kGrbmStatus_TaBusy.mask() | gc::kGrbmStatus_DbBusy.mask() |
                              gc::kGrbmStatus_CbBusy.mask() | gc::kGrbmStatus_GdsBusy.mask() | gc::kGrbmStatus_SpiBusy.mask() |
                              gc::kGrbmStatus_GeBusyNoDma.mask();
constexpr uint32_t kCpBusy = gc::kGrbmStatus_CpBusy.mask() | gc::kGrbmStatus_CpCoherencyBusy.mask();

GfxStatus wait_clear(AmdNavi2xGfx& gfx, const reg::Reg& r, uint32_t mask) {
  uint32_t last = 0;
  if (!gfx.mmio().wait(gfx.word(r), mask, 0, kSafeModePolls, &last)) [[unlikely]] {
    return last == kAllOnes ? GfxStatus::kDeviceLost : GfxStatus::kTimeout;
  }
  return GfxStatus::kOk;
}
}  // namespace

uint32_t soft_reset_plan(uint32_t status, uint32_t status2) {
  uint32_t plan = 0;
  plan |= (status & kGfxBusy) != 0 ? (kSoftResetCp | kSoftResetGfx) : 0u;
  plan |= (status & kCpBusy) != 0 ? kSoftResetCp : 0u;
  plan |= (status2 & gc::kGrbmStatus2_RlcBusy.mask()) != 0 ? kSoftResetRlc : 0u;
  return plan;
}

GfxStatus plan_soft_reset(AmdNavi2xGfx& gfx, uint32_t* plan) {
  const uint32_t status = gfx.read(gc::kGrbmStatus);
  const uint32_t status2 = gfx.read(gc::kGrbmStatus2);
  if (status == kAllOnes || status2 == kAllOnes) [[unlikely]] return GfxStatus::kDeviceLost;
  *plan = soft_reset_plan(status, status2);
  return GfxStatus::kOk;
}

GfxStatus soft_reset(AmdNavi2xGfx& gfx, uint32_t plan) {
  if ((plan & ~(kSoftResetCp | kSoftResetGfx | kSoftResetRlc)) != 0) [[unlikely]] return GfxStatus::kBadArgument;
  if (plan == 0) return GfxStatus::kOk;
  gfx.rlc_stop();
  (void)gfx.halt_graphics(true);   // a halt does not wait: always kOk
  gfx.halt_compute(true);
  gfx.update(gc::kGrbmSoftReset, plan, plan);
  const uint32_t set = gfx.read(gc::kGrbmSoftReset);
  gfx.mmio().time().delay_us(kPulseUs);
  gfx.update(gc::kGrbmSoftReset, plan, 0);
  const uint32_t cleared = gfx.read(gc::kGrbmSoftReset);
  gfx.mmio().time().delay_us(kPulseUs);
  if (set == kAllOnes || cleared == kAllOnes) [[unlikely]] return GfxStatus::kDeviceLost;
  return GfxStatus::kOk;
}

GfxStatus wait_gfx_idle(AmdNavi2xGfx& gfx) { return wait_clear(gfx, gc::kGrbmStatus, gc::kGrbmStatus_GuiActive.mask()); }

GfxStatus reset_compute_queue(AmdNavi2xGfx& gfx, uint32_t me, uint32_t pipe, uint32_t queue) {
  if (me < 1 || me > 2 || pipe > 3 || queue > 7) [[unlikely]] return GfxStatus::kBadArgument;
  AmdNavi2xGfx::CntlSelection select(gfx, me, pipe, queue, 0);
  gfx.write(gc::kCpHqdDequeueRequest, gc::kCpHqdDequeueRequest_DequeueReq.place(kComputeDequeueReset));
  gfx.write(gc::kSpiComputeQueueReset, gc::kSpiComputeQueueReset_Reset.place(1));
  return wait_clear(gfx, gc::kCpHqdActive, gc::kCpHqdActive_Active.mask());
}

GfxStatus reset_graphics_queue(AmdNavi2xGfx& gfx, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  if (pipe > 1 || queue > 7 || vmid > 15) [[unlikely]] return GfxStatus::kBadArgument;
  {
    AmdNavi2xGfx::IndexSelection broadcast(gfx, AmdNavi2xGfx::kAll, AmdNavi2xGfx::kAll);
    const reg::Field& queues = pipe == 0 ? gc::kCpVmidReset_Pipe0Queues : gc::kCpVmidReset_Pipe1Queues;
    gfx.write(gc::kCpVmidReset, gc::kCpVmidReset_ResetRequest.place(1u << vmid) | queues.place(1u << queue));
  }
  AmdNavi2xGfx::CntlSelection select(gfx, 0, pipe, queue, 0);
  return wait_clear(gfx, gc::kCpGfxHqdActive, gc::kCpGfxHqdActive_Active.mask());
}

}  // namespace hardware::amd_navi2x
