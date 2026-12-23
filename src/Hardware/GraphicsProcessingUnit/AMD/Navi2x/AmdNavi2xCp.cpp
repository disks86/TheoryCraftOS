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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClearState.hpp"

namespace hardware::amd_navi2x {

namespace gc = reg::gc;
namespace gm = cp_packet::gfx_mqd;
namespace cm = cp_packet::compute_mqd;
using amd_core::AmdCoreRing;
using amd_core::AmdCorePm4Writer;
using amd_core::KiqStatus;
using amd_core::RingError;
using amd_core::RingType;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint64_t kAddress48 = uint64_t{1} << 48;

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t log2_of(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }
uint32_t set_field(uint32_t value, const reg::Field& f, uint32_t field) { return (value & ~f.mask()) | f.place(field); }

bool ring_words_ok(uint32_t words) { return power_of_two(words) && words >= kCpRingMinWords && words <= kCpRingMaxWords; }
bool slot_ok(uint64_t gpu) { return (gpu & 3) == 0 && gpu < kAddress48; }

// The addresses an MQD can hold: base >> 8 below 48 bits, MQD 4 KiB, slots 4 bytes.
bool common_ok(uint64_t mqd_gpu, uint64_t ring_gpu, uint32_t ring_words, uint64_t rptr, uint64_t wptr, bool use_doorbell,
               uint32_t doorbell_slot, ArrayView<uint32_t> mqd) {
  return mqd.size() >= cp_packet::kMqdWords && (mqd_gpu & (kMqdAlignment - 1)) == 0 && mqd_gpu < kAddress48 && (ring_gpu & 0xFF) == 0 &&
         ring_gpu < kAddress48 && ring_words_ok(ring_words) && slot_ok(rptr) && slot_ok(wptr) &&
         (!use_doorbell || doorbell_slot < (1u << 26));
}

}  // namespace

const char* cp_status_name(CpStatus status) {
  switch (status) {
    case CpStatus::kOk: return "ok";
    case CpStatus::kBadArgument: return "bad argument";
    case CpStatus::kDeviceLost: return "device lost";
    case CpStatus::kTimeout: return "timeout";
    case CpStatus::kKiqFailed: return "KIQ request failed";
    case CpStatus::kRingFull: return "ring full";
    case CpStatus::kRingTestFailed: return "ring test failed";
    case CpStatus::kIbTestFailed: return "IB test failed";
    case CpStatus::kNotRunning: return "not running";
  }
  return "unknown";
}

// --- MQDs ---------------------------------------------------------------------------------------------------------------------------------

bool build_compute_mqd(const ComputeMqdInput& in, const ComputeQueueDefaults& d, ArrayView<uint32_t> mqd) {
  if (!common_ok(in.mqd_gpu, in.ring_gpu, in.ring_words, in.rptr_gpu, in.wptr_gpu, in.use_doorbell, in.doorbell_slot, mqd) ||
      (in.eop_gpu & 0xFF) != 0 || in.eop_gpu >= kAddress48) [[unlikely]] {
    return false;
  }
  mqd.first(cp_packet::kMqdWords).fill(0);
  mqd[cm::kHeader] = kComputeMqdHeader;
  mqd[cm::kComputePipelinestatEnable] = 1;
  mqd[cm::kComputeStaticThreadMgmtSe0] = kAllOnes;
  mqd[cm::kComputeStaticThreadMgmtSe1] = kAllOnes;
  mqd[cm::kComputeStaticThreadMgmtSe2] = kAllOnes;
  mqd[cm::kComputeStaticThreadMgmtSe3] = kAllOnes;
  mqd[cm::kComputeMiscReserved] = 3;

  mqd[cm::kCpHqdEopBaseAddrLo] = lo32(in.eop_gpu >> 8);
  mqd[cm::kCpHqdEopBaseAddrHi] = hi32(in.eop_gpu >> 8);
  mqd[cm::kCpHqdEopControl] = set_field(d.eop_control, gc::kCpHqdEopControl_EopSize, log2_of(kEopBytes / 4) - 1);

  uint32_t doorbell = d.pq_doorbell_control;
  if (in.use_doorbell) {
    doorbell = set_field(doorbell, gc::kCpHqdPqDoorbellControl_DoorbellOffset, in.doorbell_slot);
    doorbell = set_field(doorbell, gc::kCpHqdPqDoorbellControl_DoorbellEn, 1);
    doorbell = set_field(doorbell, gc::kCpHqdPqDoorbellControl_DoorbellSource, 0);
    doorbell = set_field(doorbell, gc::kCpHqdPqDoorbellControl_DoorbellHit, 0);
  } else {
    doorbell = 0;
  }
  mqd[cm::kCpHqdPqDoorbellControl] = doorbell;
  // dequeue request, read pointer and write pointer stay 0.

  mqd[cm::kCpMqdBaseAddrLo] = lo32(in.mqd_gpu) & 0xFFFFFFFCu;
  mqd[cm::kCpMqdBaseAddrHi] = hi32(in.mqd_gpu);
  mqd[cm::kCpMqdControl] = set_field(d.mqd_control, gc::kCpMqdControl_Vmid, 0);

  mqd[cm::kCpHqdPqBaseLo] = lo32(in.ring_gpu >> 8);
  mqd[cm::kCpHqdPqBaseHi] = hi32(in.ring_gpu >> 8);
  uint32_t pq = d.pq_control;
  pq = set_field(pq, gc::kCpHqdPqControl_QueueSize, log2_of(in.ring_words) - 1);   // log2(ring bytes / 4) - 1
  pq = set_field(pq, gc::kCpHqdPqControl_RptrBlockSize, kRptrBlockSize);
  pq = set_field(pq, gc::kCpHqdPqControl_UnordDispatch, 1);
  pq = set_field(pq, gc::kCpHqdPqControl_TunnelDispatch, in.high_priority ? 1 : 0);
  pq = set_field(pq, gc::kCpHqdPqControl_PrivState, 1);
  pq = set_field(pq, gc::kCpHqdPqControl_KmdQueue, 1);
  mqd[cm::kCpHqdPqControl] = pq;

  mqd[cm::kCpHqdPqRptrReportAddrLo] = lo32(in.rptr_gpu) & 0xFFFFFFFCu;
  mqd[cm::kCpHqdPqRptrReportAddrHi] = hi32(in.rptr_gpu) & 0xFFFFu;
  mqd[cm::kCpHqdPqWptrPollAddrLo] = lo32(in.wptr_gpu) & 0xFFFFFFFCu;
  mqd[cm::kCpHqdPqWptrPollAddrHi] = hi32(in.wptr_gpu) & 0xFFFFu;

  mqd[cm::kCpHqdVmid] = 0;
  mqd[cm::kCpHqdPersistentState] = set_field(d.persistent_state, gc::kCpHqdPersistentState_PreloadSize, kPersistentPreloadSize);
  mqd[cm::kCpHqdIbControl] = set_field(d.ib_control, gc::kCpHqdIbControl_MinIbAvailSize, kMinIbAvailSize);
  uint32_t quantum = d.quantum;
  quantum = set_field(quantum, gc::kCpHqdQuantum_QuantumEn, 1);
  quantum = set_field(quantum, gc::kCpHqdQuantum_QuantumScale, 1);
  quantum = set_field(quantum, gc::kCpHqdQuantum_QuantumDuration, 1);
  mqd[cm::kCpHqdQuantum] = quantum;
  mqd[cm::kCpHqdPipePriority] = in.high_priority ? kHighPriorityPipe : 0;
  mqd[cm::kCpHqdQueuePriority] = in.high_priority ? kHighPriorityQueue : 0;
  mqd[cm::kCpHqdActive] = in.active ? 1 : 0;
  return true;
}

