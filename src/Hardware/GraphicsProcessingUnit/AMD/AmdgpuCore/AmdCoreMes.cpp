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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMes.hpp"

namespace hardware::amd_core {

namespace {

constexpr uint64_t kTimeoutUs = 2'100'000;             // 2.1 s
constexpr uint64_t kVfTimeoutUs = 15ull * 600 * 1000;  // 15 VFs of about 600 ms
constexpr uint64_t kEmulationFactor = 100;
constexpr uint32_t kFrameWords = AmdCoreMesFrame::kWords;
constexpr uint32_t kCommandWords = 2 * kFrameWords;    // the command and the fence frame

constexpr bool fits(uint64_t value, uint32_t bits) { return bits >= 64 || (value >> bits) == 0; }

}  // namespace

// --- generations and gates ----------------------------------------------------------------------------------------------------------------

Optional<MesGeneration> mes_generation(IpVersion gc) {
  if (gc.major == 11) return MesGeneration::kMes11;
  if (gc.major == 12 && gc.minor == 0) return MesGeneration::kMes12;
  if (gc.major == 12 && gc.minor == 1) return MesGeneration::kMes12_1;
  return {};
}

const mes::MesLayout& mes_layout(MesGeneration generation) {
  return generation == MesGeneration::kMes11 ? mes::kMesLayoutV11 : mes::kMesLayoutV12;
}

MesFeatures mes_features(MesGeneration generation, uint32_t scheduler_version_word) {
  const MesVersion version = decode_mes_version(scheduler_version_word);
  const uint32_t fw = version.scheduler;
  MesFeatures f;
  f.debugger_trap_flag = version.api >= 14;
  switch (generation) {
    case MesGeneration::kMes11:
      f.map_legacy_queues = fw >= 0x47;
      f.set_hw_resources_1 = fw >= 0x52;
      f.remove_queue_after_reset = fw >= 0x60;
      f.suspend_resume_all = fw >= 0x63;
      f.change_config = fw >= 0x63;
      f.notify_work_on_unmapped = fw >= 0x70;
      f.queue_reset = fw >= 0x8C;
      f.wptr_mc_address = version.api >= 2;
      f.invalidate_tlbs = false;
      break;
    case MesGeneration::kMes12:
    case MesGeneration::kMes12_1: {
      const bool gc121 = generation == MesGeneration::kMes12_1;
      f.map_legacy_queues = true;
      f.set_hw_resources_1 = gc121 || fw >= 0x4B;
      f.remove_queue_after_reset = fw >= 0x5A;
      f.suspend_resume_all = true;
      f.change_config = true;
      f.notify_work_on_unmapped = true;
      f.queue_reset = fw >= (gc121 ? 0x7Bu : 0x8Du);
      f.suspend_sdma_with_all = gc121 && fw >= 0x71;
      f.wptr_mc_address = true;
      f.invalidate_tlbs = true;
      break;
    }
  }
  return f;
}

uint64_t mes_command_timeout_us(bool sriov, bool emulation) {
  const uint64_t base = sriov ? kVfTimeoutUs : kTimeoutUs;
  return emulation ? base * kEmulationFactor : base;
}

MesPipe mes_pipe_for(MesCommand command, bool unified) {
  if (!unified) return MesPipe::kScheduler;
  const bool kiq = command == MesCommand::kMisc || command == MesCommand::kInvalidateTlbs || command == MesCommand::kMapMesQueue;
  return kiq ? MesPipe::kKiq : MesPipe::kScheduler;
}

Optional<uint32_t> mes_hqd_mask(uint32_t queues_per_pipe, uint32_t kernel_rings, uint32_t pipes) {
  if (pipes == 0 || queues_per_pipe == 0 || queues_per_pipe > 32) [[unlikely]] return {};
  const uint32_t kept = kernel_rings / pipes + (kernel_rings % pipes != 0);
  const uint64_t all = (uint64_t{1} << queues_per_pipe) - 1;
  const uint64_t kernel = kept >= 64 ? ~uint64_t{0} : (uint64_t{1} << kept) - 1;
  return static_cast<uint32_t>(all & ~kernel);
}

uint32_t mes_oversubscription_timer(MesGeneration generation, bool sriov, uint32_t scheduler_version) {
  if (generation == MesGeneration::kMes11) return sriov ? 50 : 0;
  return scheduler_version >= 0x8B ? 50 : 0;
}

bool mes_sends_hw_resources_1(MesGeneration generation, MesPipe pipe, uint32_t scheduler_version, bool unified) {
  switch (generation) {
    case MesGeneration::kMes11:
      return pipe == MesPipe::kScheduler && scheduler_version >= 0x52;
    case MesGeneration::kMes12:
      return pipe == MesPipe::kScheduler ? scheduler_version >= 0x4B : unified;
    case MesGeneration::kMes12_1:
      return true;
  }
  return false;
}

bool mes_cooperative_mode(MesGeneration generation, uint32_t num_xcc, XccPartition mode) {
  const bool partitioned = mode == XccPartition::kSpx || mode == XccPartition::kDpx || mode == XccPartition::kQpx;
  return generation == MesGeneration::kMes12_1 && num_xcc > 1 && partitioned;
}

Optional<uint32_t> mes_master_xcc(XccPartition mode, uint32_t xcc, uint32_t num_xcc) {
  if (xcc >= num_xcc) [[unlikely]] return {};
  uint32_t partitions = 0;
  switch (mode) {
    case XccPartition::kSpx: return 0u;
    case XccPartition::kDpx: partitions = 2; break;
    case XccPartition::kQpx: partitions = 4; break;
    case XccPartition::kTpx:
    case XccPartition::kCpx: return {};
  }
  if (num_xcc % partitions != 0) [[unlikely]] return {};
  const uint32_t per_partition = num_xcc / partitions;
  return (xcc / per_partition) * (num_xcc / partitions);
}

Optional<uint32_t> mes_mqd_buffer_bytes(uint32_t mqd_size) {
  constexpr uint32_t kPage = 4096;
  if (mqd_size > 0xFFFFFFFFu - 32 - (kPage - 1)) [[unlikely]] return {};
  return (mqd_size + 32 + kPage - 1) & ~(kPage - 1);
}

uint32_t mes_priority_of_user_queue(const mes::MesLayout& layout, uint32_t flags) {
  const uint32_t levels[4] = {layout.priority_normal, layout.priority_low, layout.priority_medium, layout.priority_high};
  return levels[flags & 3];
}

MesError decode_mes_error(uint32_t high_word) {
  namespace v12 = mes::v12;
  MesError e;
  e.reported = (high_word >> v12::kMesApiStatusErrorShift12) != 0;
  e.detail = static_cast<uint8_t>(high_word);
  e.opcode = static_cast<uint8_t>(high_word >> v12::kMesSchErrorCodeHeaderShift12);
  e.misc_opcode = static_cast<uint8_t>(high_word >> v12::kMesSchErrorCodeMiscOpShift12);
  e.category = static_cast<uint8_t>((high_word >> v12::kMesErrorCategoryShift12) & 0x7F);
  return e;
}

// --- frames --------------------------------------------------------------------------------------------------------------------------------

void AmdCoreMesFrame::begin(uint32_t opcode) {
  for (uint32_t& w : words_) w = 0;
  ok_ = opcode <= 0xFF && layout_.frame_dwords == kWords;
  words_[0] = mes_header(layout_.api_type_scheduler, opcode);
}

void AmdCoreMesFrame::put(const mes::MesField& field, uint64_t value, uint32_t index) {
  if (!field.present() || index >= field.count) [[unlikely]] {
    ok_ = false;
    return;
  }
  const uint32_t member_bits = 8u * field.size;
  const uint32_t bits = field.width != 0 ? field.width : member_bits;
  const uint32_t byte = field.offset + index * field.size;
  if (!fits(value, bits) || field.lo + bits > member_bits || byte + field.size > 4 * kWords) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (field.size == 8) {   // only 4-byte aligned in API v11 (pack(4)): two dwords, low first
    if ((byte & 3) != 0) [[unlikely]] {
      ok_ = false;
      return;
    }
    words_[byte / 4] = static_cast<uint32_t>(value);
    words_[byte / 4 + 1] = static_cast<uint32_t>(value >> 32);
    return;
  }
  // 1, 2 or 4 bytes inside one dword: place the field's bits at the member's position in its dword.
  const uint32_t shift = 8 * (byte & 3) + field.lo;
  const uint32_t mask = static_cast<uint32_t>(((uint64_t{1} << bits) - 1) << shift);
  if ((byte & 3) + field.size > 4) [[unlikely]] {
    ok_ = false;
    return;
  }
  uint32_t& word = words_[byte / 4];
  word = (word & ~mask) | (static_cast<uint32_t>(value << shift) & mask);
}

void AmdCoreMesFrame::put_optional(const mes::MesField& field, uint64_t value) {
  if (field.present()) {
    put(field, value);
  } else if (value != 0) [[unlikely]] {
    ok_ = false;
  }
}

uint64_t AmdCoreMesFrame::get(const mes::MesField& field, uint32_t index) const {
  if (!field.present() || index >= field.count) return 0;
  const uint32_t byte = field.offset + index * field.size;
  if (byte + field.size > 4 * kWords) return 0;
  if (field.size == 8) {
    if ((byte & 3) != 0) return 0;
    return uint64_t{words_[byte / 4]} | uint64_t{words_[byte / 4 + 1]} << 32;
  }
  const uint32_t bits = field.width != 0 ? field.width : 8u * field.size;
  const uint32_t shift = 8 * (byte & 3) + field.lo;
  return (words_[byte / 4] >> shift) & static_cast<uint32_t>((uint64_t{1} << bits) - 1);
}

// --- submission ----------------------------------------------------------------------------------------------------------------------------

AmdCoreMes::AmdCoreMes(AmdCoreRing& ring, AmdCoreFences& fences, const Config& config)
    : ring_(ring), fences_(fences), config_(config), layout_(mes_layout(config.generation)),
      features_(mes_features(config.generation, config.version_word)) {}

void AmdCoreMes::set_version_word(uint32_t word) {
  config_.version_word = word;
  features_ = mes_features(config_.generation, word);
}

MesStatus AmdCoreMes::submit(AmdCoreMesFrame& frame, const mes::MesField& status_addr, const mes::MesField& status_value, bool can_sleep,
                             uint64_t* completion) {
  if (&frame.layout() != &layout_ || !frame.ok()) [[unlikely]] return MesStatus::kBadRequest;
  if (!ring_.ready()) [[unlikely]] return MesStatus::kNotReady;
  AmdCoreWriteback& wb = ring_.writeback();
  const Optional<uint32_t> slot = wb.allocate();
  if (!slot) [[unlikely]] return MesStatus::kNoWriteback;
  wb.write64(slot.value(), 0);
  frame.put(status_addr, wb.gpu_address(slot.value()));
  frame.put(status_value, 1);
  if (!frame.ok()) [[unlikely]] {
    wb.free(slot.value());
    return MesStatus::kBadRequest;
  }

  if (can_sleep) {
    lock_.lock();
  } else if (!lock_.try_lock()) [[unlikely]] {
    wb.free(slot.value());
    return MesStatus::kBusy;
  }
  const Optional<uint64_t> sequence = fences_.next();
  uint32_t start = 0;
  if (!sequence || ring_.begin(kCommandWords, &start) != RingError::kNone) [[unlikely]] {
    lock_.unlock();
    wb.free(slot.value());
    return MesStatus::kNoRoom;
  }
  // The fence frame: QUERY_SCHEDULER_STATUS whose completion is the ring's fence with the sequence number.
  AmdCoreMesFrame fence(layout_);
  fence.begin(layout_.op_query_status);
  fence.put(layout_.query_mes_status.status_addr, ring_.slot_address(ring_.fence_slot()));
  fence.put(layout_.query_mes_status.status_value, sequence.value());
  if (!fence.ok()) [[unlikely]] {
    ring_.undo();
    lock_.unlock();
    wb.free(slot.value());
    return MesStatus::kBadRequest;
  }
  const ArrayView<uint32_t> words = ring_.words();
  const uint32_t mask = ring_.size_words() - 1;
  uint32_t at = start;
  for (const uint32_t w : frame.words()) words[at++ & mask] = w;
  for (const uint32_t w : fence.words()) words[at++ & mask] = w;
  ring_.commit(kCommandWords);
  lock_.unlock();

  const MesStatus waited = wait(sequence.value(), can_sleep);
  if (waited == MesStatus::kTimeout) [[unlikely]] return waited;   // the MES may still write the slot: it stays allocated
  const uint64_t value = wb.read64(slot.value());
  wb.free(slot.value());
  if (waited != MesStatus::kOk) [[unlikely]] return waited;
  if (completion) *completion = value;
  if (static_cast<uint32_t>(value) == 0) [[unlikely]] {
    __atomic_store_n(&last_error_word_, static_cast<uint32_t>(value >> 32), __ATOMIC_RELAXED);
    return MesStatus::kFailed;
  }
  return MesStatus::kOk;
}

MesStatus AmdCoreMes::wait(uint64_t sequence, bool can_sleep) {
  const uint64_t timeout = mes_command_timeout_us(config_.sriov, config_.emulation);
  const uint64_t first = timeout < kFirstPollUs ? timeout : kFirstPollUs;
  driver::FenceStatus status = fences_.wait(sequence, first, kFastPollStepUs);
  if (status == driver::FenceStatus::TimedOut) {
    status = fences_.wait(sequence, timeout - first, can_sleep ? kSlowPollStepUs : kFastPollStepUs);
  }
  if (status == driver::FenceStatus::Done) return MesStatus::kOk;
  if (status == driver::FenceStatus::Failed) [[unlikely]] return MesStatus::kNotReady;   // forced completion: the device is being reset
  return MesStatus::kTimeout;
}

uint32_t AmdCoreMes::queue_type(MesQueueType type) const {
  switch (type) {
    case MesQueueType::kGfx: return layout_.queue_gfx;
    case MesQueueType::kCompute: return layout_.queue_compute;
    case MesQueueType::kSdma: return layout_.queue_sdma;
  }
  return mes::kMesAbsentValue;
}

// --- commands ------------------------------------------------------------------------------------------------------------------------------

MesStatus AmdCoreMes::set_hw_resources(const MesHwResources& r) {
  const auto& F = layout_.set_hw_resources;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_set_hw_resources);
  f.put(F.vmid_mask_mmhub, r.vmid_mask_mmhub);
  f.put(F.vmid_mask_gfxhub, r.vmid_mask_gfxhub);
  f.put(F.gds_size, r.gds_size);
  f.put(F.paging_vmid, r.paging_vmid);
  for (uint32_t i = 0; i < 8; ++i) f.put(F.compute_hqd_mask, r.compute_hqd_mask[i], i);
  for (uint32_t i = 0; i < 2; ++i) f.put(F.gfx_hqd_mask, r.gfx_hqd_mask[i], i);
  for (uint32_t i = 0; i < 2; ++i) f.put(F.sdma_hqd_mask, r.sdma_hqd_mask[i], i);
  for (uint32_t i = 0; i < 5; ++i) f.put(F.aggregated_doorbells, r.aggregated_doorbells[i], i);
  f.put(F.g_sch_ctx_gpu_mc_ptr, r.scheduler_context_address);
  f.put(F.query_status_fence_gpu_mc_ptr, r.query_status_fence_address);
  for (uint32_t i = 0; i < 8; ++i) {
    f.put(F.gc_base, r.gc_base[i], i);
    f.put(F.mmhub_base, r.mmhub_base[i], i);
    f.put(F.osssys_base, r.osssys_base[i], i);
  }
  f.put_flag(F.disable_reset, r.disable_reset);
  f.put_flag(F.use_different_vmid_compute, r.use_different_vmid_compute);
  f.put_flag(F.disable_mes_log, r.disable_mes_log);
  f.put_flag(F.enable_level_process_quantum_check, r.enable_level_process_quantum_check);
  f.put_flag(F.enable_reg_active_poll, r.enable_reg_active_poll);
  f.put_flag(F.use_rs64mem_for_proc_gang_ctx, r.use_rs64mem_for_proc_gang_ctx);
  f.put_flag(F.enable_mes_event_int_logging, r.event_logging);
  if (r.event_logging) f.put(F.event_intr_history_gpu_mc_ptr, r.event_log_address);
  f.put_flag(F.limit_single_process, r.limit_single_process);
  f.put_optional(F.unmapped_doorbell_handling, r.unmapped_doorbell_handling);
  f.put(F.oversubscription_timer, r.oversubscription_timer);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::set_hw_resources_1(const MesHwResources1& r) {
  const MesPipe pipe = r.kiq_pipe ? MesPipe::kKiq : MesPipe::kScheduler;
  if (!mes_sends_hw_resources_1(config_.generation, pipe, decode_mes_version(config_.version_word).scheduler, r.kiq_pipe)) [[unlikely]] {
    return MesStatus::kUnsupported;
  }
  const auto& F = layout_.set_hw_resources_1;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_set_hw_resources_1);
  switch (config_.generation) {
    case MesGeneration::kMes11:
      f.put(F.enable_mes_info_ctx, 1);
      f.put(F.mes_info_ctx_mc_addr, r.sriov_mes_info ? r.resource_page + 4096 : 0);
      f.put(F.mes_info_ctx_size, r.sriov_mes_info ? kMesInfoBytes : 0);
      f.put(F.cleaner_shader_fence_mc_addr, r.resource_page);
      break;
    case MesGeneration::kMes12:
      f.put(F.enable_mes_debug_ctx, 0);
      f.put(F.mes_coop_mode, 0);
      f.put(F.mes_debug_ctx_mc_addr, 0);
      f.put(F.mes_debug_ctx_size, 0);
      f.put(F.mes_kiq_unmap_timeout, 10);
      f.put(F.coop_sch_shared_mc_addr, 0);
      f.put(F.cleaner_shader_fence_mc_addr, r.resource_page);
      break;
    case MesGeneration::kMes12_1: {
      const bool coop = r.cooperative && (!r.kiq_pipe || r.kiq_firmware_version >= 0x74);
      f.put(F.enable_mes_debug_ctx, 0);
      f.put(F.mes_coop_mode, coop ? 1 : 0);
      f.put(F.mes_debug_ctx_mc_addr, 0);
      f.put(F.mes_debug_ctx_size, 0);
      f.put(F.mes_kiq_unmap_timeout, 100);
      f.put(F.coop_sch_shared_mc_addr, coop ? r.coop_shared_address : 0);
      break;
    }
  }
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::query(uint32_t subopcode, uint32_t* out1, uint32_t* out2) {
  const auto& F = layout_.query_mes_status;
  AmdCoreWriteback& wb = ring_.writeback();
  const Optional<uint32_t> first = wb.allocate();
  if (!first) [[unlikely]] return MesStatus::kNoWriteback;
  const uint32_t a = first.value();
  uint32_t b = a;   // the second slot (GET_CTX_ARRAY_SIZE only)
  if (out2) {
    const Optional<uint32_t> second = wb.allocate();
    if (!second) [[unlikely]] {
      wb.free(a);
      return MesStatus::kNoWriteback;
    }
    b = second.value();
    wb.write64(b, 0);
  }
  wb.write64(a, 0);
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_query_status);
  f.put(F.subopcode, subopcode);
  if (out2) {
    f.put(F.proc_ctx_array_size_addr, wb.gpu_address(a));
    f.put(F.gang_ctx_array_size_addr, wb.gpu_address(b));
  } else {
    f.put(F.healthy_addr, wb.gpu_address(a));
  }
  const MesStatus status = submit(f, F.status_addr, F.status_value);
  if (status == MesStatus::kOk) {
    *out1 = wb.read(a);
    if (out2) *out2 = wb.read(b);
  }
  if (status != MesStatus::kTimeout) {   // a timed-out query may still be answered: its slots are not handed out again
    wb.free(a);
    if (out2) wb.free(b);
  }
  return status;
}

