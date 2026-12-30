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

#include "AgxQueue.hpp"
#include "AgxInitValues.hpp"

namespace hardware::agx {

namespace W = fw::workqueue;
namespace I = fw::initdata;

// --- AgxUserVm

AgxUserVm::AgxUserVm(allocators::IAllocator& allocator, AgxGpu& gpu, AgxContextTable& contexts, uint32_t id)
    : gpu_(gpu), contexts_(contexts), vm_(allocator, gpu.tlb(), gpu.chip().uat_oas, id), mappings_(allocator), kept_(allocator), id_(id) {}

AgxUserVm::~AgxUserVm() {
  (void)contexts_.forget(*this);   // no submit holds the VM any more (they keep references), so this is not Busy
  (void)vm_.destroy();
}

Status AgxUserVm::create(uint64_t kernel_start, uint64_t kernel_end) {
  const Status status = vm_.create(kernel_start, kernel_end);
  if (status != Status::Ok) [[unlikely]] return status;
  vm_.set_cache_flush(gpu_.cache_flush());
  return Status::Ok;
}

Status AgxUserVm::bind(const AgxBindOp& op, const SharedPointer<AgxGemObject>& gem) {
  const bool unbinding = (op.flags & vm::kBindUnbind) != 0;
  if (!unbinding) {
    if (!gem) [[unlikely]] return Status::NotFound;
    if (!gem->bindable_in(id_)) [[unlikely]] return Status::Invalid;
  }
  kernel::ScopedMutex guard(lock_);
  // Room for the new range and its object before anything changes, so that a mapping is never left without the reference that keeps its
  // pages alive.
  if (!unbinding && (!mappings_.reserve(mappings_.count() + 2) || !kept_.reserve(kept_.count() + 1))) [[unlikely]] return Status::OutOfMemory;
  const Status status = vm_.bind(unbinding ? ArrayView<const uint64_t>() : gem->pages(), op.flags, op.offset, op.range, op.addr);
  // An invalid request changes nothing. A successful bind or unbind leaves nothing of what the range mapped before. Any other failure may
  // have left pages mapped (an unmap whose cache flush failed keeps them, AgxCacheFlush.hpp): then every reference is kept, the new
  // object's too, so no mapped page outlives the object it belongs to.
  if (status == Status::Invalid || status == Status::NotFound || (status != Status::Ok && unbinding)) return status;
  if (status == Status::Ok) forget_locked(op.addr, op.addr + op.range);
  if (unbinding) return status;
  Mapping m;
  m.start = op.addr;
  m.end = op.addr + op.range;
  m.gem = gem.get();
  (void)mappings_.push_back(m);   // reserved above
  for (Kept& k : kept_) {
    if (k.gem.get() == gem.get()) {
      ++k.ranges;
      return status;
    }
  }
  Kept k;
  k.gem = gem;
  k.ranges = 1;
  (void)kept_.push_back(util::move(k));   // reserved above
  return status;
}

void AgxUserVm::count_locked(const AgxGemObject* gem, int64_t delta) {
  for (uint64_t i = 0; i < kept_.count(); ++i) {
    if (kept_[i].gem.get() != gem) continue;
    kept_[i].ranges = static_cast<uint64_t>(static_cast<int64_t>(kept_[i].ranges) + delta);
    if (kept_[i].ranges == 0) (void)kept_.remove_at(i);
    return;
  }
}

void AgxUserVm::forget_locked(uint64_t start, uint64_t end) {
  for (uint64_t i = 0; i < mappings_.count();) {
    const Mapping m = mappings_[i];
    if (m.end <= start || m.start >= end) {
      ++i;
      continue;
    }
    const bool left = m.start < start, right = m.end > end;
    if (left && right) {
      // The range is cut out of the middle: two ranges map the object from now on. Without memory for the second the mapping stays whole,
      // which keeps the object alive longer than needed, never shorter.
      Mapping tail = m;
      tail.start = end;
      if (!mappings_.insert(i + 1, tail)) [[unlikely]] return;
      mappings_[i].end = start;
      count_locked(m.gem, 1);
      i += 2;
    } else if (left) {
      mappings_[i].end = start;
      ++i;
    } else if (right) {
      mappings_[i].start = end;
      ++i;
    } else {
      (void)mappings_.remove_at(i);
      count_locked(m.gem, -1);
    }
  }
}

uint32_t AgxUserVm::kept_objects() const {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(kept_.count());
}

// --- AgxContextTable

Status AgxContextTable::acquire(AgxUserVm& vm) {
  kernel::ScopedMutex guard(lock_);
  const uint32_t bound = vm.vm().context();
  if (bound != 0) {
    last_use_[bound] = ++clock_;
    __atomic_add_fetch(&vm.in_flight_, 1, __ATOMIC_ACQ_REL);
    return Status::Ok;
  }
  // A free context, else the one whose VM has been idle longest.
  uint32_t chosen = 0;
  for (uint32_t context = 1; context < kContexts && chosen == 0; ++context) chosen = owners_[context] == nullptr ? context : 0;
  if (chosen == 0) {
    uint64_t oldest = UINT64_MAX;
    for (uint32_t context = 1; context < kContexts; ++context) {
      const bool idle = owners_[context]->in_flight() == 0;
      if (idle && last_use_[context] < oldest) {
        oldest = last_use_[context];
        chosen = context;
      }
    }
    if (chosen == 0) return Status::Busy;   // every context has work: wait for completions
    const Status status = unbind_locked(chosen);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  const bool g14x = gpu_.layout().gpu == GpuLayout::G14X;
  const Status status = gpu_.ttbs().bind(gpu_.handoff(), gpu_.time(), gpu_.tlb(), chosen, vm.vm().root(), g14x, gpu_.space().upper_root());
  if (status != Status::Ok) [[unlikely]] return status;
  owners_[chosen] = &vm;
  last_use_[chosen] = ++clock_;
  vm.vm().set_context(chosen);
  __atomic_add_fetch(&vm.in_flight_, 1, __ATOMIC_ACQ_REL);
  return Status::Ok;
}

void AgxContextTable::release(AgxUserVm& vm) { __atomic_sub_fetch(&vm.in_flight_, 1, __ATOMIC_ACQ_REL); }

Status AgxContextTable::unbind_locked(uint32_t context) {
  AgxUserVm* owner = owners_[context];
  if (owner == nullptr) return Status::Ok;
  const Status status = gpu_.ttbs().unbind(gpu_.handoff(), gpu_.time(), gpu_.tlb(), context, owner->vm().root());
  if (status != Status::Ok) [[unlikely]] return status;
  owner->vm().set_context(0);
  owners_[context] = nullptr;
  return Status::Ok;
}

Status AgxContextTable::forget(AgxUserVm& vm) {
  kernel::ScopedMutex guard(lock_);
  if (vm.in_flight() != 0) [[unlikely]] return Status::Busy;
  const uint32_t context = vm.vm().context();
  if (context == 0 || context >= kContexts || owners_[context] != &vm) return Status::Ok;
  return unbind_locked(context);
}

uint32_t AgxContextTable::owner_id(uint32_t context) const {
  kernel::ScopedMutex guard(lock_);
  return context < kContexts && owners_[context] != nullptr ? owners_[context]->id() : 0;
}

// --- AgxUserQueue

AgxUserQueue::AgxUserQueue(allocators::IAllocator& allocator, AgxGpu& gpu, AgxBufferManager& manager, const SharedPointer<AgxUserVm>& vm,
                           uint32_t queue_id)
    : gpu_(gpu),
      vm_(vm),
      context_(gpu.space(), gpu.layout()),
      vertex_(gpu.space(), allocator, gpu.layout()),
      fragment_(gpu.space(), allocator, gpu.layout()),
      compute_(gpu.space(), allocator, gpu.layout()),
      heap_(gpu.space(), vm->vm(), manager, allocator, combination_of(gpu.layout())),
      queue_id_(queue_id) {}

AgxUserQueue::~AgxUserQueue() {
  // The device calls teardown() and keeps the queue while it fails; here it either succeeded or the firmware is gone.
  if (created_) (void)teardown();
}

Status AgxUserQueue::create(uint32_t user_priority, uint64_t usc_exec_base) {
  if (created_) [[unlikely]] return Status::Invalid;
  Status status = agx_firmware_priority(user_priority, &firmware_priority_);
  if (status != Status::Ok) [[unlikely]] return status;
  usc_exec_base_ = usc_exec_base;
  status = context_.create(queue_id_);
  if (status == Status::Ok) status = vertex_.create(context_, wq::kPipeVertex, firmware_priority_, queue_id_);
  if (status == Status::Ok) status = fragment_.create(context_, wq::kPipeFragment, firmware_priority_, queue_id_);
  if (status == Status::Ok) status = compute_.create(context_, wq::kPipeCompute, firmware_priority_, queue_id_);
  AgxTilerHeapConfig config;
  config.chip = &gpu_.chip();
  config.clusters = gpu_.identity().clusters;
  if (status == Status::Ok) status = heap_.create(config);
  if (status != Status::Ok) [[unlikely]] {
    // Nothing was ever submitted: the firmware has not seen the context, so it is freed at once.
    (void)heap_.destroy();
    (void)vertex_.release();
    (void)fragment_.release();
    (void)compute_.release();
    context_.release();
    return status;
  }
  created_ = true;
  return Status::Ok;
}

Status AgxUserQueue::teardown() {
  if (!created_) return Status::Ok;
  if (vertex_.pending() != 0 || fragment_.pending() != 0 || compute_.pending() != 0 || heap_.in_flight() != 0) [[unlikely]] return Status::Busy;
  if (context_.created()) {
    if (gpu_.running()) {
      // 10.10: the firmware destroys the context before its memory is reused. A failure keeps everything for the next attempt.
      Status status = gpu_.retire_context(context_.release_keeping_context());
      if (status != Status::Ok) [[unlikely]] return status;
    } else {
      context_.release();   // the firmware is gone (crashed or stopped): nothing reads this memory any more
    }
  }
  if (gpu_.running()) {
    const Status status = gpu_.reap_contexts();
    if (status != Status::Ok) [[unlikely]] return status;
  }
  Status status = heap_.destroy();
  if (status == Status::Ok) status = vertex_.release();
  if (status == Status::Ok) status = fragment_.release();
  if (status == Status::Ok) status = compute_.release();
  if (status != Status::Ok) [[unlikely]] return status;
  created_ = false;
  return Status::Ok;
}

bool AgxUserQueue::previous(uint32_t subqueue, AgxBarrierWait* out) const {
  *out = AgxBarrierWait();
  const AgxWorkQueue& queue = subqueue == submit::kSubqueueRender ? fragment_ : compute_;
  if (queue.pending() == 0) return false;
  const uint32_t slot = queue.slot();
  if (slot >= event::kSlots) [[unlikely]] return false;
  out->slot = slot;
  out->value = queue.last_value();
  out->fw_stamp_gpu = gpu_.event_slots().firmware_stamp_address(slot);
  return true;
}

// --- Building a submit

namespace {

// One reservation that is cancelled unless it was submitted.
struct HeldReservation {
  AgxWorkQueue* queue = nullptr;
  AgxReservation reservation;
  void cancel(AgxEventRouter& router) {
    if (queue != nullptr) queue->cancel(router, reservation);
    queue = nullptr;
  }
};

// Reserve, waiting for room. Busy is the only answer worth waiting on.
[[nodiscard]] Status reserve(AgxWorkQueue& queue, IAgxSubmitHost& host, uint32_t ring_entries, HeldReservation* out) {
  for (;;) {
    const Status status = queue.reserve(host.router(), 1, &out->reservation, ring_entries);
    if (status == Status::Ok) {
      out->queue = &queue;
      return Status::Ok;
    }
    if (status != Status::Busy) [[unlikely]] return status;
    const Status waited = host.wait_for_progress();
    if (waited != Status::Ok) [[unlikely]] return waited;
  }
}

// The resolved timestamps of a (start handle, start offset, end handle, end offset) quadruple.
[[nodiscard]] Status resolve_timestamps(IAgxSubmitHost& host, const uint32_t (&ts)[4], AgxSubmitWork& work, AgxUserTimestamps* out) {
  *out = AgxUserTimestamps();
  uint64_t* const targets[2] = {&out->start, &out->end};
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t handle = ts[2 * i], offset = ts[2 * i + 1];
    if (handle == 0) continue;   // 17.4: a handle of 0 skips
    SharedPointer<AgxTimestampObject> keep;
    const Status status = host.timestamp(handle, offset, targets[i], &keep);
    if (status != Status::Ok) [[unlikely]] return status;
    if (!work.timestamps.push_back(util::move(keep))) [[unlikely]] return Status::OutOfMemory;
  }
  return Status::Ok;
}

// The user barriers of a command (10.10): one Barrier per subqueue whose barrier index names something to wait for, in the GPU read-only
// heap, written once the command's completion value is known.
struct UserBarriers {
  AgxBarrierWait waits[submit::kSubqueues];
  uint64_t gpu[submit::kSubqueues] = {};
  uint32_t count = 0;
};

[[nodiscard]] Status prepare_barriers(AgxGpu& gpu, const AgxSubmitEvents& events, const AgxCommandHeader& header, AgxSubmitWork& work, UserBarriers* out) {
  *out = UserBarriers();
  const fw::Combination c = combination_of(gpu.layout());
  for (uint32_t subqueue = 0; subqueue < submit::kSubqueues; ++subqueue) {
    bool wait = false;
    AgxBarrierWait w;
    Status status = events.resolve(subqueue, header.barrier(subqueue), &wait, &w);
    if (status != Status::Ok) [[unlikely]] return status;
    if (!wait) continue;
    AgxAllocation barrier;
    status = gpu.space().allocate(AgxKernelHeap::GpuReadOnly, W::Barrier::kLayout.bytes(c), AgxHeap::kGranule, &barrier);
    if (status != Status::Ok) [[unlikely]] return status;
    if (!work.barriers.push_back(barrier)) [[unlikely]] {
      (void)gpu.space().free(AgxKernelHeap::GpuReadOnly, barrier.gpu);
      return Status::OutOfMemory;
    }
    out->waits[out->count] = w;
    out->gpu[out->count] = barrier.gpu;
    ++out->count;
  }
  return Status::Ok;
}

[[nodiscard]] Status write_barriers(AgxGpu& gpu, const UserBarriers& barriers, uint32_t stamp_self) {
  const fw::Combination c = combination_of(gpu.layout());
  for (uint32_t i = 0; i < barriers.count; ++i) {
    AgxFwView view(gpu.space().cpu_view(AgxKernelHeap::GpuReadOnly, barriers.gpu[i], W::Barrier::kLayout.bytes(c)), W::Barrier::kLayout, c);
    const Status status = agx_write_user_barrier(view, barriers.waits[i], stamp_self);
    if (status != Status::Ok || !view.ok()) [[unlikely]] return status != Status::Ok ? status : Status::Invalid;
  }
  return Status::Ok;
}

struct Builder {
  AgxGpu& gpu;
  AgxUserQueue& queue;
  IAgxSubmitHost& host;
  AgxSubmitWork& work;
  AgxSubmitEvents& events;
  fw::Combination combination;
  uint32_t queued = 0;   // completions queued

  [[nodiscard]] Status render(const AgxSubmitEntry& entry);
  [[nodiscard]] Status compute(const AgxSubmitEntry& entry);
};

Status Builder::render(const AgxSubmitEntry& entry) {
  const ChipConfig& chip = gpu.chip();
  const AgxRenderCommand command = agx_decode_render_command(entry.payload);
  AgxTileInfo info;
  Status status = agx_validate_render_command(command, gpu.identity().clusters, gpu.layout().gpu == GpuLayout::G14X, &info);
  if (status != Status::Ok) [[unlikely]] return status;

  // 10.14 step 1: the tiler heap's binding, waiting for a buffer-manager slot when all are held.
  AgxRenderBinding binding;
  for (;;) {
    status = queue.heap().prepare_render(info.min_tvb_blocks, &binding);
    if (status != Status::Busy) break;
    status = host.wait_for_progress();
    if (status != Status::Ok) [[unlikely]] return status;
  }
  if (status != Status::Ok) [[unlikely]] return status;
  ++work.heap_renders;

  UniquePointer<AgxScene> scene = UniquePointer<AgxScene>::make(work.allocator, gpu.space(), queue.user_vm().vm(), combination);
  UniquePointer<AgxRenderJob> job = UniquePointer<AgxRenderJob>::make(work.allocator, gpu.space(), combination);
  if (!scene || !job) [[unlikely]] return Status::OutOfMemory;
  status = scene->create(queue.heap(), info);
  if (status != Status::Ok) [[unlikely]] return status;
  AgxScene* scene_ptr = scene.get();
  if (!work.scenes.push_back(util::move(scene))) [[unlikely]] {
    scene_ptr->release();
    return Status::OutOfMemory;
  }

  AgxRenderInputs in;
  in.command = &command;
  in.tiling = &info;
  in.chip = &chip;
  in.heap = &queue.heap();
  in.scene = scene_ptr;
  in.binding = binding;
  AgxAttachments vertex_attachments, fragment_attachments;
  if (!entry.vertex_attachments.empty()) {
    status = agx_decode_attachments(entry.vertex_attachments, &vertex_attachments);
    if (status != Status::Ok) [[unlikely]] return status;
    in.vertex_attachments = &vertex_attachments;
  }
  if (!entry.fragment_attachments.empty()) {
    status = agx_decode_attachments(entry.fragment_attachments, &fragment_attachments);
    if (status != Status::Ok) [[unlikely]] return status;
    in.fragment_attachments = &fragment_attachments;
  }
  status = resolve_timestamps(host, command.ts_vertex, work, &in.vertex_timestamps);
  if (status == Status::Ok) status = resolve_timestamps(host, command.ts_fragment, work, &in.fragment_timestamps);
  if (status != Status::Ok) [[unlikely]] return status;

  UserBarriers barriers;
  status = prepare_barriers(gpu, events, entry.header, work, &barriers);
  if (status != Status::Ok) [[unlikely]] return status;

  // The vertex work queue takes the user barriers, the InitBuffer (when the heap needs one) and RunVertex; the fragment work queue the
  // render's own Barrier and RunFragment.
  HeldReservation rv, rf;
  status = reserve(queue.work_queue(wq::kPipeVertex), host, barriers.count + (binding.init_buffer ? 1u : 0u) + 1u, &rv);
  if (status == Status::Ok) status = reserve(queue.work_queue(wq::kPipeFragment), host, 2, &rf);
  if (status != Status::Ok) [[unlikely]] {
    rv.cancel(host.router());
    return status;
  }
  AgxWorkQueue& vertex = queue.work_queue(wq::kPipeVertex);
  AgxWorkQueue& fragment = queue.work_queue(wq::kPipeFragment);
  in.vertex_event = agx_event_info(rv.reservation, 0, vertex.queue_info_gpu());
  in.fragment_event = agx_event_info(rf.reservation, 0, fragment.queue_info_gpu());
  in.queue_id = queue.id();
  in.usc_exec_base = queue.usc_exec_base();
  in.vm_slot = queue.user_vm().vm().context();
  in.notifier_gpu = queue.context().notifier_gpu();
  in.notifier_buf_gpu = queue.context().notifier_buf_gpu();
  in.vertex_stats_gpu = gpu.init_data().object_gpu(static_cast<uint32_t>(init::Object::stats_vtx)) + I::GpuGlobalStatsVtx::stats.at(combination);
  in.fragment_stats_gpu = gpu.init_data().object_gpu(static_cast<uint32_t>(init::Object::stats_frag)) + I::GpuGlobalStatsFrag::stats.at(combination);
  in.counter = queue.context().take_counter(2);
  in.flush_stamps = entry.last_of_kind;
  in.core_masks[0] = gpu.identity().core_masks[0];
  in.core_masks[1] = gpu.identity().core_masks[1];

  status = job->build(in);
  if (status == Status::Ok) status = write_barriers(gpu, barriers, in.vertex_event.completion());
  AgxRenderJob* job_ptr = job.get();
  if (status == Status::Ok && !work.renders.push_back(util::move(job))) [[unlikely]] status = Status::OutOfMemory;
  if (status != Status::Ok) [[unlikely]] {
    if (job) job->release();   // not listed: release it here (a listed job is released with the submit)
    rv.cancel(host.router());
    rf.cancel(host.router());
    return status;
  }

  AgxQueuedCommand vq = job_ptr->vertex_queued(work.cookie, ArrayView<const uint64_t>(barriers.gpu, barriers.count));
  AgxQueuedCommand fq = job_ptr->fragment_queued(work.cookie);
  vq.value = rv.reservation.value(0);
  fq.value = rf.reservation.value(0);
  // 10.10: fragment, then vertex.
  status = fragment.submit(rf.reservation, ArrayView<const AgxQueuedCommand>(&fq, 1), gpu.pipe(queue.firmware_priority(), wq::kPipeFragment), gpu);
  if (status != Status::Ok) [[unlikely]] {
    rv.cancel(host.router());
    rf.cancel(host.router());
    return status;
  }
  rf.queue = nullptr;
  ++queued;   // the fragment pass will complete (or be failed) through the work queue from here on
  status = vertex.submit(rv.reservation, ArrayView<const AgxQueuedCommand>(&vq, 1), gpu.pipe(queue.firmware_priority(), wq::kPipeVertex), gpu);
  if (status != Status::Ok) [[unlikely]] {
    rv.cancel(host.router());
    // The fragment pass waits for a vertex pass that never runs: the queue's error recovery (timeout, 14.2) fails it.
    return status;
  }
  rv.queue = nullptr;
  ++queued;
  queue.heap().render_queued();
  return events.push(submit::kSubqueueRender, AgxBarrierWait{in.fragment_event.fw_stamp_gpu, in.fragment_event.completion(), in.fragment_event.slot});
}

Status Builder::compute(const AgxSubmitEntry& entry) {
  const AgxComputeCommand command = agx_decode_compute_command(entry.payload);
  Status status = agx_validate_compute_command(command);
  if (status != Status::Ok) [[unlikely]] return status;
  UniquePointer<AgxComputeJob> job = UniquePointer<AgxComputeJob>::make(work.allocator, gpu.space(), queue.user_vm().vm(), combination);
  if (!job) [[unlikely]] return Status::OutOfMemory;

  AgxComputeInputs in;
  in.command = &command;
  AgxAttachments attachments;
  if (!entry.compute_attachments.empty()) {
    status = agx_decode_attachments(entry.compute_attachments, &attachments);
    if (status != Status::Ok) [[unlikely]] return status;
    in.attachments = &attachments;
  }
  const uint32_t ts[4] = {command.ts_start_handle, command.ts_start_offset, command.ts_end_handle, command.ts_end_offset};
  status = resolve_timestamps(host, ts, work, &in.user_timestamps);
  if (status != Status::Ok) [[unlikely]] return status;
  UserBarriers barriers;
  status = prepare_barriers(gpu, events, entry.header, work, &barriers);
  if (status != Status::Ok) [[unlikely]] return status;

  HeldReservation rc;
  AgxWorkQueue& compute = queue.work_queue(wq::kPipeCompute);
  status = reserve(compute, host, barriers.count + 1, &rc);
  if (status != Status::Ok) [[unlikely]] return status;
  in.event = agx_event_info(rc.reservation, 0, compute.queue_info_gpu());
  in.queue_id = queue.id();
  in.usc_exec_base = queue.usc_exec_base();
  in.vm_slot = queue.user_vm().vm().context();
  in.notifier_gpu = queue.context().notifier_gpu();
  in.notifier_buf_gpu = queue.context().notifier_buf_gpu();
  in.stats_gpu = gpu.init_data().object_gpu(static_cast<uint32_t>(init::Object::stats_comp));
  in.counter = queue.context().take_counter(1);
  in.flush_stamps = entry.last_of_kind;
  in.compute_preempt1_size = gpu.chip().compute_preempt1_size;

  status = job->build(in);
  if (status == Status::Ok) status = write_barriers(gpu, barriers, in.event.completion());
  AgxComputeJob* job_ptr = job.get();
  if (status == Status::Ok && !work.computes.push_back(util::move(job))) [[unlikely]] status = Status::OutOfMemory;
  if (status != Status::Ok) [[unlikely]] {
    if (job) job->release();
    rc.cancel(host.router());
    return status;
  }
  AgxQueuedCommand cq;
  cq.gpu = job_ptr->command_gpu();
  cq.value = rc.reservation.value(0);
  cq.cookie = work.cookie;
  for (uint32_t i = 0; i < barriers.count; ++i) cq.prefix[cq.prefix_count++] = barriers.gpu[i];
  status = compute.submit(rc.reservation, ArrayView<const AgxQueuedCommand>(&cq, 1), gpu.pipe(queue.firmware_priority(), wq::kPipeCompute), gpu);
  if (status != Status::Ok) [[unlikely]] {
    rc.cancel(host.router());
    return status;
  }
  rc.queue = nullptr;
  ++queued;
  return events.push(submit::kSubqueueCompute, AgxBarrierWait{in.event.fw_stamp_gpu, in.event.completion(), in.event.slot});
}

}  // namespace

Status agx_build_submit(AgxGpu& gpu, AgxUserQueue& queue, const AgxSubmitPlan& plan, IAgxSubmitHost& host, AgxSubmitWork& work, uint32_t* queued_completions) {
  *queued_completions = 0;
  if (plan.count() == 0) [[unlikely]] return Status::Invalid;
  if (!gpu.running()) [[unlikely]] return Status::NoDevice;
  // Before the next kernel allocation: the lazily destroyed contexts, then the object-cache flush (10.10).
  Status status = gpu.before_kernel_allocation();
  if (status != Status::Ok) [[unlikely]] return status;

  // The VM's context, waiting for one when every context has work.
  for (;;) {
    status = host.contexts().acquire(queue.user_vm());
    if (status != Status::Busy) break;
    status = host.wait_for_progress();
    if (status != Status::Ok) [[unlikely]] return status;
  }
  if (status != Status::Ok) [[unlikely]] return status;
  work.context_held = true;

  AgxBarrierWait previous[submit::kSubqueues];
  const bool has_render = queue.previous(submit::kSubqueueRender, &previous[0]);
  const bool has_compute = queue.previous(submit::kSubqueueCompute, &previous[1]);
  AgxSubmitEvents events(has_render ? &previous[0] : nullptr, has_compute ? &previous[1] : nullptr);

  // 10.10: the Threshold grows as the submit starts; Globals pending_submissions and KICKFW before it runs.
  queue.context().add_threshold(plan.completions());
  status = host.kick();
  if (status != Status::Ok) [[unlikely]] return status;
  work.kicked = true;

  Builder builder{gpu, queue, host, work, events, combination_of(gpu.layout())};
  for (uint32_t i = 0; i < plan.count() && status == Status::Ok; ++i) {
    const AgxSubmitEntry& entry = plan[i];
    status = entry.header.type == submit::kRender ? builder.render(entry) : builder.compute(entry);
  }
  *queued_completions = builder.queued;
  return status;
}

void agx_release_submit(AgxGpu& gpu, AgxContextTable& contexts, AgxSubmitWork& work) {
  // The objects live in the firmware heaps; once the address space is gone (the GPU was stopped) they went with it.
  if (gpu.has_space()) {
    for (UniquePointer<AgxRenderJob>& job : work.renders) job->release();
    for (UniquePointer<AgxScene>& scene : work.scenes) scene->release();
    for (UniquePointer<AgxComputeJob>& job : work.computes) job->release();
    for (const AgxAllocation& barrier : work.barriers) (void)gpu.space().free(AgxKernelHeap::GpuReadOnly, barrier.gpu);
  }
  work.renders.clear();
  work.scenes.clear();
  work.computes.clear();
  work.barriers.clear();
  if (work.queue) {
    for (; work.heap_renders > 0; --work.heap_renders) work.queue->heap().render_retired();
    if (work.context_held) contexts.release(work.queue->user_vm());
  }
  work.context_held = false;
  work.timestamps.clear();
}

}  // namespace hardware::agx
