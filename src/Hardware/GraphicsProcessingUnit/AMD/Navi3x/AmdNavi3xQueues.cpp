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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xQueues.hpp"

namespace hardware::amd_navi3x {
namespace {

using amd_core::KiqEngine;
using amd_core::KiqStatus;
using amd_core::MesQueueType;
using amd_core::MesStatus;

constexpr uint32_t kMesSchedulerMe = 2;   // ME of the MES scheduler queue in MAP_QUEUES (10.4)
constexpr uint32_t kDoorbellSlotLimit = 1u << 26;   // DOORBELL_OFFSET field of MAP_QUEUES / UNMAP_QUEUES

bool page_aligned(uint64_t address) { return address != 0 && (address & (kMesPageBytes - 1)) == 0; }

void fill_bases(uint32_t (&out)[8], ArrayView<const uint32_t> bases) {
  const uint32_t n = bases.size() < kMesSegmentBases ? static_cast<uint32_t>(bases.size()) : kMesSegmentBases;
  for (uint32_t i = 0; i < n; ++i) out[i] = bases[i];
}

QueueStatus from_mes(MesStatus status) {
  if (status == MesStatus::kOk) return QueueStatus::kOk;
  if (status == MesStatus::kUnsupported) [[unlikely]] return QueueStatus::kUnsupported;
  if (status == MesStatus::kBadRequest) [[unlikely]] return QueueStatus::kBadConfig;
  return QueueStatus::kMesFailed;
}

QueueStatus from_kiq(KiqStatus status) {
  if (status == KiqStatus::kOk) return QueueStatus::kOk;
  if (status == KiqStatus::kBadRequest) [[unlikely]] return QueueStatus::kBadConfig;
  return QueueStatus::kKiqFailed;
}

bool valid_slot(const KernelQueueSlot& s) {
  const bool gfx = s.type == MesQueueType::kGfx, compute = s.type == MesQueueType::kCompute;
  const bool me_ok = (gfx & (s.me == kGfxMe)) | (compute & (s.me == kComputeMe));
  return me_ok && s.pipe < 4 && s.queue < 8 && doorbell::slot(s.doorbell_index) < kDoorbellSlotLimit;
}

KiqEngine engine_of(const KernelQueueSlot& s) { return s.type == MesQueueType::kGfx ? KiqEngine::kGfx : KiqEngine::kCompute; }

}  // namespace

const char* queue_status_name(QueueStatus status) {
  switch (status) {
    case QueueStatus::kOk: return "ok";
    case QueueStatus::kBadConfig: return "bad configuration";
    case QueueStatus::kUnsupported: return "not supported by the MES firmware";
    case QueueStatus::kMesFailed: return "MES command failed";
    case QueueStatus::kKiqFailed: return "KIQ request failed";
  }
  return "unknown";
}

Optional<KernelQueueTopology> kernel_queue_topology(const ChipInfo& chip, const QueueTopologyOptions& options) {
  const uint32_t compute_capacity = uint32_t{chip.compute_pipes} * chip.compute_queues_per_pipe;
  if (options.compute_rings > kMaxKernelComputeRings || options.compute_rings > compute_capacity || chip.compute_pipes == 0 ||
      chip.gfx_pipes == 0) [[unlikely]] {
    return {};
  }
  KernelQueueTopology t;
  const bool single = options.rs64 | options.tmz | options.kernel_queues_disabled;
  t.gfx_pipes = (chip.gfx_pipes >= 2 && !single) ? 2u : 1u;
  t.gfx_rings = t.gfx_pipes;
  for (uint32_t i = 0; i < t.gfx_rings; ++i) {
    KernelQueueSlot& s = t.gfx[i];
    s.type = MesQueueType::kGfx;
    s.me = kGfxMe;
    s.pipe = static_cast<uint8_t>(i);
    s.queue = 0;
    s.doorbell_index = doorbell::kGfxRing0 + i;
    s.high_priority = t.gfx_rings == 2 && i == 1;
  }
  t.compute_rings = options.compute_rings;
  for (uint32_t i = 0; i < t.compute_rings; ++i) {
    KernelQueueSlot& s = t.compute[i];
    s.type = MesQueueType::kCompute;
    s.me = kComputeMe;
    s.pipe = static_cast<uint8_t>(i % chip.compute_pipes);
    s.queue = static_cast<uint8_t>(i / chip.compute_pipes);
    s.doorbell_index = doorbell::kComputeRing0 + i;
    s.high_priority = t.compute_rings > 1 && i == 0;
  }
  return t;
}

uint64_t kiq_compute_queue_mask(const ChipInfo& chip, const KernelQueueTopology& topology) {
  uint64_t mask = 0;
  for (uint32_t i = 0; i < topology.compute_rings; ++i) {
    const KernelQueueSlot& s = topology.compute[i];
    const uint32_t bit = uint32_t{s.pipe} * chip.compute_queues_per_pipe + s.queue;
    mask |= bit < 64 ? uint64_t{1} << bit : 0;
  }
  return mask;
}

QueueStatus mes_hw_resources(const ChipInfo& chip, const KernelQueueTopology& topology, const MesResourceInputs& in,
                             amd_core::MesHwResources* out) {
  if (out == nullptr || in.sdma_instances < 1 || in.sdma_instances > 2 || !page_aligned(in.scheduler_context_gpu) ||
      !page_aligned(in.query_status_fence_gpu) || (in.event_log && in.event_log_gpu == 0) || in.kernel_vmids_gfxhub > 0xFFFF ||
      in.kernel_vmids_mmhub > 0xFFFF || in.gc_bases.size() == 0 || in.mes_doorbell_first_slot > 0xFFFFFFFFu - 8 ||
      topology.gfx_pipes == 0 || topology.gfx_pipes > 2) [[unlikely]] {
    return QueueStatus::kBadConfig;
  }
  amd_core::MesHwResources r;
  // VMID 0 is never the MES's: it is the kernel's GART space on both hubs.
  r.vmid_mask_gfxhub = 0xFFFEu & ~in.kernel_vmids_gfxhub;
  r.vmid_mask_mmhub = 0xFFFEu & ~in.kernel_vmids_mmhub;
  r.gds_size = kMesGdsSize;
  r.paging_vmid = 0;
  const Optional<uint32_t> compute = amd_core::mes_hqd_mask(chip.compute_queues_per_pipe, topology.compute_rings, chip.compute_pipes);
  const Optional<uint32_t> gfx = amd_core::mes_hqd_mask(chip.gfx_queues_per_pipe, topology.gfx_rings, topology.gfx_pipes);
  if (!compute || !gfx || chip.compute_pipes > 8) [[unlikely]] return QueueStatus::kBadConfig;
  for (uint32_t p = 0; p < chip.compute_pipes; ++p) r.compute_hqd_mask[p] = compute.value();
  for (uint32_t p = 0; p < topology.gfx_pipes; ++p) r.gfx_hqd_mask[p] = gfx.value();
  for (uint32_t i = 0; i < in.sdma_instances; ++i) r.sdma_hqd_mask[i] = amd_core::kMesSdmaHqdMask;
  for (uint32_t level = 0; level < 5; ++level) r.aggregated_doorbells[level] = amd_core::mes_aggregated_doorbell(in.mes_doorbell_first_slot, level);
  r.scheduler_context_address = in.scheduler_context_gpu;
  r.query_status_fence_address = in.query_status_fence_gpu;
  fill_bases(r.gc_base, in.gc_bases);
  fill_bases(r.mmhub_base, in.mmhub_bases);
  fill_bases(r.osssys_base, in.osssys_bases);
  r.disable_reset = true;
  r.disable_mes_log = !in.event_log;
  r.use_different_vmid_compute = true;
  r.enable_reg_active_poll = true;
  r.enable_level_process_quantum_check = true;
  r.oversubscription_timer = amd_core::mes_oversubscription_timer(amd_core::MesGeneration::kMes11, in.sriov,
                                                                  amd_core::decode_mes_version(in.scheduler_version_word).scheduler);
  r.use_rs64mem_for_proc_gang_ctx = in.firmware_contexts;
  r.event_logging = in.event_log;
  r.event_log_address = in.event_log ? in.event_log_gpu : 0;
  r.limit_single_process = in.limit_single_process;
  r.unmapped_doorbell_handling = 0;
  *out = r;
  return QueueStatus::kOk;
}

QueueStatus start_mes_scheduler(amd_core::AmdCoreMes& mes, const amd_core::MesHwResources& resources, const MesSchedulerStart& start,
                                MesSchedulerState* state) {
  if (state == nullptr || mes.generation() != amd_core::MesGeneration::kMes11) [[unlikely]] return QueueStatus::kBadConfig;
  *state = MesSchedulerState{};
  const bool send_1 = mes.features().set_hw_resources_1;
  if (send_1 && !page_aligned(start.resource_page_gpu)) [[unlikely]] return QueueStatus::kBadConfig;
  MesStatus s = mes.set_hw_resources(resources);
  if (s != MesStatus::kOk) [[unlikely]] {
    state->mes_status = s;
    return from_mes(s);
  }
  if (send_1) {
    amd_core::MesHwResources1 r1;
    r1.resource_page = start.resource_page_gpu;
    r1.sriov_mes_info = start.sriov_mes_info;
    s = mes.set_hw_resources_1(r1);
    if (s != MesStatus::kOk) [[unlikely]] {
      state->mes_status = s;
      return from_mes(s);
    }
    state->hw_resources_1_sent = true;
  }
  s = mes.query_status();
  if (s != MesStatus::kOk) [[unlikely]] {
    state->mes_status = s;
    return from_mes(s);
  }
  if (resources.use_rs64mem_for_proc_gang_ctx) {
    uint32_t processes = 0, gangs = 0;
    s = mes.query_context_array_sizes(&processes, &gangs);
    if (s != MesStatus::kOk) [[unlikely]] {
      state->mes_status = s;
      return from_mes(s);
    }
    // ADD_QUEUE's array indices are 0 to 127 and 0 to 511 (10.2): larger arrays cannot be addressed.
    if (processes == 0 || gangs == 0 || processes > amd_core::kMesMaxProcessIndices || gangs > amd_core::kMesMaxGangIndices) [[unlikely]] {
      state->mes_status = MesStatus::kFailed;
      return QueueStatus::kMesFailed;
    }
    state->process_contexts = processes;
    state->gang_contexts = gangs;
    state->context_sizes_known = true;
  }
  return QueueStatus::kOk;
}

MapPath kernel_queue_map_path(bool mes_running, const amd_core::MesFeatures& features) {
  return mes_running && features.map_legacy_queues ? MapPath::kMes : MapPath::kKiq;
}

QueueStatus map_kernel_queues_mes(amd_core::AmdCoreMes& mes, ArrayView<const KernelQueueBinding> queues) {
  if (!mes.features().map_legacy_queues) [[unlikely]] return QueueStatus::kUnsupported;
  for (const KernelQueueBinding& q : queues) {
    if (!valid_slot(q.slot) || (q.mqd_gpu & 3) != 0 || (q.wptr_gpu & 3) != 0) [[unlikely]] return QueueStatus::kBadConfig;
  }
  for (const KernelQueueBinding& q : queues) {
    amd_core::MesLegacyQueue lq;
    lq.pipe = q.slot.pipe;
    lq.queue = q.slot.queue;
    lq.doorbell_offset = doorbell::slot(q.slot.doorbell_index);
    lq.mqd_address = q.mqd_gpu;
    lq.wptr_address = q.wptr_gpu;
    lq.type = q.slot.type;
    const QueueStatus s = from_mes(mes.map_legacy_queue(lq));
    if (s != QueueStatus::kOk) [[unlikely]] return s;
  }
  return QueueStatus::kOk;
}

QueueStatus map_kernel_queues_kiq(amd_core::AmdCoreKiq& kiq, const ChipInfo& chip, ArrayView<const KernelQueueBinding> queues,
                                  uint64_t cleaner_shader_gpu) {
  uint64_t mask = 0;
  for (const KernelQueueBinding& q : queues) {
    const uint32_t wptr_align = q.slot.type == MesQueueType::kCompute ? 7u : 3u;
    if (!valid_slot(q.slot) || (q.mqd_gpu & 3) != 0 || (q.wptr_gpu & wptr_align) != 0) [[unlikely]] return QueueStatus::kBadConfig;
    if (q.slot.type == MesQueueType::kCompute) {
      const uint32_t bit = uint32_t{q.slot.pipe} * chip.compute_queues_per_pipe + q.slot.queue;
      if (bit >= 64 || q.slot.queue >= chip.compute_queues_per_pipe) [[unlikely]] return QueueStatus::kBadConfig;
      mask |= uint64_t{1} << bit;
    }
  }
  if ((cleaner_shader_gpu & 0xFF) != 0) [[unlikely]] return QueueStatus::kBadConfig;
  QueueStatus s = from_kiq(kiq.set_resources(mask, cleaner_shader_gpu));
  if (s != QueueStatus::kOk) [[unlikely]] return s;
  for (const KernelQueueBinding& q : queues) {
    s = map_kernel_queue_kiq(kiq, q);
    if (s != QueueStatus::kOk) [[unlikely]] return s;
  }
  return QueueStatus::kOk;
}

QueueStatus map_kernel_queue_kiq(amd_core::AmdCoreKiq& kiq, const KernelQueueBinding& q) {
  const uint32_t wptr_align = q.slot.type == MesQueueType::kCompute ? 7u : 3u;
  if (!valid_slot(q.slot) || (q.mqd_gpu & 3) != 0 || (q.wptr_gpu & wptr_align) != 0) [[unlikely]] return QueueStatus::kBadConfig;
  amd_core::MapQueue m;
  m.queue = q.slot.queue;
  m.pipe = q.slot.pipe;
  m.me = q.slot.me;
  m.engine = engine_of(q.slot);
  m.vmid = 0;
  m.queue_type = 0;
  m.doorbell_slot = doorbell::slot(q.slot.doorbell_index);
  m.mqd_address = q.mqd_gpu;
  m.wptr_address = q.wptr_gpu;
  return from_kiq(kiq.map_queue(m));
}

QueueStatus map_mes_scheduler_queue_kiq(amd_core::AmdCoreKiq& kiq, uint64_t mqd_gpu, uint64_t wptr_gpu) {
  if ((mqd_gpu & 3) != 0 || (wptr_gpu & 7) != 0) [[unlikely]] return QueueStatus::kBadConfig;
  amd_core::MapQueue m;
  m.queue = 0;
  m.pipe = 0;
  m.me = kMesSchedulerMe;
  m.engine = KiqEngine::kMes;
  m.doorbell_slot = doorbell::slot(doorbell::kMesScheduler);
  m.mqd_address = mqd_gpu;
  m.wptr_address = wptr_gpu;
  return from_kiq(kiq.map_queue(m));
}

QueueStatus unmap_mes_scheduler_queue_kiq(amd_core::AmdCoreKiq& kiq) {
  amd_core::UnmapQueue u;
  u.action = amd_core::UnmapAction::kPreempt;
  u.engine = KiqEngine::kMes;
  u.doorbell_slot = doorbell::slot(doorbell::kMesScheduler);
  return from_kiq(kiq.unmap_queue(u));
}

QueueStatus unmap_kernel_queue(MapPath path, amd_core::AmdCoreMes* mes, amd_core::AmdCoreKiq* kiq, const KernelQueueSlot& slot, bool after_reset) {
  if (!valid_slot(slot)) [[unlikely]] return QueueStatus::kBadConfig;
  const uint32_t db = doorbell::slot(slot.doorbell_index);
  if (path == MapPath::kMes) {
    if (mes == nullptr) [[unlikely]] return QueueStatus::kBadConfig;
    return from_mes(mes->unmap_legacy_queue(slot.pipe, slot.queue, db, slot.type, after_reset));
  }
  if (kiq == nullptr) [[unlikely]] return QueueStatus::kBadConfig;
  amd_core::UnmapQueue u;
  u.action = after_reset ? amd_core::UnmapAction::kReset : amd_core::UnmapAction::kPreempt;
  u.engine = engine_of(slot);
  u.doorbell_slot = db;
  return from_kiq(kiq->unmap_queue(u));
}

QueueStatus preempt_kernel_gfx_queue(MapPath path, amd_core::AmdCoreMes* mes, amd_core::AmdCoreKiq* kiq, const KernelQueueSlot& slot,
                                     uint64_t fence_gpu, uint32_t fence_value) {
  if (!valid_slot(slot) || slot.type != MesQueueType::kGfx || fence_gpu == 0 || (fence_gpu & 3) != 0) [[unlikely]] return QueueStatus::kBadConfig;
  const uint32_t db = doorbell::slot(slot.doorbell_index);
  if (path == MapPath::kMes) {
    if (mes == nullptr) [[unlikely]] return QueueStatus::kBadConfig;
    return from_mes(mes->preempt_legacy_gfx_queue(slot.pipe, slot.queue, db, fence_gpu, fence_value));
  }
  if (kiq == nullptr) [[unlikely]] return QueueStatus::kBadConfig;
  amd_core::UnmapQueue u;
  u.action = amd_core::UnmapAction::kPreemptNoUnmap;
  u.engine = KiqEngine::kGfx;
  u.doorbell_slot = db;
  u.fence_address = fence_gpu;
  u.fence_value = fence_value;
  return from_kiq(kiq->unmap_queue(u));
}

}  // namespace hardware::amd_navi3x
