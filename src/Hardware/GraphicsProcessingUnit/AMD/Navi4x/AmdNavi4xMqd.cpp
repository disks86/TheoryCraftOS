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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMqd.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;

constexpr bool fits(driver::RegisterField field, uint64_t value) { return field.bits >= 64 || value < (uint64_t{1} << field.bits); }
constexpr uint32_t with(uint32_t value, driver::RegisterField field, uint32_t field_value) {
  return (value & ~field.mask()) | field.place(field_value);
}
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// log2 of a power of two, or -1.
int32_t exact_log2(uint64_t value) {
  if (value == 0 || (value & (value - 1)) != 0) return -1;
  return __builtin_ctzll(value);
}

bool address_ok(uint64_t address, uint64_t alignment) { return address < kAddressLimit && (address & (alignment - 1)) == 0; }

MqdStatus check(uint64_t address, uint64_t alignment) {
  if (address >= kAddressLimit) [[unlikely]] return MqdStatus::kBadAddress;
  if ((address & (alignment - 1)) != 0) [[unlikely]] return MqdStatus::kBadAlignment;
  return MqdStatus::kOk;
}

void clear(ArrayView<uint32_t> out, uint32_t dwords) {
  for (uint32_t i = 0; i < dwords; ++i) out[i] = 0;
}

}  // namespace

const char* mqd_status_name(MqdStatus status) {
  switch (status) {
    case MqdStatus::kOk: return "ok";
    case MqdStatus::kShort: return "output too short";
    case MqdStatus::kBadAlignment: return "misaligned address";
    case MqdStatus::kBadAddress: return "address above 48 bits";
    case MqdStatus::kBadSize: return "bad ring size";
    case MqdStatus::kBadValue: return "value does not fit its field";
  }
  return "?";
}

// --- v12_compute_mqd ------------------------------------------------------------------------------------------------------------------

MqdStatus compute_pq_control(const ComputeQueueConfig& c, uint32_t* out) {
  const int32_t log = exact_log2(c.ring_bytes);
  if (log < 3 || !fits(reg::kCpHqdPqControl_QueueSize, static_cast<uint64_t>(log - 3))) [[unlikely]] return MqdStatus::kBadSize;
  const bool kernel = c.kind != ComputeQueueKind::kUser;
  const bool firmware_queue = c.kind == ComputeQueueKind::kMes || c.kind == ComputeQueueKind::kKiq;
  uint32_t v = kCpHqdPqControlDefault;
  v = with(v, reg::kCpHqdPqControl_QueueSize, static_cast<uint32_t>(log - 3));   // log2(ring bytes / 4) - 1
  v = with(v, reg::kCpHqdPqControl_RptrBlockSize, 9);                             // log2(4096 / 4) - 1
  v = with(v, reg::kCpHqdPqControl_UnordDispatch, 1);
  v = with(v, reg::kCpHqdPqControl_TunnelDispatch, c.tunnel ? 1 : 0);
  v = with(v, reg::kCpHqdPqControl_Tmz, c.tmz ? 1 : 0);
  if (kernel) {
    v = with(v, reg::kCpHqdPqControl_PrivState, 1);
    v = with(v, reg::kCpHqdPqControl_KmdQueue, 1);
  }
  if (firmware_queue) v = with(v, reg::kCpHqdPqControl_NoUpdateRptr, 1);
  *out = v;
  return MqdStatus::kOk;
}