MesStatus AmdCoreMes::query_context_array_sizes(uint32_t* processes, uint32_t* gangs) {
  if (!processes || !gangs) [[unlikely]] return MesStatus::kBadRequest;
  return query(layout_.query_ctx_array_size, processes, gangs);
}

MesStatus AmdCoreMes::query_healthy(uint32_t* healthy) {
  if (!healthy) [[unlikely]] return MesStatus::kBadRequest;
  return query(layout_.query_check_healthy, healthy, nullptr);
}

MesStatus AmdCoreMes::query_status() {
  const auto& F = layout_.query_mes_status;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_query_status);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::add_queue(const MesUserQueue& q) {
  const auto& F = layout_.add_queue;
  if (q.context_indices && (q.process_index >= kMesMaxProcessIndices || q.gang_index >= kMesMaxGangIndices)) [[unlikely]] {
    return MesStatus::kBadRequest;
  }
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_add_queue);
  f.put(F.process_id, q.pasid);
  f.put(F.page_table_base_addr, q.page_table_base);
  f.put(F.process_va_start, 0);
  f.put(F.process_va_end, q.va_end_pages);
  f.put(F.process_quantum, kMesProcessQuantum);
  f.put(F.process_context_addr, q.process_context_address);
  f.put(F.gang_quantum, kMesGangQuantum);
  f.put(F.gang_context_addr, q.gang_context_address);
  f.put(F.inprocess_gang_priority, layout_.priority_normal);
  f.put(F.gang_global_priority_level, q.gang_priority);
  f.put(F.doorbell_offset, q.doorbell_offset);
  f.put(F.mqd_addr, q.mqd_address);
  f.put(F.wptr_addr, features_.wptr_mc_address ? q.wptr_mc_address : q.wptr_va);
  f.put(F.queue_type, queue_type(q.type));
  f.put(F.vm_context_cntl, q.vm_context_cntl);
  f.put(F.gds_size, q.ring_size_dwords);
  f.put(F.gws_base, q.gws_base);
  f.put(F.gws_size, q.gws_size);
  f.put(F.trap_handler_addr, q.trap_handler_address);
  f.put(F.tma_addr, q.tma_address);
  f.put_flag(F.paging, false);
  f.put_flag(F.is_tmz_queue, q.tmz);
  f.put_flag(F.is_kfd_process, q.kfd_process);
  f.put_flag(F.trap_en, q.trap_enable);
  f.put_flag(F.is_aql_queue, q.aql_queue);
  f.put_flag(F.skip_process_ctx_clear, q.skip_process_ctx_clear);
  f.put_flag(F.exclusively_scheduled, q.exclusively_scheduled);
  if (q.context_indices) {
    f.put(F.process_context_array_index, q.process_index);
    f.put(F.gang_context_array_index, q.gang_index);
  }
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::map_legacy_queue(const MesLegacyQueue& q) {
  if (!features_.map_legacy_queues) [[unlikely]] return MesStatus::kUnsupported;
  const auto& F = layout_.add_queue;
  // The MES's own scheduler queue (Navi4x.md 10.4: queue type 3, SCHQ) exists in API v12 only.
  const uint32_t type = q.scheduler_queue ? layout_.queue_scheduler : queue_type(q.type);
  if (type == mes::kMesAbsentValue) [[unlikely]] return MesStatus::kUnsupported;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_add_queue);
  f.put(F.pipe_id, q.pipe);
  f.put(F.queue_id, q.queue);
  f.put(F.doorbell_offset, q.doorbell_offset);
  f.put(F.mqd_addr, q.mqd_address);
  f.put(F.wptr_addr, q.wptr_address);
  f.put(F.queue_type, type);
  f.put_flag(F.map_legacy_kq, true);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::remove_queue(uint32_t doorbell_offset, uint64_t gang_context_address, MesQueueType type, bool after_reset,
                                   bool context_indices, uint32_t gang_index) {
  if (context_indices && gang_index >= kMesMaxGangIndices) [[unlikely]] return MesStatus::kBadRequest;
  const auto& F = layout_.remove_queue;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_remove_queue);
  f.put(F.doorbell_offset, doorbell_offset);
  f.put(F.gang_context_addr, gang_context_address);
  if (context_indices) f.put(F.gang_context_array_index, gang_index);
  f.put(F.queue_type, queue_type(type));
  f.put_flag(F.remove_queue_after_reset, after_reset && features_.remove_queue_after_reset);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::unmap_legacy_queue(uint32_t pipe, uint32_t queue, uint32_t doorbell_offset, MesQueueType type, bool after_reset) {
  const auto& F = layout_.remove_queue;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_remove_queue);
  f.put(F.doorbell_offset, doorbell_offset);
  f.put(F.gang_context_addr, 0);
  f.put(F.pipe_id, pipe);
  f.put(F.queue_id, queue);
  f.put_flag(F.unmap_legacy_queue, true);
  f.put(F.queue_type, queue_type(type));
  f.put_flag(F.remove_queue_after_reset, after_reset && features_.remove_queue_after_reset);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::preempt_legacy_gfx_queue(uint32_t pipe, uint32_t queue, uint32_t doorbell_offset, uint64_t trailing_fence_address,
                                               uint32_t trailing_fence_value) {
  const auto& F = layout_.remove_queue;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_remove_queue);
  f.put(F.doorbell_offset, doorbell_offset);
  f.put(F.gang_context_addr, 0);
  f.put(F.pipe_id, pipe);
  f.put(F.queue_id, queue);
  f.put_flag(F.preempt_legacy_gfx_queue, true);
  f.put(F.tf_addr, trailing_fence_address);
  f.put(F.tf_data, trailing_fence_value);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::reset_queue(MesQueueType type, uint32_t doorbell_offset) {
  if (!features_.queue_reset) [[unlikely]] return MesStatus::kUnsupported;
  const auto& F = layout_.reset;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_reset);
  f.put_flag(F.reset_queue_only, true);
  f.put(F.doorbell_offset, doorbell_offset);
  f.put(F.queue_type, queue_type(type));
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::reset_legacy_gfx_queue(const MesLegacyGfxReset& q) {
  if (!features_.queue_reset) [[unlikely]] return MesStatus::kUnsupported;
  const auto& F = layout_.reset;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_reset);
  f.put_flag(F.reset_legacy_gfx, true);
  f.put(F.pipe_id_lp, q.pipe);
  f.put(F.queue_id_lp, q.queue);
  f.put(F.mqd_mc_addr_lp, q.mqd_address);
  f.put(F.doorbell_offset_lp, q.doorbell_offset);
  f.put(F.wptr_addr_lp, q.wptr_address);
  f.put(F.vmid_id_lp, q.vmid);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::detect_hung_queues(MesQueueType type, bool then_reset, uint32_t (&hung)[kHungQueueWords]) {
  if (!features_.queue_reset) [[unlikely]] return MesStatus::kUnsupported;
  const auto& F = layout_.reset;
  AmdCoreWriteback& wb = ring_.writeback();
  const Optional<uint32_t> slot = wb.allocate();   // one slot is exactly the 8 words of the array
  if (!slot) [[unlikely]] return MesStatus::kNoWriteback;
  for (uint32_t i = 0; i < kHungQueueWords; ++i) wb.write(slot.value() + i, 0);
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_reset);
  f.put(F.queue_type, queue_type(type));
  f.put_flag(then_reset ? F.hang_detect_then_reset : F.hang_detect_only, true);
  f.put(F.doorbell_offset_addr, wb.gpu_address(slot.value()));
  const MesStatus status = submit(f, F.status_addr, F.status_value);
  if (status == MesStatus::kOk) {
    for (uint32_t i = 0; i < kHungQueueWords; ++i) hung[i] = wb.read(slot.value() + i);
  }
  if (status != MesStatus::kTimeout) wb.free(slot.value());
  return status;
}