bool build_gfx_mqd(const GfxMqdInput& in, const GfxQueueDefaults& d, ArrayView<uint32_t> mqd) {
  if (!common_ok(in.mqd_gpu, in.ring_gpu, in.ring_words, in.rptr_gpu, in.wptr_gpu, in.use_doorbell, in.doorbell_slot, mqd) ||
      in.priority_level > 15) [[unlikely]] {
    return false;
  }
  mqd.first(cp_packet::kMqdWords).fill(0);
  mqd[gm::kCpMqdBaseAddr] = lo32(in.mqd_gpu) & 0xFFFFFFFCu;
  mqd[gm::kCpMqdBaseAddrHi] = hi32(in.mqd_gpu);
  uint32_t control = d.mqd_control;
  control = set_field(control, gc::kCpGfxMqdControl_Vmid, 0);
  control = set_field(control, gc::kCpGfxMqdControl_PrivState, 1);
  control = set_field(control, gc::kCpGfxMqdControl_CachePolicy, 0);
  mqd[gm::kCpGfxMqdControl] = control;
  mqd[gm::kCpGfxHqdVmid] = 0;
  mqd[gm::kCpGfxHqdQueuePriority] = set_field(d.queue_priority, gc::kCpGfxHqdQueuePriority_PriorityLevel, in.priority_level);
  mqd[gm::kCpGfxHqdQuantum] = set_field(d.quantum, gc::kCpGfxHqdQuantum_QuantumEn, 1);
  mqd[gm::kCpGfxHqdBase] = lo32(in.ring_gpu >> 8);
  mqd[gm::kCpGfxHqdBaseHi] = hi32(in.ring_gpu >> 8);
  mqd[gm::kCpGfxHqdRptrAddr] = lo32(in.rptr_gpu) & 0xFFFFFFFCu;
  mqd[gm::kCpGfxHqdRptrAddrHi] = hi32(in.rptr_gpu) & 0xFFFFu;
  mqd[gm::kCpRbWptrPollAddrLo] = lo32(in.wptr_gpu) & 0xFFFFFFFCu;
  mqd[gm::kCpRbWptrPollAddrHi] = hi32(in.wptr_gpu) & 0xFFFFu;
  const uint32_t bufsz = log2_of(in.ring_words) - 1;   // log2(ring bytes / 4) - 1
  uint32_t cntl = d.cntl;
  cntl = set_field(cntl, gc::kCpGfxHqdCntl_RbBufsz, bufsz);
  cntl = set_field(cntl, gc::kCpGfxHqdCntl_RbBlksz, bufsz - 2);
  mqd[gm::kCpGfxHqdCntl] = cntl;
  uint32_t doorbell = d.doorbell_control;
  if (in.use_doorbell) {
    doorbell = set_field(doorbell, gc::kCpRbDoorbellControl_DoorbellOffset, in.doorbell_slot);
    doorbell = set_field(doorbell, gc::kCpRbDoorbellControl_DoorbellEn, 1);
  } else {
    doorbell = set_field(doorbell, gc::kCpRbDoorbellControl_DoorbellEn, 0);
  }
  mqd[gm::kCpRbDoorbellControl] = doorbell;
  mqd[gm::kCpGfxHqdRptr] = 0;
  mqd[gm::kCpGfxHqdActive] = 1;
  return true;
}

// --- the command processor -----------------------------------------------------------------------------------------------------------

void AmdNavi2xCp::copy_words(ArrayView<uint32_t> to, ArrayView<const uint32_t> from) {
  (void)to.first(cp_packet::kMqdWords).copy_from(from.first(cp_packet::kMqdWords));
}

