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

// The GFX9 command-processor queues of docs/Hardware/AMD/Vega.md section 10:
//   - the queue placement of 10.1 (kernel compute ring i on MEC1 pipe i mod 4, queue (i / 4) mod 8; the KIQ on MEC2 pipe 1 queue 0) and
//     the SET_RESOURCES queue mask;
//   - the compute queue descriptor (MQD, 10.5, layout Vega.Structures.md `v9_mqd_allocation`) built with the queue selected, with the
//     saved copy restored after a reset or suspend;
//   - the KIQ bring-up of 10.6 (RLC_CP_SCHEDULERS, the MQD, the HQD registers through the RLC path of 6.2) and its fini;
//   - the mapping of the kernel compute queues on the KIQ ring (SET_RESOURCES, MAP_QUEUES) through AmdgpuCore's AmdCoreKiq;
//   - the graphics ring start of 10.3 (steps 1-9; step 10, the preamble, belongs to the clear-state buffer of 7.9);
//   - the single-queue recovery of 10.8 (soft recovery, compute queue reset) and the high-priority wave limit of 10.9.
//
// Locking: every HQD access happens inside an AmdGfx9Gc::QueueSelection, which holds the GRBM_GFX_CNTL lock for its lifetime; the MQD
// memory belongs to the caller (one queue's MQD is built by one caller at a time). No state of its own.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Structures.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kMecCount = 2;                 // 10.1: every GC 9 part of the document
inline constexpr uint32_t kPipesPerMec = 4;
inline constexpr uint32_t kQueuesPerPipe = 8;
inline constexpr uint32_t kMaxKernelComputeRings = 8;
inline constexpr uint32_t kEopBytes = 4096;              // 10.1: 4 KiB EOP buffer per kernel compute ring
inline constexpr uint32_t kMinRingBytes = 4096;          // 10.1: the CP needs at least 4 KiB
inline constexpr uint32_t kMqdHeader = 0xC0310800u;      // 10.5
inline constexpr uint32_t kPreloadSize = 0x53;
inline constexpr uint32_t kPipePriorityHigh = 2, kQueuePriorityMaximum = 15;
inline constexpr uint32_t kRingRptrBlockSize = 9;        // log2(4096 / 4) - 1
inline constexpr uint32_t kRingEopSize = 9;              // log2(4096 / 4) - 1
inline constexpr uint32_t kKiqFiniDoorbellControl = 0x40000000u;   // 10.6 fini: DOORBELL_EN alone, then 0
inline constexpr uint64_t kCpAddressLimit = 1ull << 48;  // the widest address the HQD registers take (8 bits above bit 40, 16 above 32)
inline constexpr uint32_t kGfxRingDelayUs = 1000;        // 10.3 step 6
inline constexpr uint32_t kWaveLimitGfx = 0x1F, kWaveLimitGfxDefault = 0x07FFFFFFu, kWaveLimitCs = 1, kWaveLimitCsDefault = 0x7F;
inline constexpr uint32_t kWaveLimitWords = 5 * kPipesPerMec;   // one WRITE_DATA per register

// A queue as GRBM_GFX_CNTL names it: ME 1 = MEC1, 2 = MEC2.
struct QueuePlace {
  uint32_t me = 1, pipe = 0, queue = 0;
  constexpr bool operator==(const QueuePlace& other) const { return me == other.me && pipe == other.pipe && queue == other.queue; }
};
// 10.1: kernel compute ring `ring` (0..7).
constexpr QueuePlace kernel_compute_queue(uint32_t ring) { return QueuePlace{1, ring % kPipesPerMec, (ring / kPipesPerMec) % kQueuesPerPipe}; }
// 10.1: the KIQ, MEC2 pipe 1 queue 0.
inline constexpr QueuePlace kKiqQueue{2, 1, 0};
// 10.6 SET_RESOURCES: bit (mec x 4 + pipe) x 8 + queue for the first `rings` kernel compute rings (mec 0 = MEC1).
uint64_t kernel_queue_mask(uint32_t rings);
// 10.6 step 1: RLC_CP_SCHEDULERS with its low byte replaced by (me << 5) | (pipe << 3) | queue | 0x80.
constexpr uint32_t rlc_cp_schedulers_value(uint32_t old, const QueuePlace& kiq) {
  return (old & ~0xFFu) | ((kiq.me << 5) | (kiq.pipe << 3) | kiq.queue | 0x80u);
}
// log2 of a power of two; 0xFFFFFFFF for anything else.
constexpr uint32_t exact_log2(uint64_t value) {
  return (value == 0 || (value & (value - 1)) != 0) ? 0xFFFFFFFFu : static_cast<uint32_t>(__builtin_ctzll(value));
}

