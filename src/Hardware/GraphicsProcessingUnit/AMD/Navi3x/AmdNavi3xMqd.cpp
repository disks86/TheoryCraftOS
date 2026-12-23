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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqd.hpp"

namespace hardware::amd_navi3x {

namespace {

namespace gc = reg::gc;
using driver::RegisterField;

constexpr uint32_t mask32(RegisterField f) { return static_cast<uint32_t>(f.mask()); }
constexpr uint32_t place32(RegisterField f, uint32_t v) { return static_cast<uint32_t>(f.place(v)); }
constexpr uint32_t set_field(uint32_t value, RegisterField f, uint32_t v) { return (value & ~mask32(f)) | place32(f, v); }
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr bool fits48(uint64_t a) { return (a >> 48) == 0; }
constexpr bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

// log2(bytes / 4) - 1 for a ring of at least 32 bytes: the RB_BUFSZ / QUEUE_SIZE encoding (6-bit field).
[[nodiscard]] bool ring_size_field(uint32_t bytes, uint32_t* out) {
  if (!power_of_two(bytes) || bytes < 32) [[unlikely]] return false;
  *out = static_cast<uint32_t>(__builtin_ctz(bytes / 4)) - 1;
  return *out < 64;
}

bool doorbell_fits(uint32_t slot) { return slot < (1u << 26); }

void zero(ArrayView<uint32_t> mqd, uint32_t dwords) {
  for (uint32_t i = 0; i < dwords; ++i) mqd[i] = 0;
}

}  // namespace

const char* mqd_error_name(MqdError error) {
  switch (error) {
    case MqdError::None: return "none";
    case MqdError::TooSmall: return "mqd too small";
    case MqdError::BadRing: return "bad ring size";
    case MqdError::BadAddress: return "bad address";
    case MqdError::BadEop: return "bad eop size";
    case MqdError::BadDoorbell: return "bad doorbell";
  }
  return "unknown";
}

MqdError build_gfx_mqd(ArrayView<uint32_t> mqd, const GfxQueueSpec& spec) {
  namespace m = mqd::gfx;
  if (mqd.size() < m::kDwords) [[unlikely]] return MqdError::TooSmall;
  uint32_t bufsz = 0;
  if (!ring_size_field(spec.ring_bytes, &bufsz)) [[unlikely]] return MqdError::BadRing;
  const uint64_t addresses[] = {spec.mqd_gpu, spec.ring_gpu, spec.rptr_report_gpu, spec.wptr_poll_gpu, spec.shadow_gpu, spec.gds_backup_gpu,
                                spec.csa_gpu, spec.fence_gpu};
  for (const uint64_t a : addresses) {
    if (!fits48(a)) [[unlikely]] return MqdError::BadAddress;
  }
  if ((spec.mqd_gpu & 3) != 0 || (spec.ring_gpu & 0xFF) != 0 || (spec.rptr_report_gpu & 3) != 0 || (spec.wptr_poll_gpu & 3) != 0) [[unlikely]] {
    return MqdError::BadAddress;
  }
  if (!doorbell_fits(spec.doorbell_slot)) [[unlikely]] return MqdError::BadDoorbell;

  zero(mqd, m::kDwords);
  mqd[m::kShadowBaseLo] = lo32(spec.shadow_gpu), mqd[m::kShadowBaseHi] = hi32(spec.shadow_gpu);
  mqd[m::kGdsBkupBaseLo] = lo32(spec.gds_backup_gpu), mqd[m::kGdsBkupBaseHi] = hi32(spec.gds_backup_gpu);
  mqd[m::kFwWorkAreaBaseLo] = lo32(spec.csa_gpu), mqd[m::kFwWorkAreaBaseHi] = hi32(spec.csa_gpu);
  mqd[m::kFenceAddressLo] = lo32(spec.fence_gpu), mqd[m::kFenceAddressHi] = hi32(spec.fence_gpu);
  mqd[m::kCpGfxHqdWptr] = 0, mqd[m::kCpGfxHqdWptrHi] = 0;
  mqd[m::kCpMqdBaseAddr] = lo32(spec.mqd_gpu) & 0xFFFFFFFCu, mqd[m::kCpMqdBaseAddrHi] = hi32(spec.mqd_gpu);
  using Mc = gc::CpGfxMqdControl;
  mqd[m::kCpGfxMqdControl] = set_field(set_field(set_field(kGfxMqdControlDefault, Mc::kVmid, 0), Mc::kPrivState, 1), Mc::kCachePolicy, 0);
  mqd[m::kCpGfxHqdVmid] = 0;
  mqd[m::kCpGfxHqdQueuePriority] = place32(gc::CpGfxHqdQueuePriority::kPriorityLevel, spec.high_priority ? 1 : 0);
  mqd[m::kCpGfxHqdQuantum] = set_field(kGfxHqdQuantumDefault, gc::CpGfxHqdQuantum::kQuantumEn, 1);
  const uint64_t base = spec.ring_gpu >> 8;
  mqd[m::kCpGfxHqdBase] = lo32(base), mqd[m::kCpGfxHqdBaseHi] = hi32(base);
  mqd[m::kCpGfxHqdRptrAddr] = lo32(spec.rptr_report_gpu) & 0xFFFFFFFCu, mqd[m::kCpGfxHqdRptrAddrHi] = hi32(spec.rptr_report_gpu) & 0xFFFF;
  mqd[m::kCpRbWptrPollAddrLo] = lo32(spec.wptr_poll_gpu) & 0xFFFFFFFCu, mqd[m::kCpRbWptrPollAddrHi] = hi32(spec.wptr_poll_gpu) & 0xFFFF;
  using C = gc::CpGfxHqdCntl;
  uint32_t cntl = set_field(kGfxHqdCntlDefault, C::kRbBufsz, bufsz);
  cntl = set_field(cntl, C::kRbBlksz, bufsz - 2);
  cntl = set_field(cntl, C::kKmdQueue, spec.kernel_queue ? 1 : 0);
  cntl = set_field(cntl, C::kRbNonPriv, spec.kernel_queue ? 0 : 1);
  cntl = set_field(cntl, C::kTmzMatch, spec.tmz ? 1 : 0);
  mqd[m::kCpGfxHqdCntl] = cntl;
  using D = gc::CpRbDoorbellControl;
  mqd[m::kCpRbDoorbellControl] = place32(D::kDoorbellOffset, spec.doorbell_slot) | place32(D::kDoorbellEn, 1);
  mqd[m::kCpGfxHqdRptr] = 0;
  mqd[m::kCpGfxHqdActive] = 1;
  return MqdError::None;
}

MqdError build_compute_mqd(ArrayView<uint32_t> mqd, const ComputeQueueSpec& spec) {
  namespace m = mqd::compute;
  if (mqd.size() < m::kDwords) [[unlikely]] return MqdError::TooSmall;
  uint32_t queue_size = 0;
  if (!ring_size_field(spec.ring_bytes, &queue_size)) [[unlikely]] return MqdError::BadRing;
  if (!power_of_two(spec.eop_bytes) || spec.eop_bytes < 8 || __builtin_ctz(spec.eop_bytes / 4) - 1 >= 64) [[unlikely]] return MqdError::BadEop;
  const uint64_t addresses[] = {spec.mqd_gpu, spec.ring_gpu, spec.eop_gpu, spec.rptr_report_gpu, spec.wptr_poll_gpu, spec.fence_gpu};
  for (const uint64_t a : addresses) {
    if (!fits48(a)) [[unlikely]] return MqdError::BadAddress;
  }
  if ((spec.mqd_gpu & 3) != 0 || (spec.ring_gpu & 0xFF) != 0 || (spec.eop_gpu & 0xFF) != 0 || (spec.rptr_report_gpu & 3) != 0 ||
      (spec.wptr_poll_gpu & 7) != 0) [[unlikely]] {
    return MqdError::BadAddress;
  }
  if (!doorbell_fits(spec.doorbell_slot)) [[unlikely]] return MqdError::BadDoorbell;

  zero(mqd, m::kDwords);
  mqd[m::kHeader] = kComputeMqdHeader;
  mqd[m::kComputePipelinestatEnable] = 1;
  const uint32_t thread_mgmt[8] = {m::kComputeStaticThreadMgmtSe0, m::kComputeStaticThreadMgmtSe1, m::kComputeStaticThreadMgmtSe2,
                                   m::kComputeStaticThreadMgmtSe3, m::kComputeStaticThreadMgmtSe4, m::kComputeStaticThreadMgmtSe5,
                                   m::kComputeStaticThreadMgmtSe6, m::kComputeStaticThreadMgmtSe7};
  for (uint32_t se = 0; se < 8; ++se) mqd[thread_mgmt[se]] = spec.cu_mask[se];
  mqd[m::kComputeMiscReserved] = 7;
  const uint64_t eop = spec.eop_gpu >> 8;
  mqd[m::kCpHqdEopBaseAddrLo] = lo32(eop), mqd[m::kCpHqdEopBaseAddrHi] = hi32(eop);
  mqd[m::kCpHqdEopControl] = set_field(kHqdEopControlDefault, gc::CpHqdEopControl::kEopSize,
                                       static_cast<uint32_t>(__builtin_ctz(spec.eop_bytes / 4)) - 1);
  using Db = gc::CpHqdPqDoorbellControl;
  mqd[m::kCpHqdPqDoorbellControl] = place32(Db::kDoorbellOffset, spec.doorbell_slot) | place32(Db::kDoorbellEn, 1);
  mqd[m::kCpHqdDequeueRequest] = 0, mqd[m::kCpHqdPqRptr] = 0, mqd[m::kCpHqdPqWptrLo] = 0, mqd[m::kCpHqdPqWptrHi] = 0;
  mqd[m::kCpMqdBaseAddrLo] = lo32(spec.mqd_gpu) & 0xFFFFFFFCu, mqd[m::kCpMqdBaseAddrHi] = hi32(spec.mqd_gpu);
  mqd[m::kCpMqdControl] = set_field(kMqdControlDefault, gc::CpMqdControl::kVmid, 0);
  const uint64_t base = spec.ring_gpu >> 8;
  mqd[m::kCpHqdPqBaseLo] = lo32(base), mqd[m::kCpHqdPqBaseHi] = hi32(base);
  using P = gc::CpHqdPqControl;
  uint32_t pq = set_field(kHqdPqControlDefault, P::kQueueSize, queue_size);
  // The MES pipe queues end up with RPTR_BLOCK_SIZE 0 (7.5 step 3: the reference driver's double shift); kernel and user queues use 9.
  pq = set_field(pq, P::kRptrBlockSize, spec.mes_pipe_queue ? 0 : 9);
  pq = set_field(pq, P::kUnordDispatch, 1);
  pq = set_field(pq, P::kTunnelDispatch, spec.high_priority ? 1 : 0);
  pq = set_field(pq, P::kPrivState, spec.kernel_queue ? 1 : 0);
  pq = set_field(pq, P::kKmdQueue, spec.kernel_queue ? 1 : 0);
  pq = set_field(pq, P::kTmz, spec.tmz ? 1 : 0);
  pq = set_field(pq, P::kNoUpdateRptr, spec.mes_pipe_queue ? 1 : 0);
  mqd[m::kCpHqdPqControl] = pq;
  mqd[m::kCpHqdPqRptrReportAddrLo] = lo32(spec.rptr_report_gpu) & 0xFFFFFFFCu;
  mqd[m::kCpHqdPqRptrReportAddrHi] = hi32(spec.rptr_report_gpu) & 0xFFFF;
  mqd[m::kCpHqdPqWptrPollAddrLo] = lo32(spec.wptr_poll_gpu) & 0xFFFFFFF8u;
  mqd[m::kCpHqdPqWptrPollAddrHi] = hi32(spec.wptr_poll_gpu) & 0xFFFF;
  mqd[m::kCpHqdVmid] = 0;
  mqd[m::kCpHqdPersistentState] = set_field(kHqdPersistentStateDefault, gc::CpHqdPersistentState::kPreloadSize, 0x55);
  mqd[m::kCpHqdIbControl] = set_field(kHqdIbControlDefault, gc::CpHqdIbControl::kMinIbAvailSize, 3);
  mqd[m::kCpHqdIqTimer] = 0;
  if (spec.high_priority) {
    mqd[m::kCpHqdPipePriority] = 2, mqd[m::kCpHqdQueuePriority] = 15;
  } else {
    mqd[m::kCpHqdPipePriority] = spec.pipe_priority, mqd[m::kCpHqdQueuePriority] = spec.queue_priority;
  }
  using Q = gc::CpHqdQuantum;
  mqd[m::kCpHqdQuantum] = spec.mes_pipe_queue ? 0 : place32(Q::kQuantumEn, 1) | place32(Q::kQuantumScale, 1) | place32(Q::kQuantumDuration, 1);
  mqd[m::kCpHqdActive] = spec.active || spec.mes_pipe_queue ? 1 : 0;
  mqd[m::kFenceAddressLo] = lo32(spec.fence_gpu), mqd[m::kFenceAddressHi] = hi32(spec.fence_gpu);
  return MqdError::None;
}

LoadError program_compute_hqd(AmdNavi3xGc& gc, uint32_t me, uint32_t pipe, uint32_t queue, ArrayView<const uint32_t> mqd) {
  namespace m = mqd::compute;
  if (mqd.size() < m::kDwords || me > 3 || pipe > 3 || queue > 7) [[unlikely]] return LoadError::NotApplicable;
  gc.select_queue(me, pipe, queue, 0);
  gc.set_field<gc::CpHqdVmid>(gc::CpHqdVmid::kVmid, mqd[m::kCpHqdVmid] & 0xF);
  gc.set_field<gc::CpHqdPqDoorbellControl>(gc::CpHqdPqDoorbellControl::kDoorbellEn, 0);
  gc.write<gc::CpMqdBaseAddr>(mqd[m::kCpMqdBaseAddrLo]);
  gc.write<gc::CpMqdBaseAddrHi>(mqd[m::kCpMqdBaseAddrHi]);
  gc.write<gc::CpMqdControl>(0);
  gc.write<gc::CpHqdPqBase>(mqd[m::kCpHqdPqBaseLo]);
  gc.write<gc::CpHqdPqBaseHi>(mqd[m::kCpHqdPqBaseHi]);
  gc.write<gc::CpHqdPqRptrReportAddr>(mqd[m::kCpHqdPqRptrReportAddrLo]);
  gc.write<gc::CpHqdPqRptrReportAddrHi>(mqd[m::kCpHqdPqRptrReportAddrHi]);
  gc.write<gc::CpHqdPqControl>(mqd[m::kCpHqdPqControl]);
  gc.write<gc::CpHqdPqWptrPollAddr>(mqd[m::kCpHqdPqWptrPollAddrLo]);
  gc.write<gc::CpHqdPqWptrPollAddrHi>(mqd[m::kCpHqdPqWptrPollAddrHi]);
  gc.write<gc::CpHqdPqDoorbellControl>(mqd[m::kCpHqdPqDoorbellControl]);
  gc.write<gc::CpHqdPersistentState>(mqd[m::kCpHqdPersistentState]);
  gc.write<gc::CpHqdActive>(1);
  gc.select_none();
  return gc.faulted() ? LoadError::Unreachable : LoadError::None;
}

void mes_disable(AmdNavi3xGc& gc) {
  using C = gc::CpMesCntl;
  const uint32_t clear = mask32(C::kMesPipe0Active) | mask32(C::kMesPipe1Active);
  const uint32_t set = mask32(C::kMesInvalidateIcache) | mask32(C::kMesPipe0Reset) | mask32(C::kMesPipe1Reset) | mask32(C::kMesHalt);
  (void)gc.update<C>(clear | set, set);
}

LoadError mes_enable(AmdNavi3xGc& gc, driver::ITimeSource& time, const MesPipeStart& scheduler, const MesPipeStart* kiq_pipe,
                     const MesEventLog* log) {
  const MesPipeStart* pipes[2] = {&scheduler, kiq_pipe};
  for (const MesPipeStart* p : pipes) {
    if (p && (p->start_address & 3) != 0) [[unlikely]] return LoadError::BadImage;
  }
  if (log && log->bytes != 0) {
    const uint64_t value = log->gpu + log->bytes;
    if (value < log->gpu) [[unlikely]] return LoadError::BadImage;
    gc.write<gc::CpMesMscratchLo>(lo32(value));
    gc.write<gc::CpMesMscratchHi>(hi32(value));
  }
  using C = gc::CpMesCntl;
  const uint32_t resets = mask32(C::kMesPipe0Reset) | (kiq_pipe ? mask32(C::kMesPipe1Reset) : 0);
  gc.write<C>(gc.read<C>() | resets);
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    if (!pipes[pipe]) continue;
    const uint64_t start = pipes[pipe]->start_address >> 2;
    gc.select_queue(kMesMe, pipe, 0, 0);
    gc.write<gc::CpMesPrgrmCntrStart>(lo32(start));
    gc.write<gc::CpMesPrgrmCntrStartHi>(hi32(start));
  }
  gc.select_none();
  // ACTIVE bits only: this also clears the resets (and HALT, INVALIDATE_ICACHE).
  gc.write<C>(mask32(C::kMesPipe0Active) | (kiq_pipe ? mask32(C::kMesPipe1Active) : 0));
  time.delay_us(kMesStartWaitUs);
  return gc.faulted() ? LoadError::Unreachable : LoadError::None;
}

