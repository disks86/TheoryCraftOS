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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Cp.hpp"

namespace hardware::amd_gfx9 {

using namespace reg::gc;
namespace mqd = structs::mqd;
namespace alloc = structs::mqd_allocation;

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "10.3 step 2 / 10.5: BUF_SWAP and ENDIAN_SWAP stay 0 on little-endian hosts");
static_assert(alloc::kMqd == 0 && alloc::kMqdWords == mqd::kWords, "the MQD starts the allocation");

namespace {

constexpr uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
constexpr uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }
constexpr uint32_t field_max(driver::RegisterField field) { return field.mask() >> field.shift; }

// A register's current value with one field replaced.
uint32_t with_field(uint32_t value, driver::RegisterField field, uint32_t field_value) {
  return (value & ~field.mask()) | field.place(field_value);
}

bool valid_place(const QueuePlace& place) {
  return place.me >= 1 && place.me <= kMecCount && place.pipe < kPipesPerMec && place.queue < kQueuesPerPipe;
}

bool valid_ring(uint64_t address, uint32_t bytes) {
  return (address & 0xFF) == 0 && address < kCpAddressLimit && bytes >= kMinRingBytes && exact_log2(bytes) != 0xFFFFFFFFu;
}

}  // namespace

bool valid_mqd_request(const QueuePlace& place, const MqdParams& params, ArrayView<const uint32_t> allocation,
                       ArrayView<const uint32_t> backup) {
  return valid_place(place) && valid_mqd_params(params) && allocation.size() >= alloc::kWords &&
         (backup.empty() || backup.size() >= alloc::kWords);
}

uint64_t kernel_queue_mask(uint32_t rings) {
  uint64_t mask = 0;
  const uint32_t count = rings < kMaxKernelComputeRings ? rings : kMaxKernelComputeRings;
  for (uint32_t ring = 0; ring < count; ++ring) {
    const QueuePlace place = kernel_compute_queue(ring);
    mask |= 1ull << amd_core::kiq_queue_bit(place.me - 1, place.pipe, place.queue);
  }
  return mask;
}

amd_core::MapQueue map_request(const KernelQueue& queue) {
  amd_core::MapQueue request;
  request.queue = queue.place.queue;
  request.pipe = queue.place.pipe;
  request.me = queue.place.me - 1;   // 10.6 step 2: 0 for MEC1, 1 for MEC2
  request.engine = amd_core::KiqEngine::kCompute;
  request.vmid = 0;
  request.queue_type = 0;
  request.doorbell_slot = queue.doorbell_dword;
  request.mqd_address = queue.mqd_address;
  request.wptr_address = queue.wptr_poll_address;
  return request;
}

bool valid_mqd_params(const MqdParams& p) {
  return (p.mqd_address & 3) == 0 && p.mqd_address < kCpAddressLimit && (p.eop_address & 0xFF) == 0 && p.eop_address < kCpAddressLimit &&
         valid_ring(p.ring_address, p.ring_bytes) && (p.rptr_address & 3) == 0 && p.rptr_address < kCpAddressLimit &&
         (p.wptr_poll_address & 7) == 0 && p.wptr_poll_address < kCpAddressLimit &&
         p.doorbell_dword <= field_max(kCpHqdPqDoorbellControl_DoorbellOffset);
}

