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

// The command processor of GC 10.3 (docs/Hardware/AMD/Navi2x.md 7.7, 10.1, 10.2, 4.1, 6; the MQD contents, the KIQ register commit, the
// legacy ring registers, the kernel packets and the ring tests of Navi1x.md 7.8, 7.9, 9.5, 10.2 to 10.7, which Navi2x.md keeps):
//   - the queue layout: the KIQ, two kernel graphics rings (ME 0, pipes 0 and 1, doorbells 0x8B / 0x8C), up to eight compute rings on
//     ME 1 spread over its four pipes of four queues (doorbells 0x003-0x00A), each with a 2048-byte EOP buffer;
//   - the compute MQD (also the KIQ's) and the graphics MQD of Navi2x.Packets.md 3.1 / 3.3, with the backup copy kept for a reset;
//   - the KIQ commit by register writes, the legacy CP_RB0 / CP_RB1 programming, SET_RESOURCES (queue mask, cleaner shader) and
//     MAP_QUEUES of every ring, the clear state on ring 0, the ring and indirect-buffer tests;
//   - register access through a ring (6): the HDP flush and the VM flush (binding a page table to a VMID) as write-then-wait packet pairs
//     on graphics and compute rings, and the KIQ flush of a hub; on GC 10.3 the pair is used with every firmware;
//   - graphics preemption (UNMAP_QUEUES action 3) and the orderly stop, with the Van Gogh order of 7.3 (un-gate power gating first).
//
// The rings are AmdgpuCore's AmdCoreRing objects (write-back slots, padding, commit through the 64-bit doorbell or the write-pointer
// registers) and the KIQ is AmdCoreKiq; the caller owns them and their memory. Bring-up (start) and stop run with nothing else using
// the rings; submissions after that are serialized per ring by the ring's owner (AmdgpuCore's scheduler).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xCpPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xHub.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

// --- 4.1 and 7.7: the queue layout -------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kKiqDoorbell = 0x000;                 // 64-bit doorbell numbers; the slot index is twice the number
inline constexpr uint32_t kComputeDoorbellFirst = 0x003;
inline constexpr uint32_t kGfxDoorbells[2] = {0x08B, 0x08C};
inline constexpr uint32_t kLastUserQueueDoorbell = 0x08A;       // Navi1x.md 10.3 step 5: upper end of the MEC doorbell range
constexpr uint32_t cp_doorbell_slot(uint32_t number) { return number * 2; }
inline constexpr uint32_t kGfxRings = 2;
inline constexpr uint32_t kMaxComputeRings = 8;
inline constexpr uint32_t kComputePipes = 4;                    // ME 1
inline constexpr uint32_t kComputeQueuesPerPipe = 4;            // GC 10.3 (GFX10.1: 8)
inline constexpr uint32_t kKernelComputeMe = 1;
inline constexpr uint32_t kEopBytes = 2048;
inline constexpr uint32_t kKernelRingWords = 1024;
inline constexpr uint32_t kMqdAlignment = 4096;
inline constexpr uint32_t kCpRingMinWords = 256;                // the 256-word padding granule of 10.1
inline constexpr uint32_t kCpRingMaxWords = 1u << 20;
inline constexpr uint32_t kComputeMqdHeader = 0xC0310800u;
inline constexpr uint32_t kPersistentPreloadSize = 0x53;
inline constexpr uint32_t kMinIbAvailSize = 3;
inline constexpr uint32_t kRptrBlockSize = 9;                   // log2(4096 / 4) - 1
inline constexpr uint32_t kHighPriorityPipe = 2, kHighPriorityQueue = 15;
inline constexpr uint32_t kRingTestOld = 0xCAFEDEADu, kRingTestNew = 0xDEADBEEFu;
inline constexpr uint32_t kCpPolls = 100'000;                   // 1 us steps, 100 ms (10.2, 10.3, 10.7)
inline constexpr uint32_t kWriteWaitInterval = 0x20;