MesStatus AmdCoreMes::suspend_all(uint64_t fence_address, uint32_t fence_value, bool include_sdma) {
  if (!features_.suspend_resume_all || (include_sdma && !features_.suspend_sdma_with_all)) [[unlikely]] return MesStatus::kUnsupported;
  const auto& F = layout_.suspend;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_suspend);
  f.put_flag(F.suspend_all_gangs, true);
  if (include_sdma) f.put_flag(F.suspend_all_sdma_gangs, true);
  f.put(F.suspend_fence_addr, fence_address);
  f.put(F.suspend_fence_value, fence_value);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::suspend_gang(uint64_t gang_context_address, uint32_t doorbell_offset, uint64_t fence_address, uint32_t fence_value) {
  const auto& F = layout_.suspend;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_suspend);
  f.put(F.gang_context_addr, gang_context_address);
  f.put(F.doorbell_offset, doorbell_offset);
  f.put(F.suspend_fence_addr, fence_address);
  f.put(F.suspend_fence_value, fence_value);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::resume_all() {
  if (!features_.suspend_resume_all) [[unlikely]] return MesStatus::kUnsupported;
  const auto& F = layout_.resume;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_resume);
  f.put_flag(F.resume_all_gangs, true);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::resume_gang(uint64_t gang_context_address, uint32_t doorbell_offset) {
  const auto& F = layout_.resume;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_resume);
  f.put(F.gang_context_addr, gang_context_address);
  f.put(F.doorbell_offset, doorbell_offset);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::write_register(uint32_t reg, uint32_t value, bool can_sleep) {
  const auto& F = layout_.misc;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_misc);
  f.put(F.opcode, layout_.misc_write_reg);
  f.put(F.write_reg_offset, reg);
  f.put(F.write_reg_value, value);
  return submit(f, F.status_addr, F.status_value, can_sleep);
}