ComputeQueueDefaults AmdNavi2xCp::read_compute_defaults(const QueueLocation& q) {
  AmdNavi2xGfx::CntlSelection selection(gfx_, q.me, q.pipe, q.queue, 0);
  ComputeQueueDefaults d;
  d.eop_control = gfx_.read(gc::kCpHqdEopControl);
  d.pq_doorbell_control = gfx_.read(gc::kCpHqdPqDoorbellControl);
  d.mqd_control = gfx_.read(gc::kCpMqdControl);
  d.pq_control = gfx_.read(gc::kCpHqdPqControl);
  d.persistent_state = gfx_.read(gc::kCpHqdPersistentState);
  d.ib_control = gfx_.read(gc::kCpHqdIbControl);
  d.quantum = gfx_.read(gc::kCpHqdQuantum);
  return d;
}

GfxQueueDefaults AmdNavi2xCp::read_gfx_defaults(uint32_t pipe) {
  AmdNavi2xGfx::CntlSelection selection(gfx_, 0, pipe, 0, 0);
  GfxQueueDefaults d;
  d.mqd_control = gfx_.read(gc::kCpGfxMqdControl);
  d.queue_priority = gfx_.read(gc::kCpGfxHqdQueuePriority);
  d.quantum = gfx_.read(gc::kCpGfxHqdQuantum);
  d.cntl = gfx_.read(gc::kCpGfxHqdCntl);
  d.doorbell_control = gfx_.read(gc::kCpRbDoorbellControl);
  return d;
}

CpStatus AmdNavi2xCp::commit_kiq(const QueueLocation& q, ArrayView<const uint32_t> mqd, bool use_doorbell, bool virtual_function) {
  if (mqd.size() < cp_packet::kMqdWords || q.pipe >= kComputePipes || q.queue >= kComputeQueuesPerPipe || q.me == 0 || q.me > 2) [[unlikely]] {
    return CpStatus::kBadArgument;
  }
  AmdNavi2xGfx::CntlSelection selection(gfx_, q.me, q.pipe, q.queue, 0);
  // 1. Write-pointer polling off (a VF first deactivates the queue).
  if (virtual_function) gfx_.write(gc::kCpHqdActive, 0);
  gfx_.update(gc::kCpPqWptrPollCntl, gc::kCpPqWptrPollCntl_En.mask(), 0);
  // 2. Dequeue an active queue, then reset its pointers from the MQD.
  const uint32_t active = gfx_.read(gc::kCpHqdActive);
  if (active == kAllOnes) [[unlikely]] return CpStatus::kDeviceLost;
  if ((active & 1) != 0) {
    gfx_.write(gc::kCpHqdDequeueRequest, 1);
    uint32_t last = 0;
    if (!gfx_.mmio().wait(gfx_.word(gc::kCpHqdActive), 1, 0, kCpPolls, &last)) [[unlikely]] {
      return last == kAllOnes ? CpStatus::kDeviceLost : CpStatus::kTimeout;
    }
    gfx_.write(gc::kCpHqdDequeueRequest, mqd[cm::kCpHqdDequeueRequest]);
    gfx_.write(gc::kCpHqdPqRptr, mqd[cm::kCpHqdPqRptr]);
    gfx_.write(gc::kCpHqdPqWptrLo, mqd[cm::kCpHqdPqWptrLo]);
    gfx_.write(gc::kCpHqdPqWptrHi, mqd[cm::kCpHqdPqWptrHi]);
  }
  // 3. Doorbell off while programming.
  gfx_.write(gc::kCpHqdPqDoorbellControl, 0);
  // 4. The queue registers from the MQD, in the order of 10.3.
  gfx_.write(gc::kCpHqdEopBaseAddr, mqd[cm::kCpHqdEopBaseAddrLo]);
  gfx_.write(gc::kCpHqdEopBaseAddrHi, mqd[cm::kCpHqdEopBaseAddrHi]);
  gfx_.write(gc::kCpHqdEopControl, mqd[cm::kCpHqdEopControl]);
  gfx_.write(gc::kCpMqdBaseAddr, mqd[cm::kCpMqdBaseAddrLo]);
  gfx_.write(gc::kCpMqdBaseAddrHi, mqd[cm::kCpMqdBaseAddrHi]);
  gfx_.write(gc::kCpMqdControl, mqd[cm::kCpMqdControl]);
  gfx_.write(gc::kCpHqdPqBase, mqd[cm::kCpHqdPqBaseLo]);
  gfx_.write(gc::kCpHqdPqBaseHi, mqd[cm::kCpHqdPqBaseHi]);
  gfx_.write(gc::kCpHqdPqControl, mqd[cm::kCpHqdPqControl]);
  gfx_.write(gc::kCpHqdPqRptrReportAddr, mqd[cm::kCpHqdPqRptrReportAddrLo]);
  gfx_.write(gc::kCpHqdPqRptrReportAddrHi, mqd[cm::kCpHqdPqRptrReportAddrHi]);
  gfx_.write(gc::kCpHqdPqWptrPollAddr, mqd[cm::kCpHqdPqWptrPollAddrLo]);
  gfx_.write(gc::kCpHqdPqWptrPollAddrHi, mqd[cm::kCpHqdPqWptrPollAddrHi]);
  // 5. The MEC doorbell range: from the KIQ's slot to the last user-queue doorbell.
  if (use_doorbell) {
    const uint32_t kiq_slot = gc::kCpHqdPqDoorbellControl_DoorbellOffset.take(mqd[cm::kCpHqdPqDoorbellControl]);
    gfx_.write(gc::kCpMecDoorbellRangeLower, gc::kCpMecDoorbellRangeLower_DoorbellRangeLower.place(kiq_slot));
    gfx_.write(gc::kCpMecDoorbellRangeUpper, gc::kCpMecDoorbellRangeUpper_DoorbellRangeUpper.place(cp_doorbell_slot(kLastUserQueueDoorbell)));
  }
  // 6. Doorbell, write pointer, VMID, persistent state, active; the doorbell enable of CP_PQ_STATUS.
  gfx_.write(gc::kCpHqdPqDoorbellControl, mqd[cm::kCpHqdPqDoorbellControl]);
  gfx_.write(gc::kCpHqdPqWptrLo, mqd[cm::kCpHqdPqWptrLo]);
  gfx_.write(gc::kCpHqdPqWptrHi, mqd[cm::kCpHqdPqWptrHi]);
  gfx_.write(gc::kCpHqdVmid, mqd[cm::kCpHqdVmid]);
  gfx_.write(gc::kCpHqdPersistentState, mqd[cm::kCpHqdPersistentState]);
  gfx_.write(gc::kCpHqdActive, mqd[cm::kCpHqdActive]);
  if (use_doorbell) gfx_.update(gc::kCpPqStatus, gc::kCpPqStatus_DoorbellEnable.mask(), gc::kCpPqStatus_DoorbellEnable.mask());
  // 7. The selection's end writes GRBM_GFX_CNTL = 0.
  return CpStatus::kOk;
}

