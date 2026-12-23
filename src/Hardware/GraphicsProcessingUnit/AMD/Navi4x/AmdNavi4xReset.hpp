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

// Per-queue and per-pipe recovery of the command-processor queues without a chip reset (docs/Hardware/AMD/Navi4x.md section 15.4;
// the SDMA queue form is in AmdNavi4xSdma):
//
// - the register forms, used when MES does not reset the queue itself. Every one runs inside RLC safe mode (6.3), and every poll is
//   1 us steps up to the time-out (the device time-out of 6.8 by default):
//     compute queue  - selected; CP_HQD_DEQUEUE_REQUEST = 2, SPI_COMPUTE_QUEUE_RESET = 1; CP_HQD_ACTIVE bit 0 polled to 0;
//     graphics queue - CP_GFX_INDEX_MUTEX taken (REQUEST 1 | CLIENTID 4 until it reads back), the queue selected, the VMID from
//                      CP_GFX_HQD_VMID for a user queue (a kernel queue gives its job's), GRBM_GFX_INDEX = SE_BROADCAST_WRITES only,
//                      CP_VMID_RESET = 1 << VMID | (1 << queue) in PIPE0_QUEUES or PIPE1_QUEUES, the mutex released (REQUEST 0 until
//                      the read-back differs from the request), CP_GFX_HQD_ACTIVE bit 0 polled to 0;
//     graphics pipe  - with the pipe selected, PFP_PIPEn_RESET and ME_PIPEn_RESET set then cleared in CP_ME_CNTL; bit
//                      16 + pipe * 8 + queue of CP_VMID_RESET and CP_GFX_HQD_ACTIVE bit 0 polled to 0;
//     compute pipe   - MEC_PIPEn_RESET set in CP_MEC_RS64_CNTL, CP_HQD_ACTIVE and CP_HQD_DEQUEUE_REQUEST of every queue of the pipe
//                      written 0, the reset cleared; the pipe restarted when CP_MEC_RS64_INSTR_PNTR << 2 equals the firmware start;
// - the recovery of a kernel ring around them: the queue reset (by registers, or by the MES RESET message of 10.4), the descriptor
//   restored from its saved copy with the ring cleared (AmdNavi4xCpRing::restore_after_reset), the queue mapped again (through MES or
//   the KIQ, AmdNavi4xMes::map_kernel_ring) and its ring test (10.7). After a pipe reset every kernel ring of that pipe is unmapped, restored and mapped again.
//
// Locking: the register forms hold the GRBM_GFX_CNTL selection lock (6.1) for the selected steps and the GRBM_GFX_INDEX lock (6.2) for
// the broadcast write. The recovery functions are called by the device's recovery thread, with submissions to the ring stopped.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xResetStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi4x {


// CP_GFX_INDEX_MUTEX: REQUEST 1 with CLIENTID 4 (15.4).
inline constexpr uint32_t kGfxIndexMutexClient = 4;
inline constexpr uint32_t gfx_index_mutex_value(bool request) {
  return (request ? 1u : 0u) | (kGfxIndexMutexClient << 1);
}
inline constexpr uint32_t kComputeDequeueReset = 2;   // CP_HQD_DEQUEUE_REQUEST.DEQUEUE_REQ for a reset
inline constexpr uint32_t kGfxResetPipes = 2, kGfxResetQueues = 8, kComputeResetPipes = 4, kComputeResetQueues = 8, kVmids = 16;

// The CP_VMID_RESET value of a graphics queue reset; 0 for a selection out of range.
constexpr uint32_t cp_vmid_reset_value(uint32_t vmid, uint32_t pipe, uint32_t queue) {
  if (vmid >= kVmids || pipe >= kGfxResetPipes || queue >= kGfxResetQueues) return 0;
  return (1u << vmid) | ((1u << queue) << (16 + 8 * pipe));
}

// --- 15.4 register forms ---------------------------------------------------------------------------------------------------------------
[[nodiscard]] QueueResetStatus reset_compute_queue(AmdNavi4xMmio& mmio, GrbmBanks& banks, RlcSafeMode& safe_mode, uint32_t pipe,
                                                   uint32_t queue, uint64_t timeout_us = kDeviceTimeoutUs);

struct GfxQueueResetConfig {
  uint32_t pipe = 0, queue = 0;
  bool user_queue = false;   // the VMID is read from CP_GFX_HQD_VMID under the queue's selection
  uint32_t vmid = 0;         // a kernel queue: its job's VMID (0 for the kernel's own submissions)
};
[[nodiscard]] QueueResetStatus reset_gfx_queue(AmdNavi4xMmio& mmio, GrbmBanks& banks, GfxIndex& index, RlcSafeMode& safe_mode,
                                               const GfxQueueResetConfig& config, uint64_t timeout_us = kDeviceTimeoutUs);

[[nodiscard]] QueueResetStatus reset_gfx_pipe(AmdNavi4xMmio& mmio, GrbmBanks& banks, RlcSafeMode& safe_mode, uint32_t pipe,
                                              uint32_t queue, uint64_t timeout_us = kDeviceTimeoutUs);

// `queues` of the pipe have their HQD registers cleared (the kernel's queues per pipe of section 3, 4; at most 8). `start` is the MEC
// firmware's start address (8.3).
[[nodiscard]] QueueResetStatus reset_compute_pipe(AmdNavi4xMmio& mmio, GrbmBanks& banks, RlcSafeMode& safe_mode, uint32_t pipe,
                                                  uint64_t start, uint32_t queues = kGcLimits.mec_queues_per_pipe);

// --- recovery of kernel rings ----------------------------------------------------------------------------------------------------------
// The hardware registers a recovery needs.
struct ResetContext {
  AmdNavi4xMmio& mmio;
  GrbmBanks& banks;
  GfxIndex& index;
  RlcSafeMode& safe_mode;
  uint64_t timeout_us = kDeviceTimeoutUs;
};

// Which reset the firmware allows (8.1): `kernel_queue_reset` the register forms (ME >= 2660, MEC >= 2920, not a VF), `mes_queue_reset`
// the MES RESET message (MES >= 0x8D). With both the MES message is used; with neither the ring cannot be recovered without a chip
// reset (kUnsupported, nothing touched).
struct ResetMethod {
  bool kernel_queue_reset = false;
  bool mes_queue_reset = false;
};

// A kernel graphics or compute ring and where it is mapped.
struct KernelRingSlot {
  AmdNavi4xCpRing* ring = nullptr;
  uint32_t pipe = 0, queue = 0;
};

// One hung kernel ring (graphics or compute; the KIQ and MES rings are recovered by restarting MES, 7.4): reset, restore, map, ring test.
[[nodiscard]] QueueResetStatus recover_kernel_ring(ResetContext& context, AmdNavi4xMes& mes, const KernelRingSlot& slot,
                                                   const ResetMethod& method);

// A graphics pipe (register form): every ring of `rings` (all on that pipe) unmapped, the pipe reset for the hung ring `hung`, then
// every ring restored and mapped again.
[[nodiscard]] QueueResetStatus recover_gfx_pipe(ResetContext& context, AmdNavi4xMes& mes, const KernelRingSlot& hung,
                                                ArrayView<const KernelRingSlot> rings);
// A compute pipe (register form) the same way, with the start-address check.
[[nodiscard]] QueueResetStatus recover_compute_pipe(ResetContext& context, AmdNavi4xMes& mes, uint32_t pipe, uint64_t start,
                                                    ArrayView<const KernelRingSlot> rings);

}  // namespace hardware::amd_navi4x
