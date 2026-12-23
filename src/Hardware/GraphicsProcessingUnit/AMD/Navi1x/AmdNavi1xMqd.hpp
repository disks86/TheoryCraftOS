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

// The memory queue descriptors of Navi 1x (docs/Hardware/AMD/Navi1x.md 10.2), the KIQ commit by register writes (10.3), and the queue
// resets of 10.7. An MQD is the 512-dword image of a queue's registers (layout: AmdNavi1xStructures.hpp, generated from
// Navi1x.Structures.md) in a 4 KiB-aligned GART buffer; the init functions fill a CPU view of it from the queue's addresses. The KIQ
// cannot map itself, so commit_kiq() writes its MQD into the CP_HQD_* registers under the queue select of 6.3; every other queue is mapped
// by the KIQ with MAP_QUEUES (AmdNavi1xKiq).
//
// Two fields start from the register's reset default (10.2: CP_HQD_PERSISTENT_STATE, CP_HQD_IB_CONTROL); read_compute_defaults() reads
// them with the queue selected before the queue is first used.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStructures.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi1x {

// CP_PQ_WPTR_POLL_CNTL and CP_PQ_STATUS (10.3 steps 1 and 6) are not in Navi1x.KernelRegisters.md. Their GC 10 positions are taken from
// the sibling companion Navi2x.KernelRegisters.md (GC 10.3, the same CP register block): segment 0 words 0x1E23 and 0x1E58, EN [31] and
// DOORBELL_ENABLE [1] (see the status file's open gaps).
inline constexpr uint32_t kCpPqWptrPollCntl = 4 * (reg::gc::kSegmentBases[0] + 0x1E23);
inline constexpr driver::RegisterField kCpPqWptrPollCntl_En{31, 1};
inline constexpr uint32_t kCpPqStatus = 4 * (reg::gc::kSegmentBases[0] + 0x1E58);
inline constexpr driver::RegisterField kCpPqStatus_DoorbellEnable{1, 1};
static_assert(kCpPqWptrPollCntl == 0x0C20C && kCpPqStatus == 0x0C2E0, "the MMIO offsets of the Navi2x companion");

inline constexpr uint32_t kMqdBytes = 4096;            // the buffer (the structure is 2048 bytes)
inline constexpr uint32_t kEopBytes = 2048;            // 7.8: one EOP buffer per compute queue
inline constexpr uint32_t kComputeMqdHeader = 0xC0310800u;
inline constexpr uint32_t kEopSize = 8;                // log2(2048 / 4) - 1
inline constexpr uint32_t kRptrBlockSize = 9;          // log2(4096 / 4) - 1
inline constexpr uint32_t kPreloadSize = 0x53;
inline constexpr uint32_t kMinIbAvailSize = 3;
inline constexpr uint32_t kQueueTimeoutUs = 100'000;   // 10.3 step 2, 10.7
inline constexpr uint32_t kLastUserComputeDoorbell = 0x08A;

struct ComputeQueueSetup {
  uint64_t mqd_address = 0;       // GART, 4 KiB aligned
  uint64_t eop_address = 0;       // 256-byte aligned (the field takes address >> 8)
  uint64_t ring_address = 0;      // 256-byte aligned
  uint32_t ring_bytes = 0;        // a power of two, at least 1 KiB
  uint64_t rptr_address = 0;      // read-pointer report slot, 4-byte aligned
  uint64_t wptr_address = 0;      // write-pointer poll slot, 8-byte aligned (CP_HQD_PQ_WPTR_POLL_ADDR [31:3])
  bool use_doorbell = false;
  uint32_t doorbell_slot = 0;     // 32-bit slot index (doorbell number * 2)
  bool high_priority = false;     // TUNNEL_DISPATCH, pipe priority 2, queue priority 15
  bool kiq = false;               // cp_hqd_active 1 (committed by register writes); 0 for a queue mapped with MAP_QUEUES
};

// The reset defaults of the two fields 10.2 builds from them.
struct ComputeDefaults {
  uint32_t persistent_state = 0;
  uint32_t ib_control = 0;
};
// Reads CP_HQD_PERSISTENT_STATE and CP_HQD_IB_CONTROL with (me, pipe, queue) selected.
ComputeDefaults read_compute_defaults(AmdNavi1xGc& gc, uint32_t me, uint32_t pipe, uint32_t queue);

struct GfxQueueSetup {
  uint64_t mqd_address = 0;       // 4 KiB aligned
  uint64_t ring_address = 0;      // 256-byte aligned
  uint32_t ring_bytes = 0;        // a power of two, at least 1 KiB
  uint64_t rptr_address = 0;      // 4-byte aligned
  uint64_t wptr_address = 0;      // 4-byte aligned
  bool use_doorbell = false;
  uint32_t doorbell_slot = 0;
  bool maximum_priority = false;  // 10.9: a queue created with the maximum queue priority (15) gets PRIORITY_LEVEL 1, every other 0
};

// Fill `mqd` (at least 512 dwords; the rest of the structure is zeroed). False, and `mqd` untouched, on a bad setup.
[[nodiscard]] bool init_compute_mqd(ArrayView<uint32_t> mqd, const ComputeQueueSetup& setup, const ComputeDefaults& defaults);
[[nodiscard]] bool init_gfx_mqd(ArrayView<uint32_t> mqd, const GfxQueueSetup& setup);

enum class QueueStatus : uint8_t {
  kOk,
  kBadArgument,   // queue coordinates out of range, or an MQD view shorter than the structure: nothing written
  kTimeout,       // CP_HQD_ACTIVE (CP_GFX_HQD_ACTIVE) stayed set for 100 ms; the queue was deselected
};

// 10.3: commits the KIQ's MQD to the registers of (me, pipe, queue). `kiq_doorbell` is its 64-bit doorbell number (4.1: 0) when
// `use_doorbell`. A virtual function first writes CP_HQD_ACTIVE = 0.
[[nodiscard]] QueueStatus commit_kiq(AmdNavi1xGc& gc, ArrayView<const uint32_t> mqd, uint32_t me, uint32_t pipe, uint32_t queue,
                                     bool use_doorbell, uint32_t kiq_doorbell, bool virtual_function);

// 10.7 compute queue reset (register part): DEQUEUE_REQUEST = 2 and SPI_COMPUTE_QUEUE_RESET = 1 with the queue selected, then CP_HQD_ACTIVE
// clear. The caller then unmaps, re-initialises and re-maps the queue.
[[nodiscard]] QueueStatus reset_compute_queue(AmdNavi1xGc& gc, uint32_t me, uint32_t pipe, uint32_t queue);
// 10.7 graphics queue reset: CP_VMID_RESET with RESET_REQUEST = 1 << vmid and PIPEn_QUEUES = 1 << queue under SE broadcast, then
// CP_GFX_HQD_ACTIVE clear with the queue selected.
[[nodiscard]] QueueStatus reset_gfx_queue(AmdNavi1xGc& gc, uint32_t pipe, uint32_t queue, uint32_t vmid);

}  // namespace hardware::amd_navi1x
