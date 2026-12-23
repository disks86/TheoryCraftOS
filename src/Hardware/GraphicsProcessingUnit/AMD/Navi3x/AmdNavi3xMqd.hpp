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

// Queue descriptors and the MES pipes of GC 11 (Navi3x.md 7.5, 10.3):
//   - the gfx and compute MQDs (v11_gfx_mqd, v11_compute_mqd; field indices generated from Navi3x.MesApi.md by generate_mqd.py) filled
//     from a queue description, for kernel queues, user queues and the MES pipes' own queues;
//   - a compute-style HQD programmed directly from its MQD with (ME, pipe, queue) selected (the KIQ pipe, or the scheduler pipe before
//     a KIQ exists);
//   - the MES pipes' enable and disable sequences, their program counters, the KIQ entry of RLC_CP_SCHEDULERS and the version word.
//
// The MQD memory is the caller's (GPU-visible, the CPU view given here). Like AmdNavi3xGc nothing here locks; every function that selects
// a bank in GRBM_GFX_CNTL selects 0 again before it returns.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqdLayout.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

enum class MqdError : uint8_t {
  None,
  TooSmall,       // the MQD view is shorter than the layout
  BadRing,        // ring size not a power of two of at least 32 bytes / 8 words, or too large for the size field
  BadAddress,     // an address beyond 48 bits, or not aligned as its field needs
  BadEop,         // EOP buffer size not a power of two of at least 8 bytes, or too large
  BadDoorbell,    // doorbell slot does not fit DOORBELL_OFFSET
};
const char* mqd_error_name(MqdError error);

// Reset defaults the descriptors start from (section 5, GC 11.0.0 header).
inline constexpr uint32_t kGfxMqdControlDefault = 0x00000100, kGfxHqdQuantumDefault = 0x00000A01, kGfxHqdCntlDefault = 0x00A00000;
inline constexpr uint32_t kHqdEopControlDefault = 0x00000006, kMqdControlDefault = 0x00000100, kHqdPqControlDefault = 0x00308509;
inline constexpr uint32_t kHqdPersistentStateDefault = 0x0BE05501, kHqdIbControlDefault = 0x00300000;
inline constexpr uint32_t kComputeMqdHeader = 0xC0310800;
// Buffer sizes the firmware expects (10.3).
inline constexpr uint32_t kGfxShadowBytes = 73728, kGfxShadowAlign = 256, kGfxCsaBytes = 484, kGfxCsaAlign = 256;
inline constexpr uint32_t kComputeEopBytes = 2048, kComputeEopAlign = 256, kSdmaCsaBytes = 32, kSdmaCsaAlign = 4;

struct GfxQueueSpec {
  uint64_t mqd_gpu = 0;           // 4-byte aligned
  uint64_t ring_gpu = 0;          // 256-byte aligned
  uint32_t ring_bytes = 0;        // power of two
  uint64_t rptr_report_gpu = 0;   // 4-byte aligned
  uint64_t wptr_poll_gpu = 0;     // 4-byte aligned (the write-pointer shadow)
  uint32_t doorbell_slot = 0;     // 32-bit slot index
  bool kernel_queue = true;       // KMD_QUEUE; a user queue gets RB_NON_PRIV
  bool tmz = false;               // protected content: TMZ_MATCH
  bool high_priority = false;     // PRIORITY_LEVEL 1 (the kernel's pipe 1 queue 0 with two gfx pipes)
  uint64_t shadow_gpu = 0, gds_backup_gpu = 0, csa_gpu = 0, fence_gpu = 0;
};
// Zeroes the first 512 dwords of `mqd` and fills the fields of 10.3.
[[nodiscard]] MqdError build_gfx_mqd(ArrayView<uint32_t> mqd, const GfxQueueSpec& spec);