// Where a kernel compute ring sits: spread over the four pipes of ME 1 before a pipe's second queue is used (Navi1x.md 10.9).
struct QueueLocation {
  uint32_t me = 0, pipe = 0, queue = 0;
};
constexpr QueueLocation compute_ring_location(uint32_t ring) {
  return QueueLocation{kKernelComputeMe, ring % kComputePipes, ring / kComputePipes};
}
// The KIQ: ME 1, the last pipe, the first queue there that no compute ring uses (queue 0 with up to three compute rings).
constexpr QueueLocation kiq_location(uint32_t compute_rings) {
  // The compute rings on the last pipe are rings 3, 7, ...: queues 0, 1, ...
  const uint32_t used = compute_rings >= kComputePipes ? (compute_rings - kComputePipes) / kComputePipes + 1 : 0;
  return QueueLocation{kKernelComputeMe, kComputePipes - 1, used};
}
// The SET_RESOURCES queue-mask bit of a compute queue: one bit per queue in (MEC, pipe, queue) order with 4 queues per pipe on GC 10.3.
constexpr uint32_t compute_queue_mask_bit(const QueueLocation& q) {
  return (q.me - 1) * kComputePipes * kComputeQueuesPerPipe + q.pipe * kComputeQueuesPerPipe + q.queue;
}
// Navi1x.md 10.4: the HDP-flush reference/mask bit of a ring: graphics pipe p CP0 << p, compute ME 1 pipe p CP2 << p (ME 2: CP6 << p),
// the KIQ CP9.
enum class CpRingKind : uint8_t { kGfx, kCompute, kKiq };
constexpr uint32_t hdp_flush_bit(CpRingKind kind, const QueueLocation& q) {
  return kind == CpRingKind::kGfx ? 1u << (q.pipe & 1) : kind == CpRingKind::kKiq ? 1u << 9 : 1u << ((q.me == 2 ? 6 : 2) + (q.pipe & 3));
}

enum class CpStatus : uint8_t {
  kOk,
  kBadArgument,     // a ring, MQD, EOP buffer or address the hardware cannot take
  kDeviceLost,      // a register read all-ones
  kTimeout,         // a dequeue, CP_STAT, ring test or preemption fence that did not complete within 100 ms
  kKiqFailed,       // the KIQ refused or did not complete a request
  kRingFull,        // the ring has no room for the packets
  kRingTestFailed,  // SCRATCH_REG0 never took the ring's value
  kIbTestFailed,    // the indirect buffer's write did not arrive (fence came, memory unchanged)
  kNotRunning,      // the command processor was not started
};
const char* cp_status_name(CpStatus status);

// --- MQDs (Navi1x.md 10.2, Navi2x.Packets.md 3.1 / 3.3) ---------------------------------------------------------------------------------
// The registers whose reset value an MQD field keeps ("reset default with ..."): read with the queue selected before the MQD is built.
struct ComputeQueueDefaults {
  uint32_t eop_control = 0, pq_doorbell_control = 0, mqd_control = 0, pq_control = 0, persistent_state = 0, ib_control = 0, quantum = 0;
};
struct ComputeMqdInput {
  uint64_t mqd_gpu = 0;        // 4 KiB aligned
  uint64_t ring_gpu = 0;       // 256-byte aligned
  uint32_t ring_words = 0;     // a power of two, kCpRingMinWords .. kCpRingMaxWords
  uint64_t eop_gpu = 0;        // 256-byte aligned, kEopBytes
  uint64_t rptr_gpu = 0;       // write-back slots, 4-byte aligned
  uint64_t wptr_gpu = 0;
  bool use_doorbell = false;
  uint32_t doorbell_slot = 0;  // 32-bit slot index
  bool high_priority = false;  // pipe priority 2, queue priority 15, TUNNEL_DISPATCH
  bool active = false;         // 1 for the KIQ (committed by register writes), 0 for a queue the KIQ maps
};
[[nodiscard]] bool build_compute_mqd(const ComputeMqdInput& input, const ComputeQueueDefaults& defaults, ArrayView<uint32_t> mqd);

