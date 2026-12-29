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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xReset.hpp"

namespace hardware::amd_navi4x {
namespace {

// Repeats `step` every 1 us until it returns true or `timeout_us` passed (at least one try).
template <class Step>
bool retry(AmdNavi4xMmio& mmio, uint64_t timeout_us, Step&& step) {
  const uint64_t start = mmio.time().now_us();
  for (;;) {
    if (step()) return true;
    if (mmio.time().now_us() - start >= timeout_us) [[unlikely]] return false;
    mmio.delay_us(kPollIntervalUs);
  }
}

constexpr reg::Field kPfpPipeReset[kGfxResetPipes] = {reg::kCpMeCntl_PfpPipe0Reset, reg::kCpMeCntl_PfpPipe1Reset};
constexpr reg::Field kMePipeReset[kGfxResetPipes] = {reg::kCpMeCntl_MePipe0Reset, reg::kCpMeCntl_MePipe1Reset};
constexpr reg::Field kMecPipeReset[kComputeResetPipes] = {reg::kCpMecRs64Cntl_MecPipe0Reset, reg::kCpMecRs64Cntl_MecPipe1Reset,
                                                          reg::kCpMecRs64Cntl_MecPipe2Reset, reg::kCpMecRs64Cntl_MecPipe3Reset};

QueueResetStatus from(CpStatus status) {
  return status == CpStatus::kOk ? QueueResetStatus::kOk : QueueResetStatus::kRemapFailed;
}

// Restore, map and test one ring after its hardware queue was reset.
QueueResetStatus restore_and_map(AmdNavi4xMes& mes, const KernelRingSlot& slot) {
  if (slot.ring->restore_after_reset() != CpStatus::kOk) [[unlikely]] return QueueResetStatus::kRemapFailed;
  if (mes.map_kernel_ring(*slot.ring, slot.pipe, slot.queue) != CpStatus::kOk) [[unlikely]] return QueueResetStatus::kRemapFailed;
  return from(slot.ring->ring_test());
}

bool valid_slot(const KernelRingSlot& slot, CpRingKind kind) {
  if (slot.ring == nullptr || slot.ring->kind() != kind || !slot.ring->descriptor_saved()) return false;
  return kind == CpRingKind::kGfx ? (slot.pipe < kGfxResetPipes && slot.queue < kGfxResetQueues)
                                  : (slot.pipe < kComputeResetPipes && slot.queue < kComputeResetQueues);
}

}  // namespace

// --- register forms ----------------------------------------------------------------------------------------------------------------------

QueueResetStatus reset_compute_queue(AmdNavi4xMmio& mmio, GrbmBanks& banks, RlcSafeMode& safe_mode, uint32_t pipe, uint32_t queue,
                                     uint64_t timeout_us) {
  if (pipe >= kComputeResetPipes || queue >= kComputeResetQueues) [[unlikely]] return QueueResetStatus::kBadQueue;
  RlcSafeModeScope safe(safe_mode);
  if (!safe.entered()) [[unlikely]] return QueueResetStatus::kSafeMode;
  GrbmBanks::Selection selection(banks, kMeMec, pipe, queue, 0);
  mmio.write(reg::kCpHqdDequeueRequest, kComputeDequeueReset);
  mmio.write(reg::kSpiComputeQueueReset, reg::kSpiComputeQueueReset_Reset.place(1));
  if (!mmio.poll(reg::kCpHqdActive, reg::kCpHqdActive_Active.mask(), 0, timeout_us)) [[unlikely]] return QueueResetStatus::kTimeout;
  return QueueResetStatus::kOk;
}

QueueResetStatus reset_gfx_queue(AmdNavi4xMmio& mmio, GrbmBanks& banks, GfxIndex& index, RlcSafeMode& safe_mode,
                                 const GfxQueueResetConfig& config, uint64_t timeout_us) {
  if (config.pipe >= kGfxResetPipes || config.queue >= kGfxResetQueues || (!config.user_queue && config.vmid >= kVmids)) [[unlikely]] {
    return QueueResetStatus::kBadQueue;
  }
  RlcSafeModeScope safe(safe_mode);
  if (!safe.entered()) [[unlikely]] return QueueResetStatus::kSafeMode;
  const uint32_t request = gfx_index_mutex_value(true);
  const bool taken = retry(mmio, timeout_us, [&] {
    mmio.write(reg::kCpGfxIndexMutex, request);
    return mmio.read(reg::kCpGfxIndexMutex) == request;
  });
  if (!taken) [[unlikely]] return QueueResetStatus::kMutex;

  GrbmBanks::Selection selection(banks, kMeGfx, config.pipe, config.queue, 0);
  const uint32_t vmid = config.user_queue ? reg::kCpGfxHqdVmid_Vmid.take(mmio.read(reg::kCpGfxHqdVmid)) : config.vmid;
  {
    GfxIndex::Selection broadcast(index, GfxIndex::kBroadcast, 0, 0);   // SE_BROADCAST_WRITES only
    mmio.write(reg::kCpVmidReset, cp_vmid_reset_value(vmid, config.pipe, config.queue));
  }
  const uint32_t release = gfx_index_mutex_value(false);
  const bool released = retry(mmio, timeout_us, [&] {
    mmio.write(reg::kCpGfxIndexMutex, release);
    return mmio.read(reg::kCpGfxIndexMutex) != request;
  });
  if (!released) [[unlikely]] return QueueResetStatus::kMutex;
  if (!mmio.poll(reg::kCpGfxHqdActive, reg::kCpGfxHqdActive_Active.mask(), 0, timeout_us)) [[unlikely]] {
    return QueueResetStatus::kTimeout;
  }
  return QueueResetStatus::kOk;
}

QueueResetStatus reset_gfx_pipe(AmdNavi4xMmio& mmio, GrbmBanks& banks, RlcSafeMode& safe_mode, uint32_t pipe, uint32_t queue,
                                uint64_t timeout_us) {
  if (pipe >= kGfxResetPipes || queue >= kGfxResetQueues) [[unlikely]] return QueueResetStatus::kBadQueue;
  RlcSafeModeScope safe(safe_mode);
  if (!safe.entered()) [[unlikely]] return QueueResetStatus::kSafeMode;
  GrbmBanks::Selection selection(banks, kMeGfx, pipe, queue, 0);
  const uint32_t bits = kPfpPipeReset[pipe].mask() | kMePipeReset[pipe].mask();
  (void)mmio.update(reg::kCpMeCntl, bits, bits);
  (void)mmio.update(reg::kCpMeCntl, bits, 0);
  const uint32_t pending = 1u << (16 + pipe * 8 + queue);
  if (!mmio.poll(reg::kCpVmidReset, pending, 0, timeout_us)) [[unlikely]] return QueueResetStatus::kTimeout;
  if (!mmio.poll(reg::kCpGfxHqdActive, reg::kCpGfxHqdActive_Active.mask(), 0, timeout_us)) [[unlikely]] {
    return QueueResetStatus::kTimeout;
  }
  return QueueResetStatus::kOk;
}

QueueResetStatus reset_compute_pipe(AmdNavi4xMmio& mmio, GrbmBanks& banks, RlcSafeMode& safe_mode, uint32_t pipe, uint64_t start,
                                    uint32_t queues) {
  if (pipe >= kComputeResetPipes || queues == 0 || queues > kComputeResetQueues) [[unlikely]] return QueueResetStatus::kBadQueue;
  RlcSafeModeScope safe(safe_mode);
  if (!safe.entered()) [[unlikely]] return QueueResetStatus::kSafeMode;
  const uint32_t bit = kMecPipeReset[pipe].mask();
  (void)mmio.update(reg::kCpMecRs64Cntl, bit, bit);
  GrbmBanks::Selection selection(banks, kMeMec, pipe, 0, 0);
  for (uint32_t q = 0; q < queues; ++q) {
    selection.reselect(kMeMec, pipe, q, 0);
    mmio.write(reg::kCpHqdActive, 0);
    mmio.write(reg::kCpHqdDequeueRequest, 0);
  }
  (void)mmio.update(reg::kCpMecRs64Cntl, bit, 0);
  selection.reselect(kMeMec, pipe, 0, 0);
  const uint64_t pointer = uint64_t{reg::kCpMecRs64InstrPntr_InstrPntr.take(mmio.read(reg::kCpMecRs64InstrPntr))} << 2;
  if (pointer != start) [[unlikely]] return QueueResetStatus::kNotRestarted;
  return QueueResetStatus::kOk;
}

// --- recovery ------------------------------------------------------------------------------------------------------------------------------

QueueResetStatus recover_kernel_ring(ResetContext& context, AmdNavi4xMes& mes, const KernelRingSlot& slot, const ResetMethod& method) {
  if (slot.ring == nullptr) [[unlikely]] return QueueResetStatus::kBadQueue;
  const CpRingKind kind = slot.ring->kind();
  if (kind != CpRingKind::kGfx && kind != CpRingKind::kCompute) [[unlikely]] return QueueResetStatus::kUnsupported;
  if (!valid_slot(slot, kind)) [[unlikely]] return QueueResetStatus::kBadQueue;
  if (!method.kernel_queue_reset && !method.mes_queue_reset) [[unlikely]] return QueueResetStatus::kUnsupported;

  QueueResetStatus status = QueueResetStatus::kUnsupported;
  if (method.mes_queue_reset) {
    const CpStatus reset = mes.reset_kernel_ring(*slot.ring, slot.pipe, slot.queue);
    status = reset == CpStatus::kOk            ? QueueResetStatus::kOk
             : reset == CpStatus::kUnsupported ? QueueResetStatus::kUnsupported
                                               : QueueResetStatus::kTimeout;
  }
  // The register form when MES cannot do it (no MES reset, or the scheduler firmware refused it as too old).
  if (status == QueueResetStatus::kUnsupported && method.kernel_queue_reset) {
    if (kind == CpRingKind::kCompute) {
      status = reset_compute_queue(context.mmio, context.banks, context.safe_mode, slot.pipe, slot.queue, context.timeout_us);
    } else {
      GfxQueueResetConfig config;
      config.pipe = slot.pipe;
      config.queue = slot.queue;
      config.vmid = 0;   // the kernel ring's jobs run in VMID 0
      status = reset_gfx_queue(context.mmio, context.banks, context.index, context.safe_mode, config, context.timeout_us);
    }
  }
  if (status != QueueResetStatus::kOk) [[unlikely]] return status;
  return restore_and_map(mes, slot);
}

QueueResetStatus recover_gfx_pipe(ResetContext& context, AmdNavi4xMes& mes, const KernelRingSlot& hung,
                                  ArrayView<const KernelRingSlot> rings) {
  if (!valid_slot(hung, CpRingKind::kGfx)) [[unlikely]] return QueueResetStatus::kBadQueue;
  for (const KernelRingSlot& slot : rings) {
    if (!valid_slot(slot, CpRingKind::kGfx) || slot.pipe != hung.pipe) [[unlikely]] return QueueResetStatus::kBadQueue;
  }
  // The other kernel queues of the pipe are unmapped first (the hung one may be unable to answer: its unmap result is not needed).
  for (const KernelRingSlot& slot : rings) {
    if (slot.ring != hung.ring) (void)mes.unmap_kernel_ring(*slot.ring, slot.pipe, slot.queue);
  }
  const QueueResetStatus status = reset_gfx_pipe(context.mmio, context.banks, context.safe_mode, hung.pipe, hung.queue, context.timeout_us);
  if (status != QueueResetStatus::kOk) [[unlikely]] return status;
  QueueResetStatus result = restore_and_map(mes, hung);
  for (const KernelRingSlot& slot : rings) {
    if (slot.ring == hung.ring) continue;
    const QueueResetStatus mapped = restore_and_map(mes, slot);
    if (mapped != QueueResetStatus::kOk && result == QueueResetStatus::kOk) [[unlikely]] result = mapped;
  }
  return result;
}

QueueResetStatus recover_compute_pipe(ResetContext& context, AmdNavi4xMes& mes, uint32_t pipe, uint64_t start,
                                      ArrayView<const KernelRingSlot> rings) {
  if (pipe >= kComputeResetPipes) [[unlikely]] return QueueResetStatus::kBadQueue;
  for (const KernelRingSlot& slot : rings) {
    if (!valid_slot(slot, CpRingKind::kCompute) || slot.pipe != pipe) [[unlikely]] return QueueResetStatus::kBadQueue;
  }
  for (const KernelRingSlot& slot : rings) (void)mes.unmap_kernel_ring(*slot.ring, slot.pipe, slot.queue);
  const QueueResetStatus status = reset_compute_pipe(context.mmio, context.banks, context.safe_mode, pipe, start);
  if (status != QueueResetStatus::kOk) [[unlikely]] return status;
  QueueResetStatus result = QueueResetStatus::kOk;
  for (const KernelRingSlot& slot : rings) {
    const QueueResetStatus mapped = restore_and_map(mes, slot);
    if (mapped != QueueResetStatus::kOk && result == QueueResetStatus::kOk) [[unlikely]] result = mapped;
  }
  return result;
}

}  // namespace hardware::amd_navi4x
