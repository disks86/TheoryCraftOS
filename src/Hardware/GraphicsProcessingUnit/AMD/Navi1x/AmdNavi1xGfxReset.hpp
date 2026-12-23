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

// The rest of Navi1x.md 10.7: the soft reset of the graphics core (planned from GRBM_STATUS and GRBM_STATUS2), the wait for idle, and the
// preemption of the graphics queue through the KIQ (UNMAP_QUEUES action 3 with a trailing fence). The queue resets of 10.7 are in
// AmdNavi1xMqd. Thread context only (the KIQ and the RLC/CP helpers may sleep).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKiq.hpp"

namespace hardware::amd_navi1x {

// GRBM_STATUS bits whose busy state plans SOFT_RESET_CP | SOFT_RESET_GFX (10.7): PA, SC, BCI, SX, TA, DB, CB, GE, SPI, CP and the CP
// coherency.
inline constexpr uint32_t kGrbmStatusResetBusy =
    reg::gc::kGrbmStatus_PaBusy.mask() | reg::gc::kGrbmStatus_ScBusy.mask() | reg::gc::kGrbmStatus_BciBusy.mask() |
    reg::gc::kGrbmStatus_SxBusy.mask() | reg::gc::kGrbmStatus_TaBusy.mask() | reg::gc::kGrbmStatus_DbBusy.mask() |
    reg::gc::kGrbmStatus_CbBusy.mask() | reg::gc::kGrbmStatus_GeBusy.mask() | reg::gc::kGrbmStatus_SpiBusy.mask() |
    reg::gc::kGrbmStatus_CpBusy.mask() | reg::gc::kGrbmStatus_CpCoherencyBusy.mask();
inline constexpr uint32_t kSoftResetSettleUs = 50;
// "Wait for idle" names no limit; the unit uses 100 ms, the limit of 7.6 and 10.7's other polls (status file).
inline constexpr uint32_t kIdleTimeoutUs = 100'000;
inline constexpr uint32_t kPreemptTimeoutUs = 100'000;   // 10.7: the preemption fence, 100 ms

// The GRBM_SOFT_RESET bits 10.7 plans from the two status registers (0: nothing to reset).
constexpr uint32_t plan_gfx_soft_reset(uint32_t grbm_status, uint32_t grbm_status2) {
  const uint32_t gfx = (grbm_status & kGrbmStatusResetBusy) != 0
                           ? reg::gc::kGrbmSoftReset_SoftResetCp.mask() | reg::gc::kGrbmSoftReset_SoftResetGfx.mask()
                           : 0;
  const uint32_t rlc = (grbm_status2 & reg::gc::kGrbmStatus2_RlcBusy.mask()) != 0 ? reg::gc::kGrbmSoftReset_SoftResetRlc.mask() : 0;
  return gfx | rlc;
}

enum class GfxResetStatus : uint8_t {
  kOk,                  // the planned bits were pulsed
  kIdle,                // nothing was busy: nothing written
  kGuardedWriteFailed,  // a virtual function's RLC-guarded CP_ME_CNTL write was refused; nothing was reset
  kDeviceLost,          // GRBM_STATUS read all-ones
};
// 10.7 "Soft reset of the graphics core": if anything is planned, stop the RLC, halt graphics and compute, set the planned bits in
// GRBM_SOFT_RESET, read back, 50 us, clear them, read back, 50 us. `planned` (optional) gets the bits.
[[nodiscard]] GfxResetStatus soft_reset_gfx(AmdNavi1xGc& gc, uint32_t* planned = nullptr);

// 10.7 "Wait for idle": GRBM_STATUS.GUI_ACTIVE clear, polled every microsecond. False after `timeout_us` or on a device that reads
// all-ones.
[[nodiscard]] bool wait_for_gfx_idle(AmdNavi1xGc& gc, uint32_t timeout_us = kIdleTimeoutUs);

enum class PreemptStatus : uint8_t { kOk, kBadArgument, kKiqFailed, kTimeout };
// 10.7 "Preemption (graphics)": UNMAP_QUEUES action 3 (preempt without unmapping) of the graphics queue on `gfx_ring`'s doorbell, with its
// trailing-fence slot and `sequence`; the KIQ doorbell is rung by the KIQ's commit; then the slot is polled for the sequence (100 ms).
// Buffers resumed afterwards carry PRE_RESUME (amd_core::IbOptions::pre_resume). kBadArgument for a ring without a doorbell.
[[nodiscard]] PreemptStatus preempt_gfx_queue(AmdNavi1xKiq& kiq, amd_core::AmdCoreRing& gfx_ring, uint32_t sequence, driver::ITimeSource& time);

}  // namespace hardware::amd_navi1x