struct GfxQueueDefaults {
  uint32_t mqd_control = 0, queue_priority = 0, quantum = 0, cntl = 0, doorbell_control = 0;
};
struct GfxMqdInput {
  uint64_t mqd_gpu = 0;
  uint64_t ring_gpu = 0;
  uint32_t ring_words = 0;
  uint64_t rptr_gpu = 0;
  uint64_t wptr_gpu = 0;
  bool use_doorbell = false;
  uint32_t doorbell_slot = 0;
  uint32_t priority_level = 0;   // Navi1x.md 10.9: 0, or 1 for a queue of the maximum priority
};
[[nodiscard]] bool build_gfx_mqd(const GfxMqdInput& input, const GfxQueueDefaults& defaults, ArrayView<uint32_t> mqd);

// --- bring-up configuration -------------------------------------------------------------------------------------------------------------
struct CpQueueMemory {
  ArrayView<uint32_t> mqd;      // CPU view of the MQD (512 words)
  uint64_t mqd_gpu = 0;         // 4 KiB aligned, GART
  ArrayView<uint32_t> backup;   // 512 words: the initialised MQD, kept for a reset (Navi1x.md 10.2)
  uint64_t eop_gpu = 0;         // compute queues and the KIQ: kEopBytes, 256-byte aligned
};
struct CpQueue {
  amd_core::AmdCoreRing* ring = nullptr;   // initialized (init()) by the caller; not owned
  CpQueueMemory memory;
};
struct CpConfig {
  CpQueue kiq;                         // ring type kKiq, doorbell kKiqDoorbell
  CpQueue gfx[kGfxRings];              // ring type kGfx, doorbells 0x8B / 0x8C (legacy rings may use the write-pointer registers)
  uint32_t gfx_rings = kGfxRings;      // 1 or 2
  CpQueue compute[kMaxComputeRings];   // ring type kCompute, doorbells 0x003 + i
  uint32_t compute_rings = 0;
  bool legacy_gfx = false;             // program CP_RB0 / CP_RB1 instead of mapping graphics MQDs
  bool virtual_function = false;
  uint64_t cleaner_shader_gpu = 0;     // 256-byte aligned, 0 when the firmware gate of 7.10 is not met
};

// Van Gogh's shutdown order (7.3) needs power gating undone first; the power-gating owner does it.
class ICpShutdownHooks {
 public:
  // Un-gates graphics power gating (15.4: GFXOFF disallowed, then GFX_POWER_GATING_ENABLE cleared in safe mode).
  [[nodiscard]] virtual bool ungate_power() = 0;

 protected:
  constexpr ICpShutdownHooks() = default;
  ~ICpShutdownHooks() = default;
};

// IB-test memory: a slot the IB writes, and the IB itself (both GART).
struct IbTestMemory {
  ArrayView<uint32_t> slot;   // 1 word
  uint64_t slot_gpu = 0;
  ArrayView<uint32_t> ib;     // at least 8 words
  uint64_t ib_gpu = 0;        // 256-byte aligned
};

class AmdNavi2xCp {
 public:
  AmdNavi2xCp(AmdNavi2xGfx& gfx, amd_core::AmdCoreKiq& kiq) : gfx_(gfx), kiq_(kiq) {}
  AmdNavi2xCp(const AmdNavi2xCp&) = delete;
  AmdNavi2xCp& operator=(const AmdNavi2xCp&) = delete;

  // 7.7 sequence: halt both engines, select and commit the KIQ, release compute and graphics, SET_RESOURCES, MAP_QUEUES of the compute
  // rings, the graphics rings (mapped MQDs or legacy registers), CP_MAX_CONTEXT / CP_DEVICE_ID and the clear state, then the ring test of
  // every ring. Everything in `config` is checked before the first register write. A ring whose test fails is marked not ready and the
  // start fails with kRingTestFailed (the others stay running). A failure before the ring tests marks every ring not ready and halts both
  // engines again.
  [[nodiscard]] CpStatus start(const CpConfig& config);
  bool running() const { return running_; }

