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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStream.hpp"

namespace hardware::pvr_rogue {
namespace {

using Common = fwif::RogueFwifFwcommoncontext;
using Render = fwif::RogueFwifFwrendercontext;
using Compute = fwif::RogueFwifFwcomputecontext;
using Transfer = fwif::RogueFwifFwtransfercontext;

static_assert(Render::kSize == 680);
static_assert(fwif::RogueFwifGeomRegistersCaswitch::kSize == 184 && fwif::RogueFwifCdmRegistersCswitch::kSize <= 184);

// Bytes per ISP store register in the fragment and transfer save areas. Section 10 says one 64-bit register per pipe; the firmware-interface layout
// declares frag_reg_isp_store as u32[]. The larger reading is allocated, so that the firmware stays inside the area whichever is right.
constexpr uint32_t kIspStoreBytes = 8;

GpuStatus from_memory(FwMemoryError error) {
  return error == FwMemoryError::NotReady || error == FwMemoryError::BadRange ? GpuStatus::Invalid : GpuStatus::NoMemory;
}

}  // namespace

uint32_t context_state_bytes(QueueKind kind, const PvrRogueDeviceInfo& info) {
  switch (kind) {
    case QueueKind::Geometry: return fwif::RogueFwifGeomCtxState::kSize;
    case QueueKind::Compute: return fwif::RogueFwifComputeCtxState::kSize;
    case QueueKind::Fragment: {
      uint64_t pipes = 0;
      if (info.has(Feature::XeMemoryHierarchy)) {
        pipes = info.value(Feature::NumRasterPipes);
        if (info.has(Feature::GpuMulticoreSupport)) pipes *= 1 + info.value(Feature::XpuMaxSlaves);
      } else {
        pipes = info.value(Feature::NumIspIppPipes);
      }
      if (pipes == 0 || pipes > 1024) [[unlikely]] return 0;
      return fwif::RogueFwifFragCtxState::kSize + static_cast<uint32_t>(pipes) * kIspStoreBytes;
    }
    case QueueKind::Transfer: {
      const uint64_t pipes = info.has(Feature::XeMemoryHierarchy) ? 1 : info.value(Feature::NumIspIppPipes);
      if (pipes == 0 || pipes > 1024) [[unlikely]] return 0;
      return fwif::RogueFwifFragCtxState::kSize + static_cast<uint32_t>(pipes) * kIspStoreBytes;
    }
  }
  return 0;
}

int32_t firmware_priority(int32_t priority) {
  switch (priority) {
    case kPriorityLow: return 0;
    case kPriorityNormal: return 1;
    case kPriorityHigh: return 2;
    default: return -1;
  }
}

// --- PvrRogueQueue

uint32_t PvrRogueQueue::dm() const {
  switch (kind_) {
    case QueueKind::Geometry: return kDmGeom;
    case QueueKind::Fragment: return kDmFrag;
    case QueueKind::Compute: return kDmCdm;
    case QueueKind::Transfer: return kDmFrag;
  }
  return kDmFrag;
}

uint32_t PvrRogueQueue::timeline_value() const { return timeline_.valid() ? timeline_.read32(0) : 0; }

uint64_t PvrRogueQueue::update_completed() {
  const uint64_t created = fences_.last_created();
  const uint32_t behind = static_cast<uint32_t>(created) - timeline_value();
  // A word ahead of the last issued number cannot be the firmware's: only numbers the host issued are ever written (ignored).
  if (static_cast<int32_t>(behind) < 0 || behind > created) [[unlikely]] return fences_.last_signalled();
  const uint64_t completed = created - behind;
  fences_.signal(completed);
  return completed;
}

void PvrRogueQueue::fail_pending() {
  const uint64_t last = fences_.last_created();
  // At most one CCCB of jobs is pending (each takes at least 120 bytes of the 32 KiB ring), so this loop is short.
  for (uint64_t fence = fences_.last_signalled() + 1; fence <= last; ++fence) fences_.signal(fence, true);
}

// --- PvrRogueContext

PvrRogueQueue* PvrRogueContext::queue_for(QueueKind kind) {
  for (uint32_t i = 0; i < queue_count_; ++i) {
    if (queues_[i].kind_ == kind) return &queues_[i];
  }
  return nullptr;
}

GpuStatus PvrRogueContext::create(PvrRogueFirmwareHeap& heap, const PvrRogueDeviceInfo& info, const ContextArgs& args) {
  if (object_.valid()) [[unlikely]] return GpuStatus::Invalid;
  // Section 17: type, flags 0, priority (high needs privilege), the static state (required for render and compute, none for transfer), the VM context.
  if (args.flags != 0 || !args.vm || !args.vm->ready()) [[unlikely]] return GpuStatus::Invalid;
  const int32_t priority = firmware_priority(args.priority);
  if (priority < 0) [[unlikely]] return GpuStatus::Invalid;
  if (args.priority > kPriorityNormal && !args.privileged) [[unlikely]] return GpuStatus::Denied;
  uint32_t object_bytes = 0;
  streams::StreamKind stream = streams::StreamKind::StaticRenderContext;
  switch (args.type) {
    case ContextType::Render:
      object_bytes = Render::kSize;
      static_offset_ = Render::static_render_context_state.offset;   // ctxswitch_regs[0]
      queue_count_ = 2;
      queues_[0].kind_ = QueueKind::Geometry;
      queues_[0].common_offset_ = Render::geom_context.offset;
      queues_[1].kind_ = QueueKind::Fragment;
      queues_[1].common_offset_ = Render::frag_context.offset;
      break;
    case ContextType::Compute:
      object_bytes = Compute::kSize;
      stream = streams::StreamKind::StaticComputeContext;
      static_offset_ = Compute::static_compute_context_state.offset;
      queue_count_ = 1;
      queues_[0].kind_ = QueueKind::Compute;
      queues_[0].common_offset_ = Compute::cdm_context.offset;
      break;
    case ContextType::TransferFrag:
      object_bytes = Transfer::kSize;
      queue_count_ = 1;
      queues_[0].kind_ = QueueKind::Transfer;
      queues_[0].common_offset_ = Transfer::tq_context.offset;
      break;
    default:
      return GpuStatus::Invalid;
  }
  type_ = args.type;
  if (args.type == ContextType::TransferFrag) {
    if (!args.static_context_state.empty()) [[unlikely]] {
      queue_count_ = 0;
      return GpuStatus::Invalid;
    }
    static_bytes_ = 0;
  } else {
    if (args.static_context_state.empty()) [[unlikely]] {
      queue_count_ = 0;
      return GpuStatus::Invalid;
    }
    static_bytes_ = stream_dest_bytes(stream);
    if (process_stream(stream, info, args.static_context_state, ByteView(static_state_).first(static_bytes_)) != GpuStatus::Ok) [[unlikely]] {
      queue_count_ = 0;
      return GpuStatus::Invalid;
    }
  }
  for (uint32_t i = 0; i < queue_count_; ++i) {
    queues_[i].state_bytes_ = context_state_bytes(queues_[i].kind_, info);
    if (queues_[i].state_bytes_ == 0) [[unlikely]] {
      queue_count_ = 0;
      return GpuStatus::Invalid;   // a core whose device information lacks a pipe count
    }
  }
  priority_ = static_cast<uint32_t>(priority);
  pid_ = args.pid;
  id_ = args.id;
  callstack_ = args.callstack_addr;
  vm_ = args.vm;
  faulty_ = false;

  FwMemoryError error = heap.allocate(object_bytes, false, object_);
  for (uint32_t i = 0; i < queue_count_ && error == FwMemoryError::None; ++i) {
    PvrRogueQueue& queue = queues_[i];
    const GpuStatus cccb = queue.cccb_.create(heap);
    if (cccb != GpuStatus::Ok) [[unlikely]] {
      release();
      return cccb;
    }
    error = heap.allocate(4, false, queue.timeline_);
    if (error == FwMemoryError::None) error = heap.allocate(queue.state_bytes_, false, queue.save_area_);
    queue.common_fw_ = object_.valid() ? object_.fw_address_at(queue.common_offset_) : 0;
    queue.cleaned_ = false;
  }
  if (error != FwMemoryError::None) [[unlikely]] {
    release();
    return from_memory(error);
  }
  write_objects();
  return GpuStatus::Ok;
}

void PvrRogueContext::write_common(PvrRogueQueue& queue) {
  const uint32_t base = queue.common_offset_;
  auto field = [&](fwif::Member member) { return fwif::Member{base + member.offset, member.bytes}; };
  object_.write(field(Common::ccbctl_fw_addr), queue.cccb_.ctl_fw_address());
  object_.write(field(Common::ccb_fw_addr), queue.cccb_.ring_fw_address());
  object_.write(field(Common::dm), queue.dm());
  object_.write(field(Common::priority), priority_);
  object_.write(field(Common::priority_seq_num), 0);
  object_.write(field(Common::max_deadline_ms), kMaxDeadlineMs);
  object_.write(field(Common::pid), pid_);
  object_.write(field(Common::server_common_context_id), id_);
  object_.write(field(Common::fw_mem_context_fw_addr), vm_->memory_context_fw_address());
  object_.write(field(Common::context_state_addr), queue.save_area_.fw_address());
}

void PvrRogueContext::write_objects() {
  if (!object_.valid()) return;
  object_.zero();
  if (static_bytes_ != 0) (void)object_.copy_in(static_offset_, ConstByteView(static_state_).first(static_bytes_));
  for (uint32_t i = 0; i < queue_count_; ++i) {
    PvrRogueQueue& queue = queues_[i];
    queue.cccb_.reset();
    queue.timeline_.write32(0, static_cast<uint32_t>(queue.fences_.last_created()));
    queue.save_area_.zero();
    if (queue.kind_ == QueueKind::Geometry) {
      queue.save_area_.write64(fwif::RogueFwifGeomCtxState::geom_core.offset + fwif::RogueFwifGeomCtxStatePerGeom::geom_reg_vdm_call_stack_pointer_init.offset,
                               callstack_);
    }
    write_common(queue);
  }
}

void PvrRogueContext::restart_after_reset() {
  for (uint32_t i = 0; i < queue_count_; ++i) {
    PvrRogueQueue& queue = queues_[i];
    const uint64_t last = queue.fences_.last_created();
    if (!queue.idle()) mark_faulty();
    queue.timeline_.write32(0, static_cast<uint32_t>(last));
    // The abandoned jobs fail, so that nobody waits for them forever.
    queue.fail_pending();
  }
}

void PvrRogueContext::abandon() {
  mark_faulty();
  for (uint32_t i = 0; i < queue_count_; ++i) queues_[i].fail_pending();
}

GpuStatus PvrRogueContext::cleanup(PvrRogueFwRuntime& runtime) {
  bool busy = false;
  for (uint32_t i = 0; i < queue_count_; ++i) {
    PvrRogueQueue& queue = queues_[i];
    if (queue.cleaned_) continue;
    uint32_t word = 0;
    const FwStatus status = runtime.send_and_wait(make_cleanup_command(CleanupType::FwCommonContext, queue.common_fw_), kCommandTimeoutUs, &word);
    switch (status) {
      case FwStatus::Ok: break;
      case FwStatus::Busy:
      case FwStatus::NotRunning: busy = true; continue;   // the KCCB is full, or the firmware is not up: later
      case FwStatus::TimedOut: return GpuStatus::TimedOut;
      case FwStatus::BadSlot:
      case FwStatus::NotCreated: return GpuStatus::Invalid;
    }
    if ((word & kccb::kRtnCleanupBusy) != 0) {
      busy = true;   // the firmware still uses it: an ordinary outcome, tried again later
      continue;
    }
    queue.cleaned_ = true;
  }
  return busy ? GpuStatus::Busy : GpuStatus::Ok;
}

void PvrRogueContext::release() {
  for (uint32_t i = 0; i < kMaxQueues; ++i) {
    PvrRogueQueue& queue = queues_[i];
    // Waiters on a queue that goes away are released with a failure.
    queue.fail_pending();
    queue.save_area_.release();
    queue.timeline_.release();
    queue.cccb_.destroy();
    queue.common_fw_ = 0;
    queue.cleaned_ = false;
  }
  object_.release();
  queue_count_ = 0;
  vm_.reset();
}

}  // namespace hardware::pvr_rogue