void AmdGfx9Cp::fill_mqd(const QueuePlace& place, const MqdParams& p, ArrayView<uint32_t> allocation) {
  for (uint32_t& word : allocation.first(alloc::kWords)) word = 0;   // 10.5: fields not listed are 0
  ArrayView<uint32_t> m = allocation.first(mqd::kWords);
  m[mqd::kHeader] = kMqdHeader;
  m[mqd::kComputePipelinestatEnable] = 1;
  static constexpr uint32_t kThreadMgmt[] = {mqd::kComputeStaticThreadMgmtSe0, mqd::kComputeStaticThreadMgmtSe1,
                                             mqd::kComputeStaticThreadMgmtSe2, mqd::kComputeStaticThreadMgmtSe3,
                                             mqd::kComputeStaticThreadMgmtSe4, mqd::kComputeStaticThreadMgmtSe5,
                                             mqd::kComputeStaticThreadMgmtSe6, mqd::kComputeStaticThreadMgmtSe7};
  for (uint32_t field : kThreadMgmt) m[field] = 0xFFFFFFFFu;
  m[mqd::kComputeMiscReserved] = 3;
  allocation[alloc::kDynamicCuMask] = 0xFFFFFFFFu;
  allocation[alloc::kDynamicRbMask] = 0xFFFFFFFFu;
  const uint64_t cu_mask_address = p.mqd_address + 4ull * alloc::kDynamicCuMask;
  m[mqd::kDynamicCuMaskAddrLo] = lo32(cu_mask_address);
  m[mqd::kDynamicCuMaskAddrHi] = hi32(cu_mask_address);

  const uint64_t eop = p.eop_address >> 8;
  m[mqd::kCpHqdEopBaseAddrLo] = lo32(eop);
  m[mqd::kCpHqdEopBaseAddrHi] = hi32(eop);
  m[mqd::kCpHqdEopControl] = with_field(gc_.read(kCpHqdEopControl), kCpHqdEopControl_EopSize, kRingEopSize);

  uint32_t doorbell = gc_.read(kCpHqdPqDoorbellControl);
  doorbell = with_field(doorbell, kCpHqdPqDoorbellControl_DoorbellOffset, p.doorbell_dword);
  doorbell = with_field(doorbell, kCpHqdPqDoorbellControl_DoorbellEn, 1);
  doorbell = with_field(doorbell, kCpHqdPqDoorbellControl_DoorbellSource, 0);
  doorbell = with_field(doorbell, kCpHqdPqDoorbellControl_DoorbellHit, 0);
  m[mqd::kCpHqdPqDoorbellControl] = doorbell;
  // cp_hqd_dequeue_request, cp_hqd_pq_rptr and the write pointer stay 0.

  m[mqd::kCpMqdBaseAddrLo] = lo32(p.mqd_address) & 0xFFFFFFFCu;
  m[mqd::kCpMqdBaseAddrHi] = hi32(p.mqd_address);
  m[mqd::kCpMqdControl] = with_field(gc_.read(kCpMqdControl), kCpMqdControl_Vmid, 0);

  const uint64_t ring = p.ring_address >> 8;
  m[mqd::kCpHqdPqBaseLo] = lo32(ring);
  m[mqd::kCpHqdPqBaseHi] = hi32(ring);
  uint32_t control = gc_.read(kCpHqdPqControl);
  control = with_field(control, kCpHqdPqControl_QueueSize, exact_log2(p.ring_bytes / 4) - 1);
  control = with_field(control, kCpHqdPqControl_RptrBlockSize, kRingRptrBlockSize);
  control = with_field(control, kCpHqdPqControl_UnordDispatch, 0);
  control = with_field(control, kCpHqdPqControl_RoqPqIbFlip, 0);
  control = with_field(control, kCpHqdPqControl_PrivState, 1);
  control = with_field(control, kCpHqdPqControl_KmdQueue, 1);
  m[mqd::kCpHqdPqControl] = control;

  m[mqd::kCpHqdPqRptrReportAddrLo] = lo32(p.rptr_address) & 0xFFFFFFFCu;
  m[mqd::kCpHqdPqRptrReportAddrHi] = hi32(p.rptr_address) & 0xFFFFu;
  m[mqd::kCpHqdPqWptrPollAddrLo] = lo32(p.wptr_poll_address) & 0xFFFFFFFCu;
  m[mqd::kCpHqdPqWptrPollAddrHi] = hi32(p.wptr_poll_address) & 0xFFFFu;
  m[mqd::kCpHqdVmid] = 0;
  m[mqd::kCpHqdPersistentState] =
      with_field(gc_.read(kCpHqdPersistentState), kCpHqdPersistentState_PreloadSize, kPreloadSize);
  m[mqd::kCpHqdIbControl] = with_field(gc_.read(kCpHqdIbControl), kCpHqdIbControl_MinIbAvailSize, 3);
  if (p.high_priority) {
    m[mqd::kCpHqdPipePriority] = kPipePriorityHigh;
    m[mqd::kCpHqdQueuePriority] = kQueuePriorityMaximum;
  }
  uint32_t quantum = gc_.read(kCpHqdQuantum);
  quantum = with_field(quantum, kCpHqdQuantum_QuantumEn, 1);
  quantum = with_field(quantum, kCpHqdQuantum_QuantumScale, 1);
  quantum = with_field(quantum, kCpHqdQuantum_QuantumDuration, 1);
  m[mqd::kCpHqdQuantum] = quantum;
  // 10.5: the KIQ is activated by its register writes; the other queues by MAP_QUEUES.
  m[mqd::kCpHqdActive] = place == kKiqQueue ? 1u : 0u;
}