struct ComputeQueueSpec {
  uint64_t mqd_gpu = 0;
  uint64_t ring_gpu = 0;
  uint32_t ring_bytes = 0;
  uint64_t eop_gpu = 0;           // 256-byte aligned
  uint32_t eop_bytes = kComputeEopBytes;
  uint64_t rptr_report_gpu = 0;   // 4-byte aligned
  uint64_t wptr_poll_gpu = 0;     // 8-byte aligned
  uint32_t doorbell_slot = 0;
  bool kernel_queue = true;       // PRIV_STATE and KMD_QUEUE
  bool tmz = false;
  bool high_priority = false;     // the kernel's high-priority compute ring: pipe priority 2, queue priority 15, TUNNEL_DISPATCH
  uint32_t pipe_priority = 0, queue_priority = 0;   // user queues (ignored when high_priority)
  bool active = false;            // cp_hqd_active = 1: the queue is mapped by register writes
  bool mes_pipe_queue = false;    // the MES pipe's own queue (7.5 step 3): NO_UPDATE_RPTR, RPTR_BLOCK_SIZE 0, active, default IB/IQ/quantum
  uint32_t cu_mask[8] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
  uint64_t fence_gpu = 0;
};
[[nodiscard]] MqdError build_compute_mqd(ArrayView<uint32_t> mqd, const ComputeQueueSpec& spec);

// 7.5 step 3, first case: the HQD registers of (ME `me`, `pipe`, queue `queue`) from a compute MQD, in the documented order, ending with
// CP_HQD_ACTIVE = 1. False (nothing written) for a short MQD or a selector out of range; Unreachable when the BAR does not cover GC.
[[nodiscard]] LoadError program_compute_hqd(AmdNavi3xGc& gc, uint32_t me, uint32_t pipe, uint32_t queue, ArrayView<const uint32_t> mqd);

// --- 7.5 MES pipes -----------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kMesMe = 3;
inline constexpr uint64_t kMesStartWaitUs = 500;
struct MesPipeStart {
  uint64_t start_address = 0;    // mes_uc_start_addr_hi:lo of the pipe's firmware header (bytes)
};
// Disable: both ACTIVE bits cleared, INVALIDATE_ICACHE, both RESET bits and HALT set.
void mes_disable(AmdNavi3xGc& gc);
// Enable: optional event log (CP_MES_MSCRATCH_LO/HI = log address + log size), the pipe resets, each pipe's program counter
// (start >> 2) with (ME 3, pipe) selected, then CP_MES_CNTL = PIPE0_ACTIVE (| PIPE1_ACTIVE with the KIQ), then 500 microseconds.
// `kiq_pipe` null without the MES KIQ.
struct MesEventLog {
  uint64_t gpu = 0;
  uint32_t bytes = 0;
};
[[nodiscard]] LoadError mes_enable(AmdNavi3xGc& gc, driver::ITimeSource& time, const MesPipeStart& scheduler, const MesPipeStart* kiq_pipe,
                                   const MesEventLog* log = nullptr);
// 7.5 step 4: RLC_CP_SCHEDULERS.scheduler1 = 0x80 | (3 << 5) | (1 << 3) | 0 (the MES KIQ); the legacy KIQ uses scheduler0 (ME 1).
inline constexpr uint32_t scheduler_byte(uint32_t me, uint32_t pipe, uint32_t queue) { return 0x80u | (me & 3) << 5 | (pipe & 3) << 3 | (queue & 7); }
void set_kiq_scheduler(AmdNavi3xGc& gc, bool mes_kiq, uint32_t pipe = 1, uint32_t queue = 0);
// 7.5 step 6: CP_MES_GP3_LO with (ME 3, pipe) selected.
amd_core::MesVersion read_mes_version(AmdNavi3xGc& gc, uint32_t pipe);
// 7.5 step 1 (direct load): halt, the instruction and data images through the MES registers (8.8), then enable.
[[nodiscard]] LoadError mes_direct_load_and_enable(AmdNavi3xGc& gc, driver::ITimeSource& time, const uint64_t code[2], const uint64_t data[2],
                                                   const MesPipeStart& scheduler, const MesPipeStart* kiq_pipe);

}  // namespace hardware::amd_navi3x