CpStatus AmdNavi2xCp::program_legacy_ring(uint32_t pipe, AmdCoreRing& ring) {
  const uint32_t words = ring.size_words();
  const uint64_t base = ring.gpu_address();
  const uint64_t rptr = ring.slot_address(ring.rptr_slot());
  const uint64_t wptr = ring.slot_address(ring.wptr_slot());
  const amd_core::RingConfig& rc = ring.config();
  if (pipe >= kGfxRings || !ring_words_ok(words) || (base & 0xFF) != 0 || base >= kAddress48 || !slot_ok(rptr) || !slot_ok(wptr) ||
      (rc.use_doorbell && rc.doorbell_slot >= (1u << 10))) [[unlikely]] {
    return CpStatus::kBadArgument;
  }
  const bool one = pipe == 1;
  AmdNavi2xGfx::CntlSelection selection(gfx_, 0, pipe, 0, 0);
  // 1.
  gfx_.write(gc::kCpRbWptrDelay, 0);
  gfx_.write(gc::kCpRbVmid, 0);
  // 2. RB_BUFSZ = log2(ring bytes / 8), RB_BLKSZ = RB_BUFSZ - 2.
  const uint32_t bufsz = log2_of(words) - 1;
  const uint32_t cntl = one ? gc::kCpRb1Cntl_RbBufsz.place(bufsz) | gc::kCpRb1Cntl_RbBlksz.place(bufsz - 2)
                            : gc::kCpRb0Cntl_RbBufsz.place(bufsz) | gc::kCpRb0Cntl_RbBlksz.place(bufsz - 2);
  const reg::Reg& cntl_reg = one ? gc::kCpRb1Cntl : gc::kCpRb0Cntl;
  gfx_.write(cntl_reg, cntl);
  // 3.
  gfx_.write(one ? gc::kCpRb1Wptr : gc::kCpRb0Wptr, 0);
  gfx_.write(one ? gc::kCpRb1WptrHi : gc::kCpRb0WptrHi, 0);
  // 4.
  gfx_.write(one ? gc::kCpRb1RptrAddr : gc::kCpRb0RptrAddr, lo32(rptr) & 0xFFFFFFFCu);
  gfx_.write(one ? gc::kCpRb1RptrAddrHi : gc::kCpRb0RptrAddrHi, hi32(rptr) & 0xFFFFu);
  gfx_.write(gc::kCpRbWptrPollAddrLo, lo32(wptr) & 0xFFFFFFFCu);
  gfx_.write(gc::kCpRbWptrPollAddrHi, hi32(wptr) & 0xFFFFu);
  // 5.
  gfx_.mmio().time().delay_us(1000);
  gfx_.write(cntl_reg, cntl);
  // 6.
  gfx_.write(one ? gc::kCpRb1Base : gc::kCpRb0Base, lo32(base >> 8));
  gfx_.write(one ? gc::kCpRb1BaseHi : gc::kCpRb0BaseHi, gc::kCpRb0BaseHi_RbBaseHi.place(lo32(base >> 40)));
  // 7. Doorbell and its range (the range field of GC 10.3 is [11:2]).
  uint32_t doorbell = gfx_.read(gc::kCpRbDoorbellControl);
  if (rc.use_doorbell) {
    doorbell = set_field(doorbell, gc::kCpRbDoorbellControl_DoorbellOffset, rc.doorbell_slot);
    doorbell = set_field(doorbell, gc::kCpRbDoorbellControl_DoorbellEn, 1);
  } else {
    doorbell = set_field(doorbell, gc::kCpRbDoorbellControl_DoorbellEn, 0);
  }
  gfx_.write(gc::kCpRbDoorbellControl, doorbell);
  if (rc.use_doorbell) {
    gfx_.write(gc::kCpRbDoorbellRangeLower, gc::kCpRbDoorbellRangeLower_DoorbellRangeLowerSiennaCichlid.place(rc.doorbell_slot));
    gfx_.write(gc::kCpRbDoorbellRangeUpper, gc::kCpRbDoorbellRangeUpper_DoorbellRangeUpperSiennaCichlid.mask());
  }
  // 8.
  gfx_.write(one ? gc::kCpRb1Active : gc::kCpRbActive, 1);
  // Pipe 0 is selected again when the selection ends (GRBM_GFX_CNTL = 0).
  return CpStatus::kOk;
}