GcStatus AmdGfx9Cp::build_or_restore(const QueuePlace& place, const MqdParams& params, MqdMode mode, ArrayView<uint32_t> allocation,
                                     ArrayView<uint32_t> backup, ArrayView<uint32_t> ring_words) {
  if (!valid_mqd_request(place, params, allocation, backup)) [[unlikely]] return GcStatus::kBadArgument;
  const bool saved = backup.size() >= alloc::kWords && backup[mqd::kCpHqdPqControl] != 0;
  if (mode == MqdMode::kRestore && saved) {
    // 10.5 / 10.6 step 2: the saved MQD goes back, write pointer 0, the ring cleared (with NOPs, so that nothing stale runs).
    if (!allocation.first(alloc::kWords).copy_from(ArrayView<const uint32_t>(backup.first(alloc::kWords)))) [[unlikely]] {
      return GcStatus::kBadArgument;
    }
    allocation[mqd::kCpHqdPqWptrLo] = 0;
    allocation[mqd::kCpHqdPqWptrHi] = 0;
    for (uint32_t& word : ring_words) word = amd_core::pm4::kPaddingNop;
    return GcStatus::kOk;
  }
  fill_mqd(place, params, allocation);
  if (!backup.empty() && !backup.first(alloc::kWords).copy_from(ArrayView<const uint32_t>(allocation.first(alloc::kWords)))) [[unlikely]] {
    return GcStatus::kBadArgument;
  }
  return GcStatus::kOk;
}

GcStatus AmdGfx9Cp::init_mqd(const QueuePlace& place, const MqdParams& params, MqdMode mode, ArrayView<uint32_t> allocation,
                             ArrayView<uint32_t> backup, ArrayView<uint32_t> ring_words) {
  if (!valid_mqd_request(place, params, allocation, backup)) [[unlikely]] return GcStatus::kBadArgument;
  AmdGfx9Gc::QueueSelection selected(gc_, place.me, place.pipe, place.queue, 0);
  return build_or_restore(place, params, mode, allocation, backup, ring_words);
}

GcStatus AmdGfx9Cp::write_from_mqd(reg::Reg r, ArrayView<const uint32_t> mqd, uint32_t field) {
  return gc_.write_rlc(r, mqd[field]);
}