MesStatus AmdCoreMes::read_register(uint32_t reg, uint32_t* value, bool can_sleep) {
  if (!value) [[unlikely]] return MesStatus::kBadRequest;
  const auto& F = layout_.misc;
  AmdCoreWriteback& wb = ring_.writeback();
  const Optional<uint32_t> slot = wb.allocate();
  if (!slot) [[unlikely]] return MesStatus::kNoWriteback;
  wb.write(slot.value(), 0);
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_misc);
  f.put(F.opcode, layout_.misc_read_reg);
  f.put(F.read_reg_offset, reg);
  f.put(F.read_reg_buffer_addr, wb.gpu_address(slot.value()));
  const MesStatus status = submit(f, F.status_addr, F.status_value, can_sleep);
  if (status == MesStatus::kOk) *value = wb.read(slot.value());
  if (status != MesStatus::kTimeout) wb.free(slot.value());
  return status;
}

MesStatus AmdCoreMes::misc_reg(uint32_t op, uint32_t reference, uint32_t mask, uint32_t reg1, uint32_t reg2, bool can_sleep) {
  const auto& F = layout_.misc;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_misc);
  f.put(F.opcode, layout_.misc_wait_reg_mem);
  f.put(F.wrm_op, op);
  f.put(F.wrm_reference, reference);
  f.put(F.wrm_mask, mask);
  f.put(F.wrm_reg_offset1, reg1);
  f.put(F.wrm_reg_offset2, reg2);
  return submit(f, F.status_addr, F.status_value, can_sleep);
}