CpStatus AmdNavi2xCp::check(const CpConfig& c) const {
  if (c.gfx_rings == 0 || c.gfx_rings > kGfxRings || c.compute_rings > kMaxComputeRings || (c.cleaner_shader_gpu & 0xFF) != 0) [[unlikely]] {
    return CpStatus::kBadArgument;
  }
  // The KIQ: a ring of its type with the KIQ doorbell, a 64-bit write pointer, its MQD and EOP buffer.
  auto queue_ok = [](const CpQueue& q, RingType type, bool needs_eop, bool doorbell_required, uint32_t doorbell) {
    if (q.ring == nullptr || q.ring->type() != type || !q.ring->ready() || !ring_words_ok(q.ring->size_words())) return false;
    if (q.memory.mqd.size() < cp_packet::kMqdWords || q.memory.backup.size() < cp_packet::kMqdWords) return false;
    if ((q.memory.mqd_gpu & (kMqdAlignment - 1)) != 0 || q.memory.mqd_gpu == 0 || q.memory.mqd_gpu >= kAddress48) return false;
    if (needs_eop && ((q.memory.eop_gpu & 0xFF) != 0 || q.memory.eop_gpu == 0 || q.memory.eop_gpu >= kAddress48)) return false;
    const amd_core::RingConfig& rc = q.ring->config();
    if (doorbell_required && (!rc.use_doorbell || !rc.doorbell_64 || rc.doorbell_slot != cp_doorbell_slot(doorbell))) return false;
    if (rc.use_doorbell && rc.doorbell_slot != cp_doorbell_slot(doorbell)) return false;
    return rc.wptr_64;
  };
  if (!queue_ok(c.kiq, RingType::kKiq, true, true, kKiqDoorbell)) [[unlikely]] return CpStatus::kBadArgument;
  for (uint32_t i = 0; i < c.compute_rings; ++i) {
    if (!queue_ok(c.compute[i], RingType::kCompute, true, true, kComputeDoorbellFirst + i)) [[unlikely]] return CpStatus::kBadArgument;
  }
  for (uint32_t p = 0; p < c.gfx_rings; ++p) {
    const CpQueue& q = c.gfx[p];
    if (c.legacy_gfx) {
      // Legacy rings need no MQD; they reach the CP through the doorbell or CP_RBn_WPTR.
      if (q.ring == nullptr || q.ring->type() != RingType::kGfx || !q.ring->ready() || !ring_words_ok(q.ring->size_words())) [[unlikely]] {
        return CpStatus::kBadArgument;
      }
      const amd_core::RingConfig& rc = q.ring->config();
      const reg::Reg& wreg = p == 0 ? gc::kCpRb0Wptr : gc::kCpRb1Wptr;
      const bool ok = rc.use_doorbell ? rc.doorbell_slot == cp_doorbell_slot(kGfxDoorbells[p]) : rc.wptr_reg == gfx_.word(wreg);
      if (!ok) [[unlikely]] return CpStatus::kBadArgument;
    } else if (!queue_ok(q, RingType::kGfx, false, true, kGfxDoorbells[p])) [[unlikely]] {
      return CpStatus::kBadArgument;
    }
  }
  return CpStatus::kOk;
}

CpStatus AmdNavi2xCp::map(const CpQueue& queue, const QueueLocation& q, amd_core::KiqEngine engine) {
  amd_core::MapQueue m;
  m.queue = q.queue;
  m.pipe = q.pipe;
  m.me = engine == amd_core::KiqEngine::kGfx ? 0 : q.me - 1;   // Navi1x.md 10.5: 0 for ME 1, 1 for ME 2; 0 for graphics
  m.engine = engine;
  m.vmid = 0;
  m.queue_type = 0;
  m.doorbell_slot = queue.ring->config().doorbell_slot;
  m.mqd_address = queue.memory.mqd_gpu;
  m.wptr_address = queue.ring->slot_address(queue.ring->wptr_slot());
  return kiq_.map_queue(m) == KiqStatus::kOk ? CpStatus::kOk : CpStatus::kKiqFailed;
}

CpStatus AmdNavi2xCp::send_clear_state() {
  // Ring 0: the 7.6 stream plus SET_BASE. Ring 1 (when present): CLEAR_STATE alone, which copies state 0 into its context (the
  // reference's ring-1 step; see the status file).
  AmdCoreRing& ring0 = *config_.gfx[0].ring;
  const uint32_t words = clear_state_ring_words();
  uint32_t start = 0;
  // The stream is built straight into the ring, so it must not wrap: if it would, the rest of the ring is filled with padding first.
  const uint32_t to_end = ring0.size_words() - ring0.position();
  if (words > to_end) {
    if (ring0.begin(to_end, &start) != RingError::kNone) [[unlikely]] return CpStatus::kRingFull;
    AmdCorePm4Writer pad(ring0.words(), start, to_end, amd_core::CpGeneration::kGfx10);
    pad.pad(to_end);
    ring0.commit(pad.written());
  }
  if (ring0.begin(words, &start) != RingError::kNone) [[unlikely]] return CpStatus::kRingFull;
  if (!build_clear_state_ring_stream(ring0.words().subview(start, words))) [[unlikely]] {
    ring0.undo();
    return CpStatus::kBadArgument;
  }
  ring0.commit(words);
  if (config_.gfx_rings > 1) {
    AmdCoreRing& ring1 = *config_.gfx[1].ring;
    if (ring1.begin(2, &start) != RingError::kNone) [[unlikely]] return CpStatus::kRingFull;
    AmdCorePm4Writer w1(ring1.words(), start, 2, amd_core::CpGeneration::kGfx10);
    w1.word(amd_core::pm4::type3_header(cp_packet::kClearState, 0));
    w1.word(0);
    if (!w1.ok()) [[unlikely]] {
      ring1.undo();
      return CpStatus::kRingFull;
    }
    ring1.commit(w1.written());
  }
  return CpStatus::kOk;
}