  // Navi1x.md 10.6: 0xCAFEDEAD to SCRATCH_REG0 by MMIO, SET_UCONFIG_REG of 0xDEADBEEF on the ring, poll 1 us / 100 ms.
  [[nodiscard]] CpStatus ring_test(amd_core::AmdCoreRing& ring);
  // Navi1x.md 10.6: the slot holds 0xCAFEDEAD, an IB stores 0xDEADBEEF to it, the ring runs the IB and fences; wait up to `timeout_us`.
  [[nodiscard]] CpStatus ib_test(amd_core::AmdCoreRing& ring, amd_core::AmdCoreFences& fences, const IbTestMemory& memory,
                                 uint64_t timeout_us = 100'000);

  // 10.2: graphics preemption of ring `pipe` through the KIQ (UNMAP_QUEUES action 3 with a trailing fence of `sequence` to the slot),
  // then the slot is polled (1 us, 100 ms).
  [[nodiscard]] CpStatus preempt_gfx(uint32_t pipe, ArrayView<uint32_t> fence_slot, uint64_t fence_gpu, uint32_t sequence);

  // The orderly stop: on Van Gogh power gating is undone first (7.3); then every compute and graphics queue is unmapped through the KIQ
  // (compute: action reset, graphics: preempt), legacy rings are deactivated, and both engines are halted. `hooks` may be null except on
  // Van Gogh. The first failure is returned; the halts are still written.
  [[nodiscard]] CpStatus stop(ICpShutdownHooks* hooks);

  // The configuration start() ran with.
  const CpConfig& config() const { return config_; }

  // Reads the reset-default registers of a compute or graphics queue (the queue is selected while they are read).
  ComputeQueueDefaults read_compute_defaults(const QueueLocation& q);
  GfxQueueDefaults read_gfx_defaults(uint32_t pipe);
  // Navi1x.md 10.3: commits an initialised compute MQD (the KIQ's) to the queue's registers. `use_doorbell` adds the MEC doorbell range
  // and CP_PQ_STATUS.DOORBELL_ENABLE.
  [[nodiscard]] CpStatus commit_kiq(const QueueLocation& q, ArrayView<const uint32_t> mqd, bool use_doorbell, bool virtual_function);
  // Navi1x.md 7.9 for one legacy graphics ring (pipe 0: CP_RB0_*, pipe 1: CP_RB1_* with PIPEID 1 selected; pipe 0 is selected again).
  [[nodiscard]] CpStatus program_legacy_ring(uint32_t pipe, amd_core::AmdCoreRing& ring);

 private:
  [[nodiscard]] CpStatus check(const CpConfig& config) const;
  // Steps 1 to 6 of start(); abandon_start() undoes them when one fails.
  [[nodiscard]] CpStatus bring_up(const CpConfig& config);
  void abandon_start();
  [[nodiscard]] CpStatus send_clear_state();
  [[nodiscard]] CpStatus map(const CpQueue& queue, const QueueLocation& q, amd_core::KiqEngine engine);
  static void copy_words(ArrayView<uint32_t> to, ArrayView<const uint32_t> from);

  AmdNavi2xGfx& gfx_;
  amd_core::AmdCoreKiq& kiq_;
  CpConfig config_;
  bool running_ = false;
};

// --- register access through a ring (6; Navi1x.md 6.6, 9.5, 10.4) -----------------------------------------------------------------------
// The HDP flush of a ring: WAIT_REG_MEM operation 1 on the NBIO flush request / done registers with the ring's bit, PFP on graphics.
void emit_hdp_flush(amd_core::AmdCorePm4Writer& writer, CpRingKind kind, const QueueLocation& q, uint32_t flush_req_word,
                    uint32_t flush_done_word);
// Binding a page table to a VMID from a ring (Navi1x.md 9.5): MMHUB semaphore wait, CONTEXTn base, request / acknowledge pair on
// `engine` (0-16: the ring's own engine), semaphore release, and PFP_SYNC_ME on a graphics ring. False (the writer refused) on a VMID or
// engine out of range, an address the base registers cannot hold or a register the hub lacks.
[[nodiscard]] bool emit_vm_flush(amd_core::AmdCorePm4Writer& writer, const AmdNavi2xHub& hub, uint32_t vmid, uint32_t engine, uint64_t pde,
                                 CpRingKind kind);
// The kernel's flush of a hub through the KIQ once it runs (Navi1x.md 9.5): one write-then-wait on engine 17, no semaphore.
[[nodiscard]] amd_core::KiqStatus kiq_flush_hub(amd_core::AmdCoreKiq& kiq, const AmdNavi2xHub& hub, uint32_t vmid, bool can_sleep = true);

}  // namespace hardware::amd_navi2x