MesStatus AmdCoreMes::wait_register(uint32_t reg, uint32_t reference, uint32_t mask, bool can_sleep) {
  return misc_reg(layout_.wrm_wait, reference, mask, reg, 0, can_sleep);
}

MesStatus AmdCoreMes::write_then_wait(uint32_t write_reg, uint32_t wait_reg, uint32_t reference, uint32_t mask, bool can_sleep) {
  return misc_reg(layout_.wrm_write_wait, reference, mask, write_reg, wait_reg, can_sleep);
}

MesStatus AmdCoreMes::flush_vmid(const RingVmFlush& flush, bool can_sleep) {
  if (flush.vmid > 15 || flush.req_reg == kNoRegister || flush.ack_reg == kNoRegister) [[unlikely]] return MesStatus::kBadRequest;
  return write_then_wait(flush.req_reg, flush.ack_reg, flush.request, 1u << flush.vmid, can_sleep);
}

MesStatus AmdCoreMes::change_config_limit_single_process(bool limit) {
  if (!features_.change_config) [[unlikely]] return MesStatus::kUnsupported;
  const auto& F = layout_.misc;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_misc);
  f.put(F.opcode, layout_.misc_change_config);
  f.put(F.change_config_opcode, layout_.change_config_limit_single_process);
  f.put_flag(F.change_config_limit_single_process, limit);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::notify_work_on_unmapped_queue() {
  if (!features_.notify_work_on_unmapped || layout_.misc_notify_work_on_unmapped_queue == mes::kMesAbsentValue) [[unlikely]] {
    return MesStatus::kUnsupported;
  }
  const auto& F = layout_.misc;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_misc);
  f.put(F.opcode, layout_.misc_notify_work_on_unmapped_queue);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::set_shader_debugger(const MesShaderDebugger& d) {
  const auto& F = layout_.misc;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_misc);
  f.put(F.opcode, layout_.misc_set_shader_debugger);
  f.put(F.debugger_process_context_addr, d.process_context_address);
  f.put_flag(F.debugger_single_memop, d.single_memop);
  f.put_flag(F.debugger_single_alu_op, d.single_alu_op);
  f.put_optional(F.debugger_process_ctx_flush, d.process_ctx_flush ? 1 : 0);
  f.put(F.debugger_spi_gdbg_per_vmid_cntl, d.spi_gdbg_per_vmid_cntl);
  for (uint32_t i = 0; i < 4; ++i) f.put(F.debugger_tcp_watch_cntl, d.tcp_watch_cntl[i], i);
  // Firmware before API version 14 does not read the trap-enable word: asking for it there is refused rather than silently dropped.
  if (d.trap_enable && !features_.debugger_trap_flag) [[unlikely]] return MesStatus::kUnsupported;
  if (features_.debugger_trap_flag) f.put_flag(F.debugger_trap_en, d.trap_enable);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::update_root_page_table(uint64_t page_table_base, uint64_t process_context_address) {
  const auto& F = layout_.update_root_page_table;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_update_root_page_table);
  f.put(F.page_table_base_addr, page_table_base);
  f.put(F.process_context_addr, process_context_address);
  return submit(f, F.status_addr, F.status_value);
}

MesStatus AmdCoreMes::invalidate_tlbs(uint32_t pasid, uint32_t flush_type, MesHub hub, bool can_sleep) {
  if (!features_.invalidate_tlbs || layout_.op_inv_tlbs == mes::kMesAbsentValue) [[unlikely]] return MesStatus::kUnsupported;
  if (flush_type > 2) [[unlikely]] return MesStatus::kBadRequest;
  const auto& F = layout_.inv_tlbs;
  AmdCoreMesFrame f(layout_);
  f.begin(layout_.op_inv_tlbs);
  f.put(F.inv_sel, 0);
  f.put(F.flush_type, flush_type);
  f.put(F.inv_sel_id, pasid);
  f.put(F.hub_id, hub == MesHub::kGfx ? layout_.hub_gc : layout_.hub_mm);
  return submit(f, F.status_addr, F.status_value, can_sleep);
}

}  // namespace hardware::amd_core