CpStatus AmdNavi2xCp::start(const CpConfig& config) {
  running_ = false;
  const CpStatus checked = check(config);
  if (checked != CpStatus::kOk) [[unlikely]] return checked;
  config_ = config;
  const CpStatus brought_up = bring_up(config);
  if (brought_up != CpStatus::kOk) [[unlikely]] {
    abandon_start();
    return brought_up;
  }
  running_ = true;

  // 7. Test every ring (10.2); a failed ring is marked not ready.
  CpStatus result = CpStatus::kOk;
  auto test = [&](AmdCoreRing& ring) {
    const CpStatus s = ring_test(ring);
    if (s != CpStatus::kOk) [[unlikely]] {
      ring.set_ready(false);
      if (result == CpStatus::kOk) result = s;
    }
  };
  test(*config.kiq.ring);
  for (uint32_t p = 0; p < config.gfx_rings; ++p) test(*config.gfx[p].ring);
  for (uint32_t i = 0; i < config.compute_rings; ++i) test(*config.compute[i].ring);
  return result;
}

// A start that failed part way: no ring is offered, the legacy graphics rings are deactivated and both engines are halted again, so
// nothing the bring-up enabled keeps running (the KIQ and the mapped queues stop with the MEC).
void AmdNavi2xCp::abandon_start() {
  config_.kiq.ring->set_ready(false);
  for (uint32_t i = 0; i < config_.compute_rings; ++i) config_.compute[i].ring->set_ready(false);
  for (uint32_t p = 0; p < config_.gfx_rings; ++p) {
    if (config_.legacy_gfx) gfx_.write(p == 0 ? gc::kCpRbActive : gc::kCpRb1Active, 0);
    config_.gfx[p].ring->set_ready(false);
  }
  gfx_.halt_compute(true);
  (void)gfx_.halt_graphics(true);   // a lost device cannot be halted further; the start's own failure is what is reported
  running_ = false;
}

CpStatus AmdNavi2xCp::bring_up(const CpConfig& config) {
  const QueueLocation kiq = kiq_location(config.compute_rings);

  // 1. Halt both engines; select the KIQ.
  gfx_.halt_compute(true);
  if (gfx_.halt_graphics(true) != GfxStatus::kOk) [[unlikely]] return CpStatus::kDeviceLost;
  if (!gfx_.select_kiq(kiq.me, kiq.pipe, kiq.queue)) [[unlikely]] return CpStatus::kBadArgument;

  // 2. Release compute; initialise the KIQ's MQD and commit it.
  gfx_.halt_compute(false);
  {
    AmdCoreRing& ring = *config.kiq.ring;
    ComputeMqdInput in;
    in.mqd_gpu = config.kiq.memory.mqd_gpu;
    in.ring_gpu = ring.gpu_address();
    in.ring_words = ring.size_words();
    in.eop_gpu = config.kiq.memory.eop_gpu;
    in.rptr_gpu = ring.slot_address(ring.rptr_slot());
    in.wptr_gpu = ring.slot_address(ring.wptr_slot());
    in.use_doorbell = true;
    in.doorbell_slot = ring.config().doorbell_slot;
    in.active = true;
    if (!build_compute_mqd(in, read_compute_defaults(kiq), config.kiq.memory.mqd)) [[unlikely]] return CpStatus::kBadArgument;
    copy_words(config.kiq.memory.backup, config.kiq.memory.mqd);
    const CpStatus committed = commit_kiq(kiq, config.kiq.memory.mqd, true, config.virtual_function);
    if (committed != CpStatus::kOk) [[unlikely]] return committed;
  }

  // 3. Release graphics.
  const GfxStatus released = gfx_.halt_graphics(false);
  if (released != GfxStatus::kOk) [[unlikely]] return released == GfxStatus::kDeviceLost ? CpStatus::kDeviceLost : CpStatus::kTimeout;

  // 4. SET_RESOURCES with the compute queues and the cleaner shader, then the compute rings.
  uint64_t mask = 0;
  for (uint32_t i = 0; i < config.compute_rings; ++i) mask |= uint64_t{1} << compute_queue_mask_bit(compute_ring_location(i));
  if (kiq_.set_resources(mask, config.cleaner_shader_gpu) != KiqStatus::kOk) [[unlikely]] return CpStatus::kKiqFailed;
  for (uint32_t i = 0; i < config.compute_rings; ++i) {
    const CpQueue& queue = config.compute[i];
    const QueueLocation q = compute_ring_location(i);
    AmdCoreRing& ring = *queue.ring;
    ComputeMqdInput in;
    in.mqd_gpu = queue.memory.mqd_gpu;
    in.ring_gpu = ring.gpu_address();
    in.ring_words = ring.size_words();
    in.eop_gpu = queue.memory.eop_gpu;
    in.rptr_gpu = ring.slot_address(ring.rptr_slot());
    in.wptr_gpu = ring.slot_address(ring.wptr_slot());
    in.use_doorbell = true;
    in.doorbell_slot = ring.config().doorbell_slot;
    in.high_priority = i == 0 && config.compute_rings > 1;   // Navi1x.md 10.9
    if (!build_compute_mqd(in, read_compute_defaults(q), queue.memory.mqd)) [[unlikely]] return CpStatus::kBadArgument;
    copy_words(queue.memory.backup, queue.memory.mqd);
    const CpStatus mapped = map(queue, q, amd_core::KiqEngine::kCompute);
    if (mapped != CpStatus::kOk) [[unlikely]] return mapped;
  }

  // 5. The graphics rings: MQDs mapped through the KIQ, or the legacy registers.
  for (uint32_t p = 0; p < config.gfx_rings; ++p) {
    const CpQueue& queue = config.gfx[p];
    AmdCoreRing& ring = *queue.ring;
    if (config.legacy_gfx) {
      const CpStatus programmed = program_legacy_ring(p, ring);
      if (programmed != CpStatus::kOk) [[unlikely]] return programmed;
      continue;
    }
    GfxMqdInput in;
    in.mqd_gpu = queue.memory.mqd_gpu;
    in.ring_gpu = ring.gpu_address();
    in.ring_words = ring.size_words();
    in.rptr_gpu = ring.slot_address(ring.rptr_slot());
    in.wptr_gpu = ring.slot_address(ring.wptr_slot());
    in.use_doorbell = true;
    in.doorbell_slot = ring.config().doorbell_slot;
    if (!build_gfx_mqd(in, read_gfx_defaults(p), queue.memory.mqd)) [[unlikely]] return CpStatus::kBadArgument;
    copy_words(queue.memory.backup, queue.memory.mqd);
    const CpStatus mapped = map(queue, QueueLocation{0, p, 0}, amd_core::KiqEngine::kGfx);
    if (mapped != CpStatus::kOk) [[unlikely]] return mapped;
  }

  // 6. CP_MAX_CONTEXT, CP_DEVICE_ID and the clear state.
  gfx_.prepare_clear_state();
  return send_clear_state();
}

