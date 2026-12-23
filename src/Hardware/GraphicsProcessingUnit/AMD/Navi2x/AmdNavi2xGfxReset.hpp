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

// The register side of the graphics-core resets of GC 10.3 (docs/Hardware/AMD/Navi2x.md 10.2, after Navi1x.md 10.7):
//   - the soft-reset plan from GRBM_STATUS and GRBM_STATUS2 (RLC_BUSY at bit 26 on every GC 10.3 chip, GC 10.3.7 included: 10.2 and the
//     hardware check of section 19) and the pulse of the planned bits after stopping the RLC and halting the engines;
//   - the wait for idle (GUI_ACTIVE);
//   - the compute queue reset (CP_HQD_DEQUEUE_REQUEST = 2, SPI_COMPUTE_QUEUE_RESET, CP_HQD_ACTIVE) and the graphics queue reset through
//     CP_VMID_RESET with the pipe's queue field and CP_GFX_HQD_ACTIVE.
// What follows a queue reset (unmap, re-initialise and re-map through the KIQ) belongs to the KIQ layer (item C7 of the status file).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"

namespace hardware::amd_navi2x {

// GRBM_SOFT_RESET bits of a plan.
inline constexpr uint32_t kSoftResetCp = 1u << 0, kSoftResetRlc = 1u << 2, kSoftResetGfx = 1u << 16;
inline constexpr uint32_t kComputeDequeueReset = 2;   // CP_HQD_DEQUEUE_REQUEST.DEQUEUE_REQ: reset

// 10.2: the bits to pulse, or 0 when the core is idle. kDeviceLost when a status register reads all-ones.
[[nodiscard]] GfxStatus plan_soft_reset(AmdNavi2xGfx& gfx, uint32_t* plan);
// The plan of two status values (the decision of plan_soft_reset, for the tests and the recovery log).
uint32_t soft_reset_plan(uint32_t grbm_status, uint32_t grbm_status2);
// 10.2: nothing for a plan of 0; otherwise RLC stop, graphics and compute halt, the bits set, read back, 50 us, cleared, read back,
// 50 us. kBadArgument (nothing written) for bits other than CP, GFX and RLC.
[[nodiscard]] GfxStatus soft_reset(AmdNavi2xGfx& gfx, uint32_t plan);
// Navi1x.md 10.7: GRBM_STATUS.GUI_ACTIVE clear within 100 ms.
[[nodiscard]] GfxStatus wait_gfx_idle(AmdNavi2xGfx& gfx);
// Navi1x.md 10.7 compute queue reset of (me 1-2, pipe 0-3, queue 0-7): selected through GRBM_GFX_CNTL, dequeue request 2 and the SPI
// queue reset, CP_HQD_ACTIVE polled until clear (100 ms), deselected.
[[nodiscard]] GfxStatus reset_compute_queue(AmdNavi2xGfx& gfx, uint32_t me, uint32_t pipe, uint32_t queue);
// 10.2 graphics queue reset of (pipe 0-1, queue 0-7) whose hung job ran in `vmid` (0-15): broadcast GRBM_GFX_INDEX, CP_VMID_RESET with
// RESET_REQUEST = 1 << vmid and PIPE0_QUEUES or PIPE1_QUEUES = 1 << queue, then the queue selected (ME 0) and CP_GFX_HQD_ACTIVE polled
// until clear.
[[nodiscard]] GfxStatus reset_graphics_queue(AmdNavi2xGfx& gfx, uint32_t pipe, uint32_t queue, uint32_t vmid);

}  // namespace hardware::amd_navi2x