GcStatus AmdGfx9Cp::program_hqd(ArrayView<const uint32_t> m, const MecDoorbellRange& range) {
  // Step 3.1: no write-pointer polling while the queue is reprogrammed (CP_PQ_WPTR_POLL_CNTL is not an RLC-path register).
  gc_.update(kCpPqWptrPollCntl, kCpPqWptrPollCntl_En.mask(), 0);

  struct Load {
    reg::Reg r;
    uint32_t field;
  };
  // Step 3.2.
  static constexpr Load kEop[] = {{kCpHqdEopBaseAddr, mqd::kCpHqdEopBaseAddrLo},
                                  {kCpHqdEopBaseAddrHi, mqd::kCpHqdEopBaseAddrHi},
                                  {kCpHqdEopControl, mqd::kCpHqdEopControl},
                                  {kCpHqdPqDoorbellControl, mqd::kCpHqdPqDoorbellControl}};
  for (const Load& load : kEop) {
    const GcStatus status = write_from_mqd(load.r, m, load.field);
    if (status != GcStatus::kOk) [[unlikely]] return status;
  }
  // Step 3.3: a queue that is still active is dequeued first.
  if (kCpHqdActive_Active.take(gc_.read(kCpHqdActive)) != 0) {
    GcStatus status = gc_.write_rlc(kCpHqdDequeueRequest, 1);
    if (status != GcStatus::kOk) [[unlikely]] return status;
    if (!gc_.poll(kCpHqdActive, kCpHqdActive_Active.mask(), 0, kUsualTimeoutUs, 1)) [[unlikely]] return GcStatus::kTimeout;
    static constexpr Load kDequeued[] = {{kCpHqdDequeueRequest, mqd::kCpHqdDequeueRequest},
                                         {kCpHqdPqRptr, mqd::kCpHqdPqRptr},
                                         {kCpHqdPqWptrLo, mqd::kCpHqdPqWptrLo},
                                         {kCpHqdPqWptrHi, mqd::kCpHqdPqWptrHi}};
    for (const Load& load : kDequeued) {
      status = write_from_mqd(load.r, m, load.field);
      if (status != GcStatus::kOk) [[unlikely]] return status;
    }
  }
  // Step 3.4.
  static constexpr Load kQueue[] = {{kCpMqdBaseAddr, mqd::kCpMqdBaseAddrLo},
                                    {kCpMqdBaseAddrHi, mqd::kCpMqdBaseAddrHi},
                                    {kCpMqdControl, mqd::kCpMqdControl},
                                    {kCpHqdPqBase, mqd::kCpHqdPqBaseLo},
                                    {kCpHqdPqBaseHi, mqd::kCpHqdPqBaseHi},
                                    {kCpHqdPqControl, mqd::kCpHqdPqControl},
                                    {kCpHqdPqRptrReportAddr, mqd::kCpHqdPqRptrReportAddrLo},
                                    {kCpHqdPqRptrReportAddrHi, mqd::kCpHqdPqRptrReportAddrHi},
                                    {kCpHqdPqWptrPollAddr, mqd::kCpHqdPqWptrPollAddrLo},
                                    {kCpHqdPqWptrPollAddrHi, mqd::kCpHqdPqWptrPollAddrHi}};
  for (const Load& load : kQueue) {
    const GcStatus status = write_from_mqd(load.r, m, load.field);
    if (status != GcStatus::kOk) [[unlikely]] return status;
  }
  // Step 3.5: byte offsets of the 64-bit doorbells.
  gc_.write(kCpMecDoorbellRangeLower, (range.kiq_doorbell * 2) << 2);
  gc_.write(kCpMecDoorbellRangeUpper, range.enlarged ? static_cast<uint32_t>(range.aperture_bytes - 4) : (range.user_queue_end * 2) << 2);
  // Step 3.6.
  static constexpr Load kActivate[] = {{kCpHqdPqDoorbellControl, mqd::kCpHqdPqDoorbellControl},
                                       {kCpHqdPqWptrLo, mqd::kCpHqdPqWptrLo},
                                       {kCpHqdPqWptrHi, mqd::kCpHqdPqWptrHi},
                                       {kCpHqdVmid, mqd::kCpHqdVmid},
                                       {kCpHqdPersistentState, mqd::kCpHqdPersistentState},
                                       {kCpHqdActive, mqd::kCpHqdActive}};
  for (const Load& load : kActivate) {
    const GcStatus status = write_from_mqd(load.r, m, load.field);
    if (status != GcStatus::kOk) [[unlikely]] return status;
  }
  // Step 3.7: the KIQ always has a doorbell (10.1).
  gc_.update(kCpPqStatus, kCpPqStatus_DoorbellEnable.mask(), kCpPqStatus_DoorbellEnable.place(1));
  return GcStatus::kOk;
}