CpStatus AmdNavi2xCp::ring_test(AmdCoreRing& ring) {
  if (!ring.ready()) [[unlikely]] return CpStatus::kNotRunning;
  const uint32_t scratch = gfx_.word(gc::kScratchReg0);
  gfx_.mmio().write(scratch, kRingTestOld);
  uint32_t start = 0;
  if (ring.begin(3, &start) != RingError::kNone) [[unlikely]] return CpStatus::kRingFull;
  AmdCorePm4Writer w(ring.words(), start, 3, amd_core::CpGeneration::kGfx10);
  w.set_register(amd_core::pm4::RegisterSpace::kUconfig, scratch, kRingTestNew);
  if (!w.ok()) [[unlikely]] {
    ring.undo();
    return CpStatus::kBadArgument;
  }
  ring.commit(w.written());
  uint32_t last = 0;
  if (!gfx_.mmio().wait(scratch, kAllOnes, kRingTestNew, kCpPolls, &last)) [[unlikely]] {
    return last == kAllOnes ? CpStatus::kDeviceLost : CpStatus::kRingTestFailed;
  }
  return CpStatus::kOk;
}

CpStatus AmdNavi2xCp::ib_test(AmdCoreRing& ring, amd_core::AmdCoreFences& fences, const IbTestMemory& m, uint64_t timeout_us) {
  if (!ring.ready()) [[unlikely]] return CpStatus::kNotRunning;
  if (m.slot.empty() || m.ib.size() < 8 || (m.ib_gpu & 0xFF) != 0 || !slot_ok(m.slot_gpu) || !fences.valid()) [[unlikely]] {
    return CpStatus::kBadArgument;
  }
  __atomic_store_n(&m.slot[0], kRingTestOld, __ATOMIC_RELEASE);
  // The IB: WRITE_DATA of 0xDEADBEEF to the slot (DST_SEL 5, WR_CONFIRM), padded with one-word NOPs to 8 words.
  AmdCorePm4Writer ib(m.ib.first(8), amd_core::CpGeneration::kGfx10);
  const uint32_t value = kRingTestNew;
  ib.write_memory(m.slot_gpu, ArrayView<const uint32_t>(&value, 1));
  ib.pad(ib.room());
  const Optional<uint64_t> sequence = fences.next();
  if (!ib.ok() || !sequence) [[unlikely]] return CpStatus::kRingFull;
  // The ring: INDIRECT_BUFFER (4 words) and the fence (RELEASE_MEM, 8 words).
  const bool compute = ring.type() != RingType::kGfx;
  amd_core::IbOptions options;
  options.compute = compute;
  uint32_t start = 0;
  if (ring.begin(12, &start) != RingError::kNone) [[unlikely]] return CpStatus::kRingFull;
  AmdCorePm4Writer w(ring.words(), start, 12, amd_core::CpGeneration::kGfx10);
  w.indirect_buffer(m.ib_gpu, 8, options);
  w.release_mem(ring.slot_address(ring.fence_slot()), sequence.value(), amd_core::kFenceFlag64Bit);
  if (!w.ok()) [[unlikely]] {
    ring.undo();
    return CpStatus::kBadArgument;
  }
  ring.commit(w.written());
  if (fences.wait(sequence.value(), timeout_us) != driver::FenceStatus::Done) [[unlikely]] return CpStatus::kTimeout;
  return __atomic_load_n(&m.slot[0], __ATOMIC_ACQUIRE) == kRingTestNew ? CpStatus::kOk : CpStatus::kIbTestFailed;
}

CpStatus AmdNavi2xCp::preempt_gfx(uint32_t pipe, ArrayView<uint32_t> fence_slot, uint64_t fence_gpu, uint32_t sequence) {
  if (!running_) [[unlikely]] return CpStatus::kNotRunning;
  if (pipe >= config_.gfx_rings || config_.legacy_gfx || fence_slot.empty() || !slot_ok(fence_gpu)) [[unlikely]] return CpStatus::kBadArgument;
  __atomic_store_n(&fence_slot[0], ~sequence, __ATOMIC_RELEASE);
  amd_core::UnmapQueue u;
  u.action = amd_core::UnmapAction::kPreemptNoUnmap;
  u.engine = amd_core::KiqEngine::kGfx;
  u.doorbell_slot = config_.gfx[pipe].ring->config().doorbell_slot;
  u.fence_address = fence_gpu;
  u.fence_value = sequence;
  if (kiq_.unmap_queue(u) != KiqStatus::kOk) [[unlikely]] return CpStatus::kKiqFailed;
  for (uint32_t i = 0; i < kCpPolls; ++i) {
    if (__atomic_load_n(&fence_slot[0], __ATOMIC_ACQUIRE) == sequence) return CpStatus::kOk;
    gfx_.mmio().time().delay_us(1);
  }
  return CpStatus::kTimeout;
}

