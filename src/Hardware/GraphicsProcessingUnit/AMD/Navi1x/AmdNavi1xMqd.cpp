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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xMqd.hpp"

namespace hardware::amd_navi1x {

namespace {
namespace g = reg::gc;
namespace cm = layout::compute_mqd;
namespace gm = layout::gfx_mqd;

constexpr bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t log2_of(uint32_t v) { return static_cast<uint32_t>(__builtin_ctz(v)); }
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// A ring of 1 KiB or more whose size the 6-bit size fields can hold, and the address widths 4 gives (44-bit DMA).
constexpr uint64_t kAddressLimit = uint64_t{1} << 44;
bool ring_ok(uint64_t address, uint32_t bytes) {
  return power_of_two(bytes) && bytes >= 1024 && (address & 0xFF) == 0 && address < kAddressLimit && bytes <= kAddressLimit - address;
}
bool slot_ok(uint64_t address, uint64_t alignment) { return (address & (alignment - 1)) == 0 && address < kAddressLimit; }
bool doorbell_ok(bool use, uint32_t slot) { return !use || slot <= (g::kCpHqdPqDoorbellControl_DoorbellOffset.mask() >> 2); }

// The compute queue coordinates of 7.8: micro engines 1 and 2, 4 pipes each, 8 queues per pipe.
bool compute_queue_ok(uint32_t me, uint32_t pipe, uint32_t queue) { return (me == 1 || me == 2) && pipe < 4 && queue < 8; }
}  // namespace

ComputeDefaults read_compute_defaults(AmdNavi1xGc& gc, uint32_t me, uint32_t pipe, uint32_t queue) {
  ComputeDefaults d;
  gc.with_queue(me, pipe, queue, 0, [&] {
    d.persistent_state = gc.read(g::kCpHqdPersistentState);
    d.ib_control = gc.read(g::kCpHqdIbControl);
  });
  return d;
}

bool init_compute_mqd(ArrayView<uint32_t> mqd, const ComputeQueueSetup& s, const ComputeDefaults& defaults) {
  if (mqd.size() < cm::kDwords || !slot_ok(s.mqd_address, kMqdBytes) || !slot_ok(s.eop_address, 256) || !ring_ok(s.ring_address, s.ring_bytes) ||
      !slot_ok(s.rptr_address, 4) || !slot_ok(s.wptr_address, 8) || !doorbell_ok(s.use_doorbell, s.doorbell_slot)) [[unlikely]] {
    return false;
  }
  ArrayView<uint32_t> m = mqd.first(cm::kDwords);
  m.fill(0);
  m[cm::kHeader] = kComputeMqdHeader;
  m[cm::kComputePipelinestatEnable] = 1;
  m[cm::kComputeStaticThreadMgmtSe0] = 0xFFFFFFFFu;
  m[cm::kComputeStaticThreadMgmtSe1] = 0xFFFFFFFFu;
  m[cm::kComputeStaticThreadMgmtSe2] = 0xFFFFFFFFu;
  m[cm::kComputeStaticThreadMgmtSe3] = 0xFFFFFFFFu;
  m[cm::kComputeMiscReserved] = 3;
  m[cm::kCpHqdEopBaseAddrLo] = lo(s.eop_address >> 8);
  m[cm::kCpHqdEopBaseAddrHi] = lo(s.eop_address >> 40);
  m[cm::kCpHqdEopControl] = g::kCpHqdEopControl_EopSize.place(kEopSize);
  m[cm::kCpHqdPqDoorbellControl] =
      s.use_doorbell ? g::kCpHqdPqDoorbellControl_DoorbellOffset.place(s.doorbell_slot) | g::kCpHqdPqDoorbellControl_DoorbellEn.place(1) : 0;
  // cp_hqd_dequeue_request, cp_hqd_pq_rptr, cp_hqd_pq_wptr_lo/hi, cp_hqd_vmid and cp_mqd_control (VMID 0) stay 0.
  m[cm::kCpMqdBaseAddrLo] = lo(s.mqd_address) & 0xFFFFFFFCu;
  m[cm::kCpMqdBaseAddrHi] = hi(s.mqd_address);
  m[cm::kCpHqdPqBaseLo] = lo(s.ring_address >> 8);
  m[cm::kCpHqdPqBaseHi] = lo(s.ring_address >> 40);
  m[cm::kCpHqdPqControl] = g::kCpHqdPqControl_QueueSize.place(log2_of(s.ring_bytes / 4) - 1) |
                           g::kCpHqdPqControl_RptrBlockSize.place(kRptrBlockSize) | g::kCpHqdPqControl_UnordDispatch.place(1) |
                           g::kCpHqdPqControl_TunnelDispatch.place(s.high_priority ? 1 : 0) | g::kCpHqdPqControl_PrivState.place(1) |
                           g::kCpHqdPqControl_KmdQueue.place(1);
  m[cm::kCpHqdPqRptrReportAddrLo] = lo(s.rptr_address) & 0xFFFFFFFCu;
  m[cm::kCpHqdPqRptrReportAddrHi] = hi(s.rptr_address) & 0xFFFF;
  m[cm::kCpHqdPqWptrPollAddrLo] = lo(s.wptr_address) & 0xFFFFFFFCu;
  m[cm::kCpHqdPqWptrPollAddrHi] = hi(s.wptr_address) & 0xFFFF;
  const driver::RegisterField preload = g::kCpHqdPersistentState_PreloadSize;
  m[cm::kCpHqdPersistentState] = (defaults.persistent_state & ~preload.mask()) | preload.place(kPreloadSize);
  const driver::RegisterField avail = g::kCpHqdIbControl_MinIbAvailSize;
  m[cm::kCpHqdIbControl] = (defaults.ib_control & ~avail.mask()) | avail.place(kMinIbAvailSize);
  m[cm::kCpHqdQuantum] =
      g::kCpHqdQuantum_QuantumEn.place(1) | g::kCpHqdQuantum_QuantumScale.place(1) | g::kCpHqdQuantum_QuantumDuration.place(1);
  m[cm::kCpHqdPipePriority] = s.high_priority ? 2 : 0;
  m[cm::kCpHqdQueuePriority] = s.high_priority ? 15 : 0;
  m[cm::kCpHqdActive] = s.kiq ? 1 : 0;
  return true;
}

bool init_gfx_mqd(ArrayView<uint32_t> mqd, const GfxQueueSetup& s) {
  if (mqd.size() < gm::kDwords || !slot_ok(s.mqd_address, kMqdBytes) || !ring_ok(s.ring_address, s.ring_bytes) || !slot_ok(s.rptr_address, 4) ||
      !slot_ok(s.wptr_address, 4) || !doorbell_ok(s.use_doorbell, s.doorbell_slot)) [[unlikely]] {
    return false;
  }
  ArrayView<uint32_t> m = mqd.first(gm::kDwords);
  m.fill(0);
  m[gm::kCpMqdBaseAddr] = lo(s.mqd_address) & 0xFFFFFFFCu;
  m[gm::kCpMqdBaseAddrHi] = hi(s.mqd_address);
  m[gm::kCpGfxMqdControl] = g::kCpGfxMqdControl_PrivState.place(1);   // VMID 0, CACHE_POLICY 0
  // cp_gfx_hqd_vmid stays 0; 10.9: the priority level is 1 only for a queue of the maximum priority.
  m[gm::kCpGfxHqdQueuePriority] = s.maximum_priority ? 1 : 0;
  m[gm::kCpGfxHqdQuantum] = g::kCpGfxHqdQuantum_QuantumEn.place(1);
  m[gm::kCpGfxHqdBase] = lo(s.ring_address >> 8);
  m[gm::kCpGfxHqdBaseHi] = lo(s.ring_address >> 40);
  m[gm::kCpGfxHqdRptrAddr] = lo(s.rptr_address) & 0xFFFFFFFCu;
  m[gm::kCpGfxHqdRptrAddrHi] = hi(s.rptr_address) & 0xFFFF;
  m[gm::kCpRbWptrPollAddrLo] = lo(s.wptr_address) & 0xFFFFFFFCu;
  m[gm::kCpRbWptrPollAddrHi] = hi(s.wptr_address) & 0xFFFF;
  const uint32_t bufsz = log2_of(s.ring_bytes / 4) - 1;
  m[gm::kCpGfxHqdCntl] = g::kCpGfxHqdCntl_RbBufsz.place(bufsz) | g::kCpGfxHqdCntl_RbBlksz.place(bufsz - 2);
  m[gm::kCpRbDoorbellControl] =
      s.use_doorbell ? g::kCpRbDoorbellControl_DoorbellOffset.place(s.doorbell_slot) | g::kCpRbDoorbellControl_DoorbellEn.place(1) : 0;
  m[gm::kCpGfxHqdActive] = 1;
  return true;
}

QueueStatus commit_kiq(AmdNavi1xGc& gc, ArrayView<const uint32_t> mqd, uint32_t me, uint32_t pipe, uint32_t queue, bool use_doorbell,
                       uint32_t kiq_doorbell, bool virtual_function) {
  if (mqd.size() < cm::kDwords || !compute_queue_ok(me, pipe, queue) || (use_doorbell && kiq_doorbell > kLastUserComputeDoorbell)) [[unlikely]] {
    return QueueStatus::kBadArgument;
  }
  QueueStatus status = QueueStatus::kOk;
  gc.with_queue(me, pipe, queue, 0, [&] {
    // Step 1.
    if (virtual_function) gc.write(g::kCpHqdActive, 0);
    (void)gc.update(kCpPqWptrPollCntl, kCpPqWptrPollCntl_En.mask(), 0);
    // Step 2: a queue still active is dequeued first.
    if ((gc.read(g::kCpHqdActive) & 1) != 0) {
      gc.write(g::kCpHqdDequeueRequest, 1);
      if (!gc.space().poll32(g::kCpHqdActive, 1, 0, gc.time(), kQueueTimeoutUs, 1)) [[unlikely]] {
        status = QueueStatus::kTimeout;
        return;
      }
      gc.write(g::kCpHqdDequeueRequest, mqd[cm::kCpHqdDequeueRequest]);
      gc.write(g::kCpHqdPqRptr, mqd[cm::kCpHqdPqRptr]);
      gc.write(g::kCpHqdPqWptrLo, mqd[cm::kCpHqdPqWptrLo]);
      gc.write(g::kCpHqdPqWptrHi, mqd[cm::kCpHqdPqWptrHi]);
    }
    // Step 3.
    gc.write(g::kCpHqdPqDoorbellControl, 0);
    // Step 4.
    gc.write(g::kCpHqdEopBaseAddr, mqd[cm::kCpHqdEopBaseAddrLo]);
    gc.write(g::kCpHqdEopBaseAddrHi, mqd[cm::kCpHqdEopBaseAddrHi]);
    gc.write(g::kCpHqdEopControl, mqd[cm::kCpHqdEopControl]);
    gc.write(g::kCpMqdBaseAddr, mqd[cm::kCpMqdBaseAddrLo]);
    gc.write(g::kCpMqdBaseAddrHi, mqd[cm::kCpMqdBaseAddrHi]);
    gc.write(g::kCpMqdControl, mqd[cm::kCpMqdControl]);
    gc.write(g::kCpHqdPqBase, mqd[cm::kCpHqdPqBaseLo]);
    gc.write(g::kCpHqdPqBaseHi, mqd[cm::kCpHqdPqBaseHi]);
    gc.write(g::kCpHqdPqControl, mqd[cm::kCpHqdPqControl]);
    gc.write(g::kCpHqdPqRptrReportAddr, mqd[cm::kCpHqdPqRptrReportAddrLo]);
    gc.write(g::kCpHqdPqRptrReportAddrHi, mqd[cm::kCpHqdPqRptrReportAddrHi]);
    gc.write(g::kCpHqdPqWptrPollAddr, mqd[cm::kCpHqdPqWptrPollAddrLo]);
    gc.write(g::kCpHqdPqWptrPollAddrHi, mqd[cm::kCpHqdPqWptrPollAddrHi]);
    // Step 5: the MEC's doorbell range, from the KIQ's doorbell to the last user compute queue's.
    if (use_doorbell) {
      gc.write(g::kCpMecDoorbellRangeLower, (kiq_doorbell * 2) << 2);
      gc.write(g::kCpMecDoorbellRangeUpper, (kLastUserComputeDoorbell * 2) << 2);
    }
    // Step 6.
    gc.write(g::kCpHqdPqDoorbellControl, mqd[cm::kCpHqdPqDoorbellControl]);
    gc.write(g::kCpHqdPqWptrLo, mqd[cm::kCpHqdPqWptrLo]);
    gc.write(g::kCpHqdPqWptrHi, mqd[cm::kCpHqdPqWptrHi]);
    gc.write(g::kCpHqdVmid, mqd[cm::kCpHqdVmid]);
    gc.write(g::kCpHqdPersistentState, mqd[cm::kCpHqdPersistentState]);
    gc.write(g::kCpHqdActive, mqd[cm::kCpHqdActive]);
    if (use_doorbell) (void)gc.update(kCpPqStatus, kCpPqStatus_DoorbellEnable.mask(), kCpPqStatus_DoorbellEnable.mask());
  });   // step 7: deselected by with_queue
  return status;
}

QueueStatus reset_compute_queue(AmdNavi1xGc& gc, uint32_t me, uint32_t pipe, uint32_t queue) {
  if (!compute_queue_ok(me, pipe, queue)) [[unlikely]] return QueueStatus::kBadArgument;
  bool idle = false;
  gc.with_queue(me, pipe, queue, 0, [&] {
    gc.write(g::kCpHqdDequeueRequest, 2);
    gc.write(g::kSpiComputeQueueReset, 1);
    idle = gc.space().poll32(g::kCpHqdActive, 1, 0, gc.time(), kQueueTimeoutUs, 1);
  });
  return idle ? QueueStatus::kOk : QueueStatus::kTimeout;
}

QueueStatus reset_gfx_queue(AmdNavi1xGc& gc, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  if (pipe > 1 || queue > 7 || vmid > 15) [[unlikely]] return QueueStatus::kBadArgument;
  gc.with_instances([&](auto select) {
    select(kAll, 0, 0);   // SE broadcast
    const driver::RegisterField queues = pipe == 0 ? g::kCpVmidReset_Pipe0Queues : g::kCpVmidReset_Pipe1Queues;
    gc.write(g::kCpVmidReset, g::kCpVmidReset_ResetRequest.place(1u << vmid) | queues.place(1u << queue));
  });
  bool idle = false;
  gc.with_queue(0, pipe, queue, 0, [&] {
    idle = gc.space().poll32(g::kCpGfxHqdActive, g::kCpGfxHqdActive_Active.mask(), 0, gc.time(), kQueueTimeoutUs, 1);
  });
  return idle ? QueueStatus::kOk : QueueStatus::kTimeout;
}

}  // namespace hardware::amd_navi1x
