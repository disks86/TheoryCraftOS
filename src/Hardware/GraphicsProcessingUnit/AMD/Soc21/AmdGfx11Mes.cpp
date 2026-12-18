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

// The MES (micro engine scheduler) of graphics 11, as amdgpu's mes_v11_0.c brings it up when it owns the KIQ: its two pipes started at their
// programs, the KIQ on pipe 1 loaded through its registers, the scheduler queue on pipe 0 mapped through that KIQ, then the scheduler's API.
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11RingsDetail.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGpuVm.hpp"

namespace hardware {

namespace {
using namespace gfx11;
// The write-back slots of the MES (bytes; after the rings' own): its ring's pointers, the scheduler context and query-status fence
// SET_HW_RESOURCES points at (amdgpu_mes_init: one write-back slot each), the API frames' completion status, and the ring's fence.
constexpr uint64_t kMesRptrSlot = 104, kMesWptrSlot = 112, kMesSchedContextSlot = 120, kMesQueryFenceSlot = 128, kMesStatusSlot = 136,
                   kMesFenceSlot = 144;
static_assert(kMesFenceSlot + 8 <= 4096, "the MES slots fit the write-back page");
// REMOVE_QUEUE's remove_queue_after_reset (the same flags dword as unmap_legacy_queue), sent for compute queues from firmware 0x60 on.
constexpr uint32_t kMesRemoveAfterReset = 1u << 4, kMesRemoveAfterResetVersion = 0x60;
// amdgpu waits up to 2.1 s for an API frame (mes_v11_0_submit_pkt_and_poll_completion).
constexpr uint64_t kMesTimeoutUs = 2100000;
}  // namespace

void AmdGfx11Rings::mes_enable(bool enable) {
  if (enable) {
    // mes_v11_0_enable(true) with the MES owning the KIQ: both pipes held in reset, their program counters set (in dwords), then both made
    // active, which also lets them out of reset and out of halt.
    write(kCpMesCntl, read(kCpMesCntl) | kMesPipe0Reset | kMesPipe1Reset);
    for (uint32_t pipe = 0; pipe < 2; ++pipe) {
      select(kMesMe, pipe, 0, 0);
      const uint64_t start = mes_start_[pipe] >> 2;
      write(kCpMesPrgrmCntrStart, lo(start));
      write(kCpMesPrgrmCntrStartHi, hi(start));
    }
    select(0, 0, 0, 0);
    write(kCpMesCntl, kMesPipe0Active | kMesPipe1Active);
    (void)poll(500, [] { return false; });   // udelay(500)
    mes_pipes_on_ = true;
    return;
  }
  // mes_v11_0_enable(false): both pipes inactive, in reset and halted, their instruction cache invalidated.
  write(kCpMesCntl, (read(kCpMesCntl) & ~(kMesPipe0Active | kMesPipe1Active)) | kMesInvalidateIcache | kMesPipe0Reset | kMesPipe1Reset | kMesHalt);
  mes_pipes_on_ = false;
}

void AmdGfx11Rings::init_mes_mqd(Ring& r, const AmdCarveOut::Block& eop_block) {
  // mes_v11_0_mqd_init, for the KIQ and the scheduler queue alike.
  using M = ComputeMqd;
  memory_.fill(r.mqd, 0, r.mqd.bytes, 0);
  auto put = [&](uint32_t field, uint32_t value) { memory_.write32(r.mqd, uint64_t{field} * 4, value); };
  const uint64_t eop = eop_block.mc >> 8, ring = r.buffer.mc >> 8, mqd = r.mqd.mc;
  const uint64_t rptr = writeback_.mc + r.rptr_slot, wptr = writeback_.mc + r.wptr_slot;
  put(M::kHeader, 0xC0310800u);
  put(M::kPipelinestatEnable, 1);
  put(M::kStaticThreadMgmtSe0, 0xFFFFFFFFu);
  put(M::kStaticThreadMgmtSe1, 0xFFFFFFFFu);
  put(M::kStaticThreadMgmtSe2, 0xFFFFFFFFu);
  put(M::kStaticThreadMgmtSe3, 0xFFFFFFFFu);
  put(M::kMiscReserved, 7);
  put(M::kEopBaseLo, lo(eop));
  put(M::kEopBaseHi, hi(eop));
  put(M::kEopControl, set_field(0x6, 0x3F, 0, log2_of(kMesEopBytes / 4) - 1));
  put(M::kMqdBaseLo, lo(mqd) & 0xFFFFFFFCu);
  put(M::kMqdBaseHi, hi(mqd));
  put(M::kMqdControl, 0x100);
  put(M::kPqBaseLo, lo(ring));
  put(M::kPqBaseHi, hi(ring));
  put(M::kRptrReportLo, lo(rptr) & 0xFFFFFFFCu);
  put(M::kRptrReportHi, hi(rptr) & 0xFFFF);
  put(M::kWptrPollLo, lo(wptr) & 0xFFFFFFF8u);
  put(M::kWptrPollHi, hi(wptr) & 0xFFFF);
  // QUEUE_SIZE; RPTR_BLOCK_SIZE is 0, as amdgpu's mes_v11_0_mqd_init leaves it (it shifts the value by 8 twice, so the field gets nothing);
  // UNORD_DISPATCH, PRIV_STATE, KMD_QUEUE, NO_UPDATE_RPTR; TUNNEL_DISPATCH off.
  uint32_t control = set_field(0x00308509u, 0x3F, 0, log2_of(static_cast<uint32_t>(r.buffer.bytes) / 4) - 1);
  control = set_field(control, 0x3F00, 8, 0);
  control |= 1u << 28 | 1u << 30 | 1u << 31 | 1u << 27;
  control &= ~(1u << 29);
  put(M::kPqControl, control);
  put(M::kDoorbellControl, set_field(0, 0x0FFFFFFC, 2, r.doorbell) | 1u << 30);
  put(M::kVmid, 0);
  put(M::kActive, 1);
  put(M::kPersistentState, set_field(0x0BE05501u, 0x3FF00, 8, 0x55));
  put(M::kIbControl, 0x00300000u);   // CP_HQD_IB_CONTROL's default
  put(M::kIqTimer, 0);
  put(M::kQuantum, 0);
}

void AmdGfx11Rings::init_mes_hqd_registers(const Ring& r) {
  // mes_v11_0_queue_init_register, with the queue's pipe selected.
  using M = ComputeMqd;
  auto get = [&](uint32_t field) { return memory_.read32(r.mqd, uint64_t{field} * 4); };
  select(kMesMe, r.pipe, 0, 0);
  write(kCpHqdVmid, read(kCpHqdVmid) & ~0xFu);
  write(kCpHqdPqDoorbellControl, read(kCpHqdPqDoorbellControl) & ~(1u << 30));   // DOORBELL_EN off
  write(kCpMqdBaseAddr, get(M::kMqdBaseLo));
  write(kCpMqdBaseAddrHi, get(M::kMqdBaseHi));
  write(kCpMqdControl, 0);
  write(kCpHqdPqBase, get(M::kPqBaseLo));
  write(kCpHqdPqBaseHi, get(M::kPqBaseHi));
  write(kCpHqdPqRptrReportAddr, get(M::kRptrReportLo));
  write(kCpHqdPqRptrReportAddrHi, get(M::kRptrReportHi));
  write(kCpHqdPqControl, get(M::kPqControl));
  write(kCpHqdPqWptrPollAddr, get(M::kWptrPollLo));
  write(kCpHqdPqWptrPollAddrHi, get(M::kWptrPollHi));
  write(kCpHqdPqDoorbellControl, get(M::kDoorbellControl));
  write(kCpHqdPersistentState, get(M::kPersistentState));
  write(kCpHqdActive, get(M::kActive));
  select(0, 0, 0, 0);
}

AmdGfx11Rings::Error AmdGfx11Rings::mes_submit(uint32_t (&frame)[kMesFrameDwords], uint32_t status_dword, MesReport* report) {
  // The frame's completion status goes to its own slot (1 once done); the QUERY_SCHEDULER_STATUS after it writes the ring's fence.
  const uint64_t status = writeback_.mc + kMesStatusSlot, fence = writeback_.mc + kMesFenceSlot;
  memory_.write32(writeback_, kMesStatusSlot, 0);
  memory_.write32(writeback_, kMesStatusSlot + 4, 0);
  frame[status_dword] = lo(status);
  frame[status_dword + 1] = hi(status);
  frame[status_dword + 2] = 1;
  frame[status_dword + 3] = 0;
  for (uint32_t dword : frame) emit(mes_, dword);
  const uint32_t sequence = ++mes_sequence_;
  uint32_t query[kMesFrameDwords] = {};
  query[0] = mes_header(kMesOpQueryStatus);
  query[kMesQueryApiStatus] = lo(fence);
  query[kMesQueryApiStatus + 1] = hi(fence);
  query[kMesQueryApiStatus + 2] = sequence;
  for (uint32_t dword : query) emit(mes_, dword);
  commit(mes_);
  // (The first frame finds the way the MES takes its write pointer, as the other rings do; amdgpu uses the doorbell.)
  Status::Kick way = mes_.way;
  bool done = false;
  if (way == Status::Kick::None) {
    way = settle(mes_, [&] { return memory_.read32(writeback_, kMesFenceSlot) == sequence; });
    done = way != Status::Kick::None;
  } else {
    done = poll(kMesTimeoutUs, [&] { return memory_.read32(writeback_, kMesFenceSlot) == sequence; });
  }
  report->kick = way;
  report->fence = memory_.read32(writeback_, kMesFenceSlot);
  report->api_status = memory_.read32(writeback_, kMesStatusSlot);
  if (!done || report->api_status == 0) [[unlikely]] return Error::Timeout;
  return Error::None;
}

void AmdGfx11Rings::mes_dump(MesReport* r) {
  r->mes_cntl = read(kCpMesCntl);
  select(kMesMe, kMesSchedPipe, 0, 0);
  r->sched_ip = read(kCpMesInstrPntr);
  r->sched_active = read(kCpHqdActive);
  r->sched_rptr = read(kCpHqdPqRptr);
  r->sched_wptr = read(kCpHqdPqWptrLo);
  select(kMesMe, kMesKiqPipe, 0, 0);
  r->kiq_ip = read(kCpMesInstrPntr);
  select(0, 0, 0, 0);
}

AmdGfx11Rings::Error AmdGfx11Rings::start_mes(MesReport* r) {
  const uint64_t began = now();
  if (mes_on_ || !mes_kiq_ || !kiq_on_ || kiq_.way == Status::Kick::None) [[unlikely]] return Error::BadState;
  // mes_v11_0_get_fw_version: each pipe's firmware says its version in CP_MES_GP3_LO.
  select(kMesMe, kMesSchedPipe, 0, 0);
  r->sched_version = read(kCpMesGp3Lo);
  select(kMesMe, kMesKiqPipe, 0, 0);
  r->kiq_version = read(kCpMesGp3Lo);
  select(0, 0, 0, 0);
  mes_version_ = r->sched_version & kMesVersionMask;
  mes_api_ = (r->sched_version >> 12) & 0xFFF;
  auto fail = [&](MesStep step, Error e) {
    r->step = step;
    mes_dump(r);
    r->microseconds = now() - began;
    return e;
  };
  // amdgpu maps kernel queues through the MES only from firmware 0x47 on (enable_legacy_queue_map); older firmware is not driven here.
  if (mes_version_ < kMesLegacyQueueMapVersion) [[unlikely]] return fail(MesStep::NoFirmware, Error::BadState);
  if (!allocate_ring(mes_, kMesRingBytes, kMesRptrSlot, kMesWptrSlot) || !allocate_page(mes_.mqd, kMqdBytes) ||
      !allocate_page(mes_resource1_, 4096)) [[unlikely]]
    return fail(MesStep::SchedulerMap, Error::NoMemory);
  mes_.me = kMesMe;
  mes_.pipe = kMesSchedPipe;
  mes_.doorbell = kMesSchedDoorbellIndex;
  mes_.align_mask = 1;   // mes_v11_0_ring_funcs: align_mask 1, nop 0
  mes_.nop = 0;
  constexpr uint64_t kSlots[] = {kMesSchedContextSlot, kMesQueryFenceSlot, kMesStatusSlot, kMesFenceSlot};
  for (uint64_t slot : kSlots) {
    memory_.write32(writeback_, slot, 0);
    memory_.write32(writeback_, slot + 4, 0);
  }

  // mes_v11_0_queue_init(AMDGPU_MES_SCHED_PIPE): the MQD, then MAP_QUEUES through the KIQ and a KIQ ring test (mes_v11_0_kiq_enable_queue).
  init_mes_mqd(mes_, mes_eop_);
  map_queue(mes_);
  Status mapped;
  if (kiq_round(&mapped) != Error::None) [[unlikely]] return fail(MesStep::SchedulerMap, Error::Timeout);

  // mes_v11_0_set_hw_resources.
  {
    using H = MesHwResources;
    uint32_t f[kMesFrameDwords] = {};
    f[0] = mes_header(kMesOpSetHwResources);
    f[H::kVmidMaskMmhub] = kMesVmidMask;
    f[H::kVmidMaskGfxhub] = kMesVmidMask;
    f[H::kGdsSize] = kMesGdsSize;
    f[H::kPagingVmid] = 0;
    for (uint32_t i = 0; i < 4; ++i) f[H::kComputeHqdMask + i] = kMesComputeHqdMask;   // (MEC 1's four pipes only, as amdgpu)
    for (uint32_t i = 0; i < kGfxPipes; ++i) f[H::kGfxHqdMask + i] = kMesGfxHqdMask;
    f[H::kSdmaHqdMask] = kMesSdmaHqdMask;   // (one SDMA engine on Strix Halo)
    const uint64_t context = writeback_.mc + kMesSchedContextSlot, query = writeback_.mc + kMesQueryFenceSlot;
    f[H::kSchedContext] = lo(context);
    f[H::kSchedContext + 1] = hi(context);
    f[H::kQueryStatusFence] = lo(query);
    f[H::kQueryStatusFence + 1] = hi(query);
    for (uint32_t i = 0; i < 5; ++i) {
      f[H::kGcBase + i] = static_cast<uint32_t>(b_.gc[i]);
      f[H::kMmhubBase + i] = static_cast<uint32_t>(b_.mmhub[i]);
      f[H::kOsssysBase + i] = static_cast<uint32_t>(b_.osssys[i]);
    }
    f[H::kFlags] = H::kFlagsValue;
    if (mes_submit(f, H::kApiStatus, r) != Error::None) [[unlikely]] return fail(MesStep::HwResources, Error::Timeout);
  }
  // mes_v11_0_set_hw_resources_1 (firmware 0x52 and newer): the cleaner shader's fence page, the MES info context on (its buffer is only given
  // under SR-IOV).
  if (mes_version_ >= kMesHwResources1Version) {
    using H = MesHwResources1;
    uint32_t f[kMesFrameDwords] = {};
    f[0] = mes_header(kMesOpSetHwResources1);
    f[H::kFlags] = 1;
    f[H::kCleanerShaderFence] = lo(mes_resource1_.mc);
    f[H::kCleanerShaderFence + 1] = hi(mes_resource1_.mc);
    if (mes_submit(f, H::kApiStatus, r) != Error::None) [[unlikely]] return fail(MesStep::HwResources1, Error::Timeout);
  }
  // mes_v11_0_query_sched_status.
  {
    uint32_t f[kMesFrameDwords] = {};
    f[0] = mes_header(kMesOpQueryStatus);
    if (mes_submit(f, kMesQueryApiStatus, r) != Error::None) [[unlikely]] return fail(MesStep::QueryStatus, Error::Timeout);
  }
  mes_on_ = true;

  // amdgpu_gfx_mes_enable_kcq: SET_RESOURCES on the KIQ with every queue (queue mask ~0; VMID mask 0, unmap latency 0xA, queue type KIQ, no
  // cleaner shader), and a KIQ ring test.
  emit(kiq_, packet3(kOpSetResources, 6));
  emit(kiq_, 0u | 0xAu << 16 | 0u << 29);
  emit(kiq_, 0xFFFFFFFFu);
  emit(kiq_, 0xFFFFFFFFu);
  for (int i = 0; i < 4; ++i) emit(kiq_, 0);
  if (kiq_round(&mapped) != Error::None) [[unlikely]] return fail(MesStep::SetResources, Error::Timeout);
  r->step = MesStep::Done;
  mes_dump(r);
  r->microseconds = now() - began;
  return Error::None;
}

AmdGfx11Rings::Error AmdGfx11Rings::mes_add_queue(const Ring& ring, uint32_t queue_type, MesReport* report) {
  // mes_v11_0_map_legacy_queue: ADD_QUEUE with map_legacy_kq; the queue's doorbell, MQD, write pointer, pipe and queue (0).
  using A = MesAddQueue;
  uint32_t f[kMesFrameDwords] = {};
  f[0] = mes_header(kMesOpAddQueue);
  const uint64_t wptr = writeback_.mc + ring.wptr_slot;
  f[A::kDoorbellOffset] = ring.doorbell;
  f[A::kMqdAddr] = lo(ring.mqd.mc);
  f[A::kMqdAddr + 1] = hi(ring.mqd.mc);
  f[A::kWptrAddr] = lo(wptr);
  f[A::kWptrAddr + 1] = hi(wptr);
  f[A::kQueueType] = queue_type;
  f[A::kFlags] = A::kMapLegacyKq;
  f[A::kPipeId] = ring.pipe;
  f[A::kQueueId] = 0;
  return mes_submit(f, A::kApiStatus, report);
}

AmdGfx11Rings::Error AmdGfx11Rings::mes_remove_queue(const Ring& ring, uint32_t queue_type, MesReport* report) {
  // mes_v11_0_unmap_legacy_queue: REMOVE_QUEUE with unmap_legacy_queue (gfx: PREEMPT_QUEUES; compute: RESET_QUEUES, which from firmware 0x60
  // also asks for remove_queue_after_reset).
  using R = MesRemoveQueue;
  uint32_t f[kMesFrameDwords] = {};
  f[0] = mes_header(kMesOpRemoveQueue);
  f[R::kDoorbellOffset] = ring.doorbell;
  const bool after_reset = queue_type == kMesQueueTypeCompute && mes_version_ >= kMesRemoveAfterResetVersion;
  f[R::kFlags] = R::kUnmapLegacyQueue | (after_reset ? kMesRemoveAfterReset : 0);
  f[R::kPipeId] = ring.pipe;
  f[R::kQueueId] = 0;
  f[R::kQueueType] = queue_type;
  return mes_submit(f, R::kApiStatus, report);
}

void AmdGfx11Rings::mes_stop() {
  if (!mes_pipes_on_) return;
  // mes_v11_0_kiq_hw_fini: the scheduler queue dequeued through its registers (mes_v11_0_kiq_dequeue), then the pipes halted.
  select(kMesMe, kMesSchedPipe, 0, 0);
  if (read(kCpHqdActive) & 1) {
    write(kCpHqdDequeueRequest, 1);
    (void)poll(kTimeoutUs, [&] { return (read(kCpHqdActive) & 1) == 0; });
  }
  const uint32_t doorbell = read(kCpHqdPqDoorbellControl);
  write(kCpHqdPqDoorbellControl, (doorbell & ~(1u << 30)) | 1u << 31);   // DOORBELL_EN off, DOORBELL_HIT
  write(kCpHqdPqDoorbellControl, 0);
  write(kCpHqdPqWptrLo, 0);
  write(kCpHqdPqWptrHi, 0);
  write(kCpHqdPqRptr, 0);
  select(0, 0, 0, 0);
  mes_on_ = false;
  mes_enable(false);
}


namespace {
// A user queue's doorbell: inside the MEC's range (in the doorbell page, 64 bits) and not one of the kernel's queues'.
bool user_doorbell_ok(uint32_t index) {
  constexpr uint32_t kKernel[] = {AmdGfx11Rings::kKiqDoorbellIndex, AmdGfx11Rings::kComputeDoorbellIndex, AmdGfx11Rings::kMesSchedDoorbellIndex,
                                  AmdGfx11Rings::kMesKiqDoorbellIndex};
  bool clash = false;
  for (uint32_t used : kKernel) clash |= (index | 1) == (used | 1);
  const uint64_t bytes = uint64_t{index} * 4;
  return !clash && (index & 1) == 0 && bytes >= AmdGfx11Rings::kMecDoorbellRangeLower && bytes + 8 <= AmdGfx11Rings::kMecDoorbellRangeUpper;
}
}  // namespace

AmdGfx11Rings::Error AmdGfx11Rings::add_user_compute_queue(const UserProcess& process, const UserQueueSpec& spec, const AmdCarveOut::Block& mqd,
                                                           const AmdCarveOut::Block& gang, UserQueue* queue, MesReport* report) {
  if (!mes_on_ || queue == nullptr || queue->mapped) [[unlikely]] return Error::BadState;
  // amdgpu_userq_create's checks: a process with an address space, its contexts, a ring of a power-of-two size, aligned addresses inside the
  // process's half of the space, and a doorbell of its own.
  const bool sizes = spec.ring_bytes >= 1024 && spec.ring_bytes <= (2u << 20) && (spec.ring_bytes & (spec.ring_bytes - 1)) == 0;
  const bool aligned = ((spec.ring_va | spec.eop_va) & 0xFF) == 0 && ((spec.rptr_va | spec.wptr_va | spec.wptr_mc) & 7) == 0;
  const uint64_t end = AmdGpuVm::kVaEnd;
  const bool inside = spec.ring_va < end && spec.ring_bytes <= end - spec.ring_va && spec.rptr_va < end - 8 && spec.wptr_va < end - 8 &&
                      spec.eop_va < end - kEopBytes;
  if (process.pasid == 0 || process.pasid > 0xFFFF || !(process.page_table & 1) || process.context.bytes < 4096 || mqd.bytes < kMqdBytes ||
      gang.bytes < 4096 || !sizes || !aligned || !inside || spec.wptr_mc == 0 || spec.priority > kMesPriorityRealtime ||
      !user_doorbell_ok(spec.doorbell)) [[unlikely]]
    return Error::BadState;

  memory_.fill(mqd, 0, mqd.bytes, 0);
  memory_.fill(gang, 0, gang.bytes, 0);
  ComputeQueueAddresses q;
  q.mqd = mqd.mc;
  q.ring = spec.ring_va;
  q.ring_bytes = spec.ring_bytes;
  q.rptr = spec.rptr_va;
  q.wptr = spec.wptr_va;
  q.eop = spec.eop_va;
  q.doorbell = spec.doorbell;
  write_compute_mqd(mqd, q, false, false);

  // mes_v11_0_add_hw_queue.
  using A = MesAddQueue;
  uint32_t f[kMesFrameDwords] = {};
  f[0] = mes_header(kMesOpAddQueue);
  auto put64 = [&](uint32_t dword, uint64_t value) {
    f[dword] = lo(value);
    f[dword + 1] = hi(value);
  };
  f[A::kProcessId] = process.pasid;
  put64(A::kPageTableBase, process.page_table);
  put64(A::kProcessVaStart, 0);
  put64(A::kProcessVaEnd, kMesProcessVaEnd - 1);   // (max_pfn - 1, as mes_userq_map passes it)
  put64(A::kProcessQuantum, kMesProcessQuantum);
  put64(A::kProcessContext, process.context.mc);
  put64(A::kGangQuantum, kMesGangQuantum);
  put64(A::kGangContext, gang.mc);
  f[A::kInprocessGangPriority] = kMesPriorityNormal;
  f[A::kGangGlobalPriority] = spec.priority;
  f[A::kDoorbellOffset] = spec.doorbell;
  put64(A::kMqdAddr, mqd.mc);
  put64(A::kWptrAddr, mes_api_ >= kMesApiWptrMc ? spec.wptr_mc : spec.wptr_va);
  f[A::kQueueType] = kMesQueueTypeCompute;
  f[A::kGdsSize] = spec.ring_bytes / 4;   // (for KFD's AQL queues the MES reads the queue's size here; amdgpu sets it for every queue)
  f[A::kVmContextCntl] = read(kGcvmContext1Cntl);
  const Error e = mes_submit(f, A::kApiStatus, report);
  if (e != Error::None) [[unlikely]] return e;
  queue->spec = spec;
  queue->pasid = process.pasid;
  queue->mqd = mqd;
  queue->gang = gang;
  queue->mapped = true;
  return Error::None;
}

AmdGfx11Rings::Error AmdGfx11Rings::remove_user_queue(UserQueue* queue, MesReport* report) {
  if (!mes_on_ || queue == nullptr || !queue->mapped) [[unlikely]] return Error::BadState;
  // mes_v11_0_remove_hw_queue as mes_userq_unmap calls it (no unmap_legacy_queue, no remove_queue_after_reset).
  using R = MesRemoveQueue;
  uint32_t f[kMesFrameDwords] = {};
  f[0] = mes_header(kMesOpRemoveQueue);
  f[R::kDoorbellOffset] = queue->spec.doorbell;
  f[R::kGangContext] = lo(queue->gang.mc);
  f[R::kGangContext + 1] = hi(queue->gang.mc);
  f[R::kQueueType] = kMesQueueTypeCompute;
  const Error e = mes_submit(f, R::kApiStatus, report);
  if (e != Error::None) [[unlikely]] return e;
  queue->mapped = false;
  return Error::None;
}

AmdGfx11Rings::Error AmdGfx11Rings::reset_user_queue(UserQueue* queue, MesReport* report) {
  if (!mes_on_ || queue == nullptr || !queue->mapped) [[unlikely]] return Error::BadState;
  using X = MesReset;
  uint32_t f[kMesFrameDwords] = {};
  f[0] = mes_header(kMesOpReset);
  f[X::kFlags] = X::kResetQueueOnly;
  f[X::kDoorbellOffset] = queue->spec.doorbell;
  f[X::kQueueType] = kMesQueueTypeCompute;
  return mes_submit(f, X::kApiStatus, report);
}

AmdGfx11Rings::Error AmdGfx11Rings::invalidate_tlbs(uint64_t page_table, AmdTlbFlusher& hubs, uint32_t* vmids) {
  *vmids = 0;
  if (!(page_table & 1)) [[unlikely]] return Error::BadState;
  constexpr uint32_t kFlushType = 2;   // amdgpu_vm_update_range's flush: heavyweight, the PDEs too
  bool acknowledged = true;
  for (uint32_t vmid = 1; vmid < 16; ++vmid) {
    const Reg lo_reg{kGcvmContext0Base.segment, kGcvmContext0Base.offset + vmid * 2};
    const Reg hi_reg{kGcvmContext0Base.segment, kGcvmContext0Base.offset + vmid * 2 + 1};
    if ((uint64_t{read(hi_reg)} << 32 | read(lo_reg)) != page_table) continue;
    *vmids |= 1u << vmid;
    acknowledged &= hubs.flush_vmid(vmid, kFlushType);
  }
  return acknowledged ? Error::None : Error::Timeout;
}

bool AmdGfx11Rings::ring_doorbell(uint32_t index, uint64_t wptr) {
  if (!doorbells_.valid() || uint64_t{index} * 4 + 8 > doorbells_.length()) [[unlikely]] return false;
  doorbells_.write64(uint64_t{index} * 4, wptr);
  return true;
}

}  // namespace hardware