CpStatus AmdNavi2xCp::stop(ICpShutdownHooks* hooks) {
  if (!running_) [[unlikely]] return CpStatus::kNotRunning;
  CpStatus result = CpStatus::kOk;
  // 7.3: on Van Gogh, un-gate power gating before the queues are disabled, or the disable can hang.
  if (gfx_.chip().chip == Chip::kVanGogh) {
    if (hooks == nullptr) [[unlikely]] return CpStatus::kBadArgument;
    if (!hooks->ungate_power()) [[unlikely]] result = CpStatus::kTimeout;
  }
  for (uint32_t i = 0; i < config_.compute_rings; ++i) {
    amd_core::UnmapQueue u;
    u.action = amd_core::UnmapAction::kReset;
    u.engine = amd_core::KiqEngine::kCompute;
    u.doorbell_slot = config_.compute[i].ring->config().doorbell_slot;
    if (kiq_.unmap_queue(u) != KiqStatus::kOk && result == CpStatus::kOk) [[unlikely]] result = CpStatus::kKiqFailed;
    config_.compute[i].ring->set_ready(false);
  }
  for (uint32_t p = 0; p < config_.gfx_rings; ++p) {
    if (config_.legacy_gfx) {
      gfx_.write(p == 0 ? gc::kCpRbActive : gc::kCpRb1Active, 0);
    } else {
      amd_core::UnmapQueue u;
      u.action = amd_core::UnmapAction::kPreempt;
      u.engine = amd_core::KiqEngine::kGfx;
      u.doorbell_slot = config_.gfx[p].ring->config().doorbell_slot;
      if (kiq_.unmap_queue(u) != KiqStatus::kOk && result == CpStatus::kOk) [[unlikely]] result = CpStatus::kKiqFailed;
    }
    config_.gfx[p].ring->set_ready(false);
  }
  config_.kiq.ring->set_ready(false);
  gfx_.halt_compute(true);
  if (gfx_.halt_graphics(true) != GfxStatus::kOk && result == CpStatus::kOk) [[unlikely]] result = CpStatus::kDeviceLost;
  running_ = false;
  return result;
}

// --- register access through a ring -------------------------------------------------------------------------------------------------

void emit_hdp_flush(AmdCorePm4Writer& writer, CpRingKind kind, const QueueLocation& q, uint32_t flush_req_word, uint32_t flush_done_word) {
  const uint32_t bit = hdp_flush_bit(kind, q);
  writer.write_then_wait(flush_req_word, flush_done_word, bit, bit, kWriteWaitInterval,
                         kind == CpRingKind::kGfx ? amd_core::CpEngine::kPfp : amd_core::CpEngine::kMe);
}

bool emit_vm_flush(AmdCorePm4Writer& writer, const AmdNavi2xHub& hub, uint32_t vmid, uint32_t engine, uint64_t pde, CpRingKind kind) {
  const HubRegs& r = hub.regs();
  uint32_t sem = 0, req = 0, ack = 0, base_lo = 0, base_hi = 0;
  const bool mm = hub.kind() == HubKind::kMm;
  // 9.2: bits 63:48 and 5:1 of a directory address are clear.
  if (vmid >= kHubVmids || engine >= kKernelEngine || (pde >> 48) != 0 || (pde & 0x3E) != 0 || !hub.word(r.eng0_req, &req) ||
      !hub.word(r.eng0_ack, &ack) || !hub.word(r.context0_base_lo, &base_lo) || !hub.word(r.context0_base_hi, &base_hi) ||
      (mm && !hub.word(r.eng0_sem, &sem))) [[unlikely]] {
    writer.refuse();
    return false;
  }
  req += engine * r.engine_distance;
  ack += engine * r.engine_distance;
  sem += engine * r.engine_distance;
  base_lo += vmid * r.context_pair_distance;
  base_hi += vmid * r.context_pair_distance;
  const amd_core::CpEngine cp = kind == CpRingKind::kGfx ? amd_core::CpEngine::kPfp : amd_core::CpEngine::kMe;
  const bool confirm = kind != CpRingKind::kKiq;
  // 1. MMHUB: take the engine's semaphore (reading 1 grants it).
  if (mm) writer.wait_register(sem, 1, 1, amd_core::WaitFunction::kEqual, kWriteWaitInterval, cp);
  // 2. The page-table base of the VMID.
  writer.write_register(base_lo, lo32(pde), cp, confirm, !confirm);
  writer.write_register(base_hi, hi32(pde), cp, confirm, !confirm);
  // 3. Request and acknowledge.
  writer.write_then_wait(req, ack, hub_flush_request(vmid), 1u << vmid, kWriteWaitInterval, cp);
  // 4. MMHUB: give the semaphore back.
  if (mm) writer.write_register(sem, 0, cp, confirm, !confirm);
  // 5. Graphics: the pre-fetcher must not run ahead with stale translations.
  if (kind == CpRingKind::kGfx) writer.pfp_sync_me();
  return writer.ok();
}

KiqStatus kiq_flush_hub(amd_core::AmdCoreKiq& kiq, const AmdNavi2xHub& hub, uint32_t vmid, bool can_sleep) {
  const HubRegs& r = hub.regs();
  uint32_t req = 0, ack = 0;
  if (vmid >= kHubVmids || !hub.word(r.eng0_req, &req) || !hub.word(r.eng0_ack, &ack)) [[unlikely]] return KiqStatus::kBadRequest;
  req += kKernelEngine * r.engine_distance;
  ack += kKernelEngine * r.engine_distance;
  return kiq.write_then_wait(req, ack, hub_flush_request(vmid), 1u << vmid, can_sleep);
}

}  // namespace hardware::amd_navi2x