GcStatus AmdGfx9Cp::kiq_init(const MqdParams& params, const MecDoorbellRange& range, MqdMode mode, ArrayView<uint32_t> allocation,
                             ArrayView<uint32_t> backup, ArrayView<uint32_t> ring_words) {
  const uint64_t upper = range.enlarged ? range.aperture_bytes : (uint64_t{range.user_queue_end} * 2) << 2;
  if (!valid_mqd_request(kKiqQueue, params, allocation, backup) || (range.enlarged && range.aperture_bytes < 4) ||
      upper > 0xFFFFFFFFull || ((uint64_t{range.kiq_doorbell} * 2) << 2) > 0xFFFFFFFFull) [[unlikely]] {
    return GcStatus::kBadArgument;
  }
  // Step 1: one write through the RLC path.
  const uint32_t schedulers = gc_.read(kRlcCpSchedulers);
  GcStatus status = gc_.write_rlc(kRlcCpSchedulers, rlc_cp_schedulers_value(schedulers, kKiqQueue));
  if (status != GcStatus::kOk) [[unlikely]] return status;
  // Steps 2-4 with the KIQ selected; the selection's end restores GRBM_GFX_CNTL to 0.
  AmdGfx9Gc::QueueSelection selected(gc_, kKiqQueue.me, kKiqQueue.pipe, kKiqQueue.queue, 0);
  status = build_or_restore(kKiqQueue, params, mode, allocation, backup, ring_words);
  if (status != GcStatus::kOk) [[unlikely]] return status;
  return program_hqd(ArrayView<const uint32_t>(allocation.first(mqd::kWords)), range);
}

GcStatus AmdGfx9Cp::kiq_fini() {
  AmdGfx9Gc::QueueSelection selected(gc_, kKiqQueue.me, kKiqQueue.pipe, kKiqQueue.queue, 0);
  GcStatus result = GcStatus::kOk;
  if (kCpHqdActive_Active.take(gc_.read(kCpHqdActive)) != 0) {
    GcStatus status = gc_.write_rlc(kCpHqdDequeueRequest, 1);
    if (status != GcStatus::kOk) [[unlikely]] return status;
    if (!gc_.poll(kCpHqdActive, kCpHqdActive_Active.mask(), 0, kUsualTimeoutUs, 1)) [[unlikely]] {
      result = GcStatus::kTimeout;
      status = gc_.write_rlc(kCpHqdActive, 0);
      if (status != GcStatus::kOk) [[unlikely]] return status;
    }
  }
  struct Clear {
    reg::Reg r;
    uint32_t value;
  };
  static constexpr Clear kClears[] = {{kCpHqdDequeueRequest, 0}, {kCpHqdIqTimer, 0},           {kCpHqdIbControl, 0},
                                      {kCpHqdPersistentState, 0}, {kCpHqdPqDoorbellControl, kKiqFiniDoorbellControl},
                                      {kCpHqdPqDoorbellControl, 0}, {kCpHqdPqRptr, 0},         {kCpHqdPqWptrHi, 0},
                                      {kCpHqdPqWptrLo, 0}};
  for (const Clear& clear : kClears) {
    const GcStatus status = gc_.write_rlc(clear.r, clear.value);
    if (status != GcStatus::kOk) [[unlikely]] return status;
  }
  return result;
}

amd_core::KiqStatus AmdGfx9Cp::map_kernel_queues(amd_core::AmdCoreKiq& kiq, ArrayView<const KernelQueue> queues,
                                                 uint64_t cleaner_shader_address) {
  if (queues.empty() || queues.size() > kMaxKernelComputeRings) [[unlikely]] return amd_core::KiqStatus::kBadRequest;
  uint64_t mask = 0;
  for (const KernelQueue& queue : queues) {
    if (!valid_place(queue.place)) [[unlikely]] return amd_core::KiqStatus::kBadRequest;
    mask |= 1ull << amd_core::kiq_queue_bit(queue.place.me - 1, queue.place.pipe, queue.place.queue);
  }
  amd_core::KiqStatus status = kiq.set_resources(mask, cleaner_shader_address);
  if (status != amd_core::KiqStatus::kOk) [[unlikely]] return status;
  for (const KernelQueue& queue : queues) {
    status = kiq.map_queue(map_request(queue));
    if (status != amd_core::KiqStatus::kOk) [[unlikely]] return status;
  }
  return amd_core::KiqStatus::kOk;
}