MqdStatus build_compute_mqd(const ComputeQueueConfig& c, ArrayView<uint32_t> out) {
  if (out.size() < mqd_compute::kDwords) [[unlikely]] return MqdStatus::kShort;
  MqdStatus status = MqdStatus::kOk;
  // Every input first: nothing is written when one is wrong.
  if ((status = check(c.mqd_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.ring_address, 256)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.eop_address, 256)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.rptr_report_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.wptr_poll_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  if (c.kind == ComputeQueueKind::kUser && !address_ok(c.fence_address, 4)) [[unlikely]] return check(c.fence_address, 4);
  uint32_t pq_control = 0;
  if ((status = compute_pq_control(c, &pq_control)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((c.doorbell && !fits(reg::kCpHqdPqDoorbellControl_DoorbellOffset, c.doorbell_index)) ||
      !fits(reg::kCpHqdPipePriority_PipePriority, c.pipe_priority) || !fits(reg::kCpHqdQueuePriority_PriorityLevel, c.queue_priority))
      [[unlikely]] {
    return MqdStatus::kBadValue;
  }

  namespace m = mqd_compute;
  clear(out, m::kDwords);
  out[m::kHeader] = kComputeMqdHeader;
  out[m::kComputePipelinestatEnable] = 1;
  out[m::kComputeStaticThreadMgmtSe0] = 0xFFFFFFFFu;
  out[m::kComputeStaticThreadMgmtSe1] = 0xFFFFFFFFu;
  out[m::kComputeStaticThreadMgmtSe2] = 0xFFFFFFFFu;
  out[m::kComputeStaticThreadMgmtSe3] = 0xFFFFFFFFu;
  out[m::kComputeMiscReserved] = 7;
  out[m::kCpHqdEopBaseAddrLo] = lo(c.eop_address >> 8);
  out[m::kCpHqdEopBaseAddrHi] = hi(c.eop_address >> 8);
  out[m::kCpHqdEopControl] = with(kCpHqdEopControlDefault, reg::kCpHqdEopControl_EopSize, 8);   // log2(2048 / 4) - 1
  out[m::kCpMqdBaseAddrLo] = lo(c.mqd_address) & ~3u;
  out[m::kCpMqdBaseAddrHi] = hi(c.mqd_address);
  out[m::kCpMqdControl] = with(kCpMqdControlDefault, reg::kCpMqdControl_Vmid, 0);
  out[m::kCpHqdPqBaseLo] = lo(c.ring_address >> 8);
  out[m::kCpHqdPqBaseHi] = hi(c.ring_address >> 8);
  out[m::kCpHqdPqRptrReportAddrLo] = lo(c.rptr_report_address) & ~3u;
  out[m::kCpHqdPqRptrReportAddrHi] = hi(c.rptr_report_address) & 0xFFFFu;
  out[m::kCpHqdPqWptrPollAddrLo] = lo(c.wptr_poll_address) & ~3u;
  out[m::kCpHqdPqWptrPollAddrHi] = hi(c.wptr_poll_address) & 0xFFFFu;
  out[m::kCpHqdPqControl] = pq_control;
  if (c.doorbell) {
    uint32_t v = with(c.doorbell_control_default, reg::kCpHqdPqDoorbellControl_DoorbellOffset, c.doorbell_index);
    v = with(v, reg::kCpHqdPqDoorbellControl_DoorbellEn, 1);
    v = with(v, reg::kCpHqdPqDoorbellControl_DoorbellSource, 0);
    v = with(v, reg::kCpHqdPqDoorbellControl_DoorbellHit, 0);
    out[m::kCpHqdPqDoorbellControl] = v;
  }
  out[m::kCpHqdPipePriority] = c.pipe_priority;
  out[m::kCpHqdQueuePriority] = c.queue_priority;
  out[m::kCpHqdDequeueRequest] = 0;
  out[m::kCpHqdVmid] = 0;
  out[m::kCpHqdActive] = 1;
  out[m::kCpHqdPersistentState] = with(kCpHqdPersistentStateDefault, reg::kCpHqdPersistentState_PreloadSize, 0x55);
  out[m::kCpHqdIbControl] = with(kCpHqdIbControlDefault, reg::kCpHqdIbControl_MinIbAvailSize, 3);
  if (c.kind == ComputeQueueKind::kMes) {
    out[m::kCpHqdQuantum] = c.mes_quantum_default;
    out[kMesQueueFlagDword] |= kMesQueueFlag;
  } else {
    uint32_t q = 0;
    q = with(q, reg::kCpHqdQuantum_QuantumEn, 1);
    q = with(q, reg::kCpHqdQuantum_QuantumScale, 1);
    q = with(q, reg::kCpHqdQuantum_QuantumDuration, 1);
    out[m::kCpHqdQuantum] = q;
  }
  out[m::kCpHqdPqRptr] = 0;
  out[m::kCpHqdPqWptrLo] = 0;
  out[m::kCpHqdPqWptrHi] = 0;
  if (c.kind == ComputeQueueKind::kUser) {
    out[m::kFenceAddressLo] = lo(c.fence_address);
    out[m::kFenceAddressHi] = hi(c.fence_address);
  }
  return MqdStatus::kOk;
}

// --- v12_gfx_mqd ----------------------------------------------------------------------------------------------------------------------

MqdStatus build_gfx_mqd(const GfxQueueConfig& c, ArrayView<uint32_t> out) {
  if (out.size() < mqd_gfx::kDwords) [[unlikely]] return MqdStatus::kShort;
  MqdStatus status = MqdStatus::kOk;
  if ((status = check(c.mqd_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.ring_address, 256)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.rptr_report_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.wptr_poll_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  if (c.user) {
    if ((status = check(c.shadow_address, kUserBufferAlignment)) != MqdStatus::kOk) [[unlikely]] return status;
    if ((status = check(c.fw_work_area_address, kUserBufferAlignment)) != MqdStatus::kOk) [[unlikely]] return status;
    if ((status = check(c.fence_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  }
  const int32_t log = exact_log2(c.ring_bytes);
  // RB_BUFSZ = log2(ring bytes / 4) - 1 and RB_BLKSZ = RB_BUFSZ - 2 must both be fields' values: at least 32 bytes.
  if (log < 5 || !fits(reg::kCpGfxHqdCntl_RbBufsz, static_cast<uint64_t>(log - 3))) [[unlikely]] return MqdStatus::kBadSize;
  if (!fits(reg::kCpRbDoorbellControl_DoorbellOffset, c.doorbell_index)) [[unlikely]] return MqdStatus::kBadValue;

  namespace m = mqd_gfx;
  clear(out, m::kDwords);
  const uint32_t bufsz = static_cast<uint32_t>(log - 3);
  out[m::kCpMqdBaseAddr] = lo(c.mqd_address) & ~3u;
  out[m::kCpMqdBaseAddrHi] = hi(c.mqd_address);
  uint32_t control = with(kCpGfxMqdControlDefault, reg::kCpGfxMqdControl_Vmid, 0);
  control = with(control, reg::kCpGfxMqdControl_PrivState, 1);
  out[m::kCpGfxMqdControl] = with(control, reg::kCpGfxMqdControl_CachePolicy, 0);
  out[m::kCpGfxHqdVmid] = 0;
  out[m::kCpGfxHqdQueuePriority] = 0;
  out[m::kCpGfxHqdQuantum] = with(kCpGfxHqdQuantumDefault, reg::kCpGfxHqdQuantum_QuantumEn, 1);
  out[m::kCpGfxHqdBase] = lo(c.ring_address >> 8);
  out[m::kCpGfxHqdBaseHi] = hi(c.ring_address >> 8);
  out[m::kCpGfxHqdRptrAddr] = lo(c.rptr_report_address) & ~3u;
  out[m::kCpGfxHqdRptrAddrHi] = hi(c.rptr_report_address) & 0xFFFFu;
  out[m::kCpRbWptrPollAddrLo] = lo(c.wptr_poll_address) & ~3u;
  out[m::kCpRbWptrPollAddrHi] = hi(c.wptr_poll_address) & 0xFFFFu;
  uint32_t cntl = with(kCpGfxHqdCntlDefault, reg::kCpGfxHqdCntl_RbBufsz, bufsz);
  cntl = with(cntl, reg::kCpGfxHqdCntl_RbBlksz, bufsz - 2);
  cntl = with(cntl, reg::kCpGfxHqdCntl_KmdQueue, c.user ? 0 : 1);
  cntl = with(cntl, reg::kCpGfxHqdCntl_TmzMatch, c.tmz ? 1 : 0);
  cntl = with(cntl, reg::kCpGfxHqdCntl_RbNonPriv, c.user ? 1 : 0);
  out[m::kCpGfxHqdCntl] = with(cntl, reg::kCpGfxHqdCntl_BufSwap, c.big_endian_host ? 1 : 0);
  out[m::kCpGfxHqdWptr] = 0;
  out[m::kCpGfxHqdWptrHi] = 0;
  uint32_t doorbell = with(0, reg::kCpRbDoorbellControl_DoorbellOffset, c.doorbell_index);
  out[m::kCpRbDoorbellControl] = with(doorbell, reg::kCpRbDoorbellControl_DoorbellEn, 1);
  out[m::kCpGfxHqdRptr] = 0;
  out[m::kCpGfxHqdActive] = 1;
  if (c.user) {
    out[m::kShadowBaseLo] = lo(c.shadow_address);
    out[m::kShadowBaseHi] = hi(c.shadow_address);
    out[m::kFwWorkAreaBaseLo] = lo(c.fw_work_area_address);
    out[m::kFwWorkAreaBaseHi] = hi(c.fw_work_area_address);
    out[m::kFenceAddressLo] = lo(c.fence_address);
    out[m::kFenceAddressHi] = hi(c.fence_address);
  }
  return MqdStatus::kOk;
}

// --- v12_sdma_mqd ---------------------------------------------------------------------------------------------------------------------

MqdStatus build_sdma_mqd(const SdmaQueueConfig& c, ArrayView<uint32_t> out) {
  if (out.size() < mqd_sdma::kDwords) [[unlikely]] return MqdStatus::kShort;
  MqdStatus status = MqdStatus::kOk;
  if ((status = check(c.ring_address, 256)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.rptr_report_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.wptr_poll_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.csa_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  if ((status = check(c.fence_address, 4)) != MqdStatus::kOk) [[unlikely]] return status;
  const int32_t log = exact_log2(c.ring_bytes);
  if (log < 2 || !fits(reg::kSdma0Queue0RbCntl_RbSize, static_cast<uint64_t>(log - 2))) [[unlikely]] return MqdStatus::kBadSize;
  if (!fits(reg::kSdma0Queue0DoorbellOffset_Offset, c.doorbell_index)) [[unlikely]] return MqdStatus::kBadValue;

  namespace m = mqd_sdma;
  clear(out, m::kDwords);
  uint32_t cntl = with(0, reg::kSdma0Queue0RbCntl_RbSize, static_cast<uint32_t>(log - 2));   // log2 of the ring's dwords
  cntl = with(cntl, reg::kSdma0Queue0RbCntl_RptrWritebackEnable, 1);
  cntl = with(cntl, reg::kSdma0Queue0RbCntl_RptrWritebackTimer, kSdmaRptrWritebackTimer);
  out[m::kSdmaxRlcxRbCntl] = with(cntl, reg::kSdma0Queue0RbCntl_McuWptrPollEnable, 1);
  out[m::kSdmaxRlcxRbBase] = lo(c.ring_address >> 8);
  out[m::kSdmaxRlcxRbBaseHi] = hi(c.ring_address >> 8);
  out[m::kSdmaxRlcxRbWptrPollAddrLo] = lo(c.wptr_poll_address);
  out[m::kSdmaxRlcxRbWptrPollAddrHi] = hi(c.wptr_poll_address);
  out[m::kSdmaxRlcxRbRptrAddrLo] = lo(c.rptr_report_address);
  out[m::kSdmaxRlcxRbRptrAddrHi] = hi(c.rptr_report_address);
  out[m::kSdmaxRlcxIbCntl] = c.ib_cntl;
  out[m::kSdmaxRlcxDoorbellOffset] = with(0, reg::kSdma0Queue0DoorbellOffset_Offset, c.doorbell_index);
  out[m::kSdmaxRlcxDoorbell] = with(0, reg::kSdma0Queue0Doorbell_Enable, 1);
  out[m::kSdmaxRlcxDoorbellLog] = 0;
  out[m::kSdmaxRlcxRbAqlCntl] = kSdmaRbAqlCntl;
  out[m::kSdmaxRlcxDummyReg] = kSdmaDummyReg;
  out[m::kSdmaxRlcxCsaAddrLo] = lo(c.csa_address);
  out[m::kSdmaxRlcxCsaAddrHi] = hi(c.csa_address);
  out[m::kSdmaxRlcxMcuDbg0] = lo(c.fence_address);
  out[m::kSdmaxRlcxMcuDbg1] = hi(c.fence_address);
  return MqdStatus::kOk;
}

}  // namespace hardware::amd_navi4x