// What a kernel queue's MQD is built from (10.5). Addresses are GPU addresses.
struct MqdParams {
  uint64_t mqd_address = 0;          // the v9_mqd_allocation, 4-byte aligned (in practice a page)
  uint64_t eop_address = 0;          // 256-byte aligned, kEopBytes long
  uint64_t ring_address = 0;         // 256-byte aligned
  uint32_t ring_bytes = 0;           // a power of two, at least kMinRingBytes
  uint64_t rptr_address = 0;         // read-pointer write-back slot (4-byte aligned)
  uint64_t wptr_poll_address = 0;    // write-pointer poll slot (8-byte aligned: CP_HQD_PQ_WPTR_POLL_ADDR starts at bit 3)
  uint32_t doorbell_dword = 0;       // the ring's doorbell (dword index, 4.3)
  bool high_priority = false;        // 10.1 ring 0 when there is more than one ring
};
// Whether the MQD is built anew or the saved copy is put back (10.5 last paragraph, 10.6 step 2).
enum class MqdMode : uint8_t { kFresh, kRestore };

// 10.6 step 3.5: the MEC doorbell range.
struct MecDoorbellRange {
  uint32_t kiq_doorbell = 0;         // 4.3 index (64-bit units)
  uint32_t user_queue_end = 0;       // 4.3 index
  bool enlarged = false;             // GC 9.3.0 with new enough ME firmware (8.3: enlarged_mec_doorbell_range)
  uint64_t aperture_bytes = 0;       // the doorbell BAR size, for the enlarged range
};

// 10.3: the graphics ring.
struct GfxRingParams {
  uint64_t ring_address = 0;         // 256-byte aligned
  uint32_t ring_bytes = 0;           // a power of two, at least kMinRingBytes
  uint64_t rptr_address = 0;         // 4-byte aligned
  uint64_t wptr_poll_address = 0;    // 4-byte aligned
  bool use_doorbell = true;
  uint32_t doorbell_dword = 0;       // gfx_ring0 << 1
};

// A kernel compute queue as the KIQ maps it (10.6 "Mapping the kernel compute queues").
struct KernelQueue {
  QueuePlace place;
  uint32_t doorbell_dword = 0;
  uint64_t mqd_address = 0;
  uint64_t wptr_poll_address = 0;
};
// The MAP_QUEUES request of 10.6 step 2: ME 0 for MEC1, 1 for MEC2; normal compute queue, one queue, VMID 0.
amd_core::MapQueue map_request(const KernelQueue& queue);

class AmdGfx9Cp {
 public:
  explicit AmdGfx9Cp(AmdGfx9Gc& gc) : gc_(gc) {}
  AmdGfx9Cp(const AmdGfx9Cp&) = delete;
  AmdGfx9Cp& operator=(const AmdGfx9Cp&) = delete;

  // 10.5: builds the MQD of a kernel compute queue (or the KIQ when `place` is kKiqQueue) in `allocation` (at least
  // structs::mqd_allocation::kWords words) with the queue selected, reading the "reg" fields from the registers. kRestore copies `backup`
  // back instead (when it holds a saved MQD, i.e. a non-zero cp_hqd_pq_control), zeroes the write pointer and fills `ring_words` with
  // NOPs; kFresh, and kRestore without a saved copy, build it and then save it into `backup` (which may be empty: no copy is kept).
  // kBadArgument (nothing written) for an address or size the registers cannot take.
  [[nodiscard]] GcStatus init_mqd(const QueuePlace& place, const MqdParams& params, MqdMode mode, ArrayView<uint32_t> allocation,
                                  ArrayView<uint32_t> backup, ArrayView<uint32_t> ring_words);