GcStatus AmdGfx9Cp::gfx_ring_start(const GfxRingParams& p) {
  const uint32_t log2_bytes = exact_log2(p.ring_bytes);
  if (!chip_info(gc_.chip()).graphics || !valid_ring(p.ring_address, p.ring_bytes) || (p.rptr_address & 3) != 0 ||
      p.rptr_address >= kCpAddressLimit || (p.wptr_poll_address & 3) != 0 || p.wptr_poll_address >= kCpAddressLimit ||
      p.doorbell_dword > field_max(kCpRbDoorbellControl_DoorbellOffset) || log2_bytes - 3 > field_max(kCpRb0Cntl_RbBufsz)) [[unlikely]] {
    return GcStatus::kBadArgument;
  }
  // Step 1.
  gc_.write(kCpRbWptrDelay, 0);
  gc_.write(kCpRbVmid, 0);
  // Step 2: RB_BUFSZ = log2(bytes / 8), RB_BLKSZ = RB_BUFSZ - 2 (no BUF_SWAP on little-endian hosts).
  const uint32_t bufsz = log2_bytes - 3;
  const uint32_t cntl = with_field(with_field(gc_.read(kCpRb0Cntl), kCpRb0Cntl_RbBufsz, bufsz), kCpRb0Cntl_RbBlksz, bufsz - 2);
  gc_.write(kCpRb0Cntl, cntl);
  // Step 3.
  gc_.write(kCpRb0Wptr, 0);
  gc_.write(kCpRb0WptrHi, 0);
  // Steps 4-5.
  gc_.write(kCpRb0RptrAddr, lo32(p.rptr_address) & 0xFFFFFFFCu);
  gc_.write(kCpRb0RptrAddrHi, hi32(p.rptr_address) & kCpRb0RptrAddrHi_RbRptrAddrHi.mask());
  gc_.write(kCpRbWptrPollAddrLo, lo32(p.wptr_poll_address) & 0xFFFFFFFCu);
  gc_.write(kCpRbWptrPollAddrHi, hi32(p.wptr_poll_address) & kCpRbWptrPollAddrHi_RbWptrPollAddrHi.mask());
  // Step 6.
  gc_.time().delay_us(kGfxRingDelayUs);
  gc_.write(kCpRb0Cntl, cntl);
  // Step 7.
  const uint64_t base = p.ring_address >> 8;
  gc_.write(kCpRb0Base, lo32(base));
  gc_.write(kCpRb0BaseHi, hi32(base) & kCpRb0BaseHi_RbBaseHi.mask());
  // Steps 8-9.
  uint32_t doorbell = gc_.read(kCpRbDoorbellControl);
  if (p.use_doorbell) {
    doorbell = with_field(doorbell, kCpRbDoorbellControl_DoorbellOffset, p.doorbell_dword);
    doorbell = with_field(doorbell, kCpRbDoorbellControl_DoorbellEn, 1);
  } else {
    doorbell = with_field(doorbell, kCpRbDoorbellControl_DoorbellEn, 0);
  }
  gc_.write(kCpRbDoorbellControl, doorbell);
  gc_.write(kCpRbDoorbellRangeLower, kCpRbDoorbellRangeLower_DoorbellRangeLower.place(p.doorbell_dword));
  gc_.write(kCpRbDoorbellRangeUpper, kCpRbDoorbellRangeUpper_DoorbellRangeUpper.mask());
  return GcStatus::kOk;
}

GcStatus AmdGfx9Cp::soft_recovery(uint32_t vmid) {
  if (vmid == 0 || vmid >= kVmidCount) [[unlikely]] return GcStatus::kBadArgument;
  const GcStatus status = gc_.enter_safe_mode();
  if (status != GcStatus::kOk) [[unlikely]] return status;
  gc_.write(kSqCmd, kSqCmd_Cmd.place(3) | kSqCmd_Mode.place(1) | kSqCmd_CheckVmid.place(1) | kSqCmd_VmId.place(vmid));
  gc_.exit_safe_mode();
  return GcStatus::kOk;
}