void set_kiq_scheduler(AmdNavi3xGc& gc, bool mes_kiq, uint32_t pipe, uint32_t queue) {
  using S = gc::RlcCpSchedulers;
  if (mes_kiq) {
    gc.set_field<S>(S::kScheduler1, scheduler_byte(kMesMe, pipe, queue));
  } else {
    gc.set_field<S>(S::kScheduler0, scheduler_byte(1, pipe, queue));
  }
}

amd_core::MesVersion read_mes_version(AmdNavi3xGc& gc, uint32_t pipe) {
  gc.select_queue(kMesMe, pipe & 1, 0, 0);
  const uint32_t word = gc.read<gc::CpMesGp3Lo>();
  gc.select_none();
  return amd_core::decode_mes_version(word);
}

LoadError mes_direct_load_and_enable(AmdNavi3xGc& gc, driver::ITimeSource& time, const uint64_t code[2], const uint64_t data[2],
                                     const MesPipeStart& scheduler, const MesPipeStart* kiq_pipe) {
  mes_disable(gc);
  const uint32_t pipes = kiq_pipe ? 2 : 1;
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    const LoadError e = direct_load_mes(gc, pipe, code[pipe], data[pipe]);
    if (e != LoadError::None) [[unlikely]] return e;
  }
  return mes_enable(gc, time, scheduler, kiq_pipe);
}

}  // namespace hardware::amd_navi3x