  // 10.6 steps 1-4: tells the RLC which queue is the KIQ, builds (or restores) its MQD and programs its HQD from it.
  [[nodiscard]] GcStatus kiq_init(const MqdParams& params, const MecDoorbellRange& range, MqdMode mode, ArrayView<uint32_t> allocation,
                                  ArrayView<uint32_t> backup, ArrayView<uint32_t> ring_words);
  // 10.6 KIQ fini. kTimeout when the queue did not go inactive (CP_HQD_ACTIVE was then cleared by hand); the rest of the sequence ran.
  [[nodiscard]] GcStatus kiq_fini();

  // 10.6 "Mapping the kernel compute queues": SET_RESOURCES for the queues, then one MAP_QUEUES each (the caller tests the rings).
  // kBadRequest for an empty list, more than kMaxKernelComputeRings queues or a queue outside the MECs.
  [[nodiscard]] static amd_core::KiqStatus map_kernel_queues(amd_core::AmdCoreKiq& kiq, ArrayView<const KernelQueue> queues,
                                                             uint64_t cleaner_shader_address);

  // 10.3 steps 1-9. kBadArgument on a compute-only chip or for an address or size the registers cannot take.
  [[nodiscard]] GcStatus gfx_ring_start(const GfxRingParams& params);

  // 10.8 soft recovery: kills the waves of `vmid` (1..15) in RLC safe mode.
  [[nodiscard]] GcStatus soft_recovery(uint32_t vmid);
  // 10.8 compute queue reset: KIQ UNMAP_QUEUES with RESET_QUEUES, the queue polled inactive in safe mode, the MQD rebuilt and mapped
  // again. The caller tests the ring afterwards. kStillActive when the queue stays active (the MQD is then left as it was, nothing is
  // mapped).
  enum class ResetResult : uint8_t { kOk, kKiqFailed, kStillActive, kSafeModeFailed, kBadArgument };
  [[nodiscard]] ResetResult reset_compute_queue(amd_core::AmdCoreKiq& kiq, const KernelQueue& queue, const MqdParams& params,
                                                ArrayView<uint32_t> allocation, ArrayView<uint32_t> ring_words);
  // 10.8 graphics queue reset by VMID, step 1: CP_VMID_RESET.RESET_REQUEST = 1 << vmid through the KIQ (then its fence). Steps 2-3 are
  // packets on the graphics ring.
  [[nodiscard]] amd_core::KiqStatus request_vmid_reset(amd_core::AmdCoreKiq& kiq, uint32_t vmid);

  // 10.9 wave limit, as register writes on the compute ring of MEC1 pipe `pipe` (WRITE_DATA, engine ME, write confirm): while its
  // high-priority job runs SPI_WCL_PIPE_PERCENT_GFX = 0x1F and SPI_WCL_PIPE_PERCENT_CSn = 1 for every other pipe; `enable` false writes the
  // register defaults back (0x07FFFFFF and 0x7F, Vega.Mi300.md 8.6 gives them). False (the writer refused) for pipe > 3.
  [[nodiscard]] bool emit_wave_limit(amd_core::AmdCorePm4Writer& writer, uint32_t pipe, bool enable);

 private:
  // The MQD fields of 10.5 into `mqd`, with the queue selected.
  void fill_mqd(const QueuePlace& place, const MqdParams& params, ArrayView<uint32_t> allocation);
  // 10.6 step 3 (the KIQ selected).
  [[nodiscard]] GcStatus program_hqd(ArrayView<const uint32_t> mqd, const MecDoorbellRange& range);
  [[nodiscard]] GcStatus write_from_mqd(reg::Reg r, ArrayView<const uint32_t> mqd, uint32_t field);
  [[nodiscard]] GcStatus build_or_restore(const QueuePlace& place, const MqdParams& params, MqdMode mode, ArrayView<uint32_t> allocation,
                                          ArrayView<uint32_t> backup, ArrayView<uint32_t> ring_words);

  AmdGfx9Gc& gc_;
};

[[nodiscard]] bool valid_mqd_params(const MqdParams& params);
// Everything init_mqd / kiq_init check before touching a register: the place, the addresses and sizes, the allocation and backup sizes.
[[nodiscard]] bool valid_mqd_request(const QueuePlace& place, const MqdParams& params, ArrayView<const uint32_t> allocation,
                                     ArrayView<const uint32_t> backup);

}  // namespace hardware::amd_gfx9