AmdGfx9Cp::ResetResult AmdGfx9Cp::reset_compute_queue(amd_core::AmdCoreKiq& kiq, const KernelQueue& queue, const MqdParams& params,
                                                       ArrayView<uint32_t> allocation, ArrayView<uint32_t> ring_words) {
  if (!valid_place(queue.place) || queue.place == kKiqQueue || !valid_mqd_params(params) || allocation.size() < alloc::kWords ||
      params.mqd_address != queue.mqd_address || params.doorbell_dword != queue.doorbell_dword) [[unlikely]] {
    return ResetResult::kBadArgument;
  }
  // Step 1.
  amd_core::UnmapQueue unmap;
  unmap.action = amd_core::UnmapAction::kReset;
  unmap.engine = amd_core::KiqEngine::kCompute;
  unmap.doorbell_slot = queue.doorbell_dword;
  if (kiq.unmap_queue(unmap) != amd_core::KiqStatus::kOk) [[unlikely]] return ResetResult::kKiqFailed;
  // Step 2: in RLC safe mode, with the queue selected, until it is inactive.
  if (gc_.enter_safe_mode() != GcStatus::kOk) [[unlikely]] return ResetResult::kSafeModeFailed;
  bool inactive;
  {
    AmdGfx9Gc::QueueSelection selected(gc_, queue.place.me, queue.place.pipe, queue.place.queue, 0);
    inactive = gc_.poll(kCpHqdActive, kCpHqdActive_Active.mask(), 0, kUsualTimeoutUs, 1);
    if (inactive) {
      // Step 3: the MQD rebuilt (with the queue still selected for its "reg" fields) and the ring cleared.
      fill_mqd(queue.place, params, allocation);
      for (uint32_t& word : ring_words) word = amd_core::pm4::kPaddingNop;
    }
  }
  gc_.exit_safe_mode();
  if (!inactive) [[unlikely]] return ResetResult::kStillActive;
  if (kiq.map_queue(map_request(queue)) != amd_core::KiqStatus::kOk) [[unlikely]] return ResetResult::kKiqFailed;
  return ResetResult::kOk;
}

amd_core::KiqStatus AmdGfx9Cp::request_vmid_reset(amd_core::AmdCoreKiq& kiq, uint32_t vmid) {
  uint32_t word = 0;
  if (vmid >= kVmidCount || !gc_.gc_word(kCpVmidReset, &word)) [[unlikely]] return amd_core::KiqStatus::kBadRequest;
  return kiq.write_register(word, kCpVmidReset_ResetRequest.place(1u << vmid));
}

bool AmdGfx9Cp::emit_wave_limit(amd_core::AmdCorePm4Writer& writer, uint32_t pipe, bool enable) {
  static constexpr reg::Reg kCs[kPipesPerMec] = {kSpiWclPipePercentCs0, kSpiWclPipePercentCs1, kSpiWclPipePercentCs2,
                                                 kSpiWclPipePercentCs3};
  uint32_t gfx_word = 0;
  if (pipe >= kPipesPerMec || !gc_.gc_word(kSpiWclPipePercentGfx, &gfx_word)) [[unlikely]] {
    writer.refuse();
    return false;
  }
  writer.write_register(gfx_word, enable ? kWaveLimitGfx : kWaveLimitGfxDefault, amd_core::CpEngine::kMe, true);
  for (uint32_t other = 0; other < kPipesPerMec; ++other) {
    if (other == pipe) continue;
    uint32_t word = 0;
    if (!gc_.gc_word(kCs[other], &word)) [[unlikely]] {
      writer.refuse();
      return false;
    }
    writer.write_register(word, enable ? kWaveLimitCs : kWaveLimitCsDefault, amd_core::CpEngine::kMe, true);
  }
  return writer.ok();
}

}  // namespace hardware::amd_gfx9
