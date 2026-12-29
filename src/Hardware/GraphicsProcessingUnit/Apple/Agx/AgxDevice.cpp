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

#include "AgxDevice.hpp"
#include "AgxChip.hpp"

namespace hardware::agx {

namespace I = fw::initdata;

// --- The submit host

struct AgxDevice::Host final : IAgxSubmitHost {
  AgxDevice& device;
  AgxFile& file;
  uint64_t deadline;
  Host(AgxDevice& d, AgxFile& f) : device(d), file(f), deadline(d.gpu_.time().now_us() + kProgressTimeoutUs) {}

  Status wait_for_progress() override {
    if (device.refused()) [[unlikely]] return Status::NoDevice;
    if (device.gpu_.time().now_us() >= deadline) [[unlikely]] return Status::TimedOut;
    device.gpu_.service();   // the dispatcher's work, on a platform without a thread for it
    device.reap_works();
    device.gpu_.time().delay_us(100);
    return Status::Ok;
  }
  Status timestamp(uint32_t handle, uint32_t offset, uint64_t* address, SharedPointer<AgxTimestampObject>* keep) override {
    return file.timestamp(handle, offset, address, keep);
  }
  AgxEventRouter& router() override { return *device.router_; }
  AgxContextTable& contexts() override { return device.contexts_; }
  Status kick() override { return device.kick(); }
};

// --- AgxDevice

AgxDevice::AgxDevice(allocators::IAllocator& allocator, AgxGpu& gpu, IAgxCounter& counter, IAgxGpuListener* log_listener)
    : allocator_(allocator), gpu_(gpu), counter_(counter), log_listener_(log_listener), contexts_(gpu), works_(allocator), closing_(allocator) {}

Status AgxDevice::attach(const AgxPowerConfig& power) {
  if (attached()) [[unlikely]] return Status::Busy;
  if (!gpu_.running()) [[unlikely]] return Status::Invalid;
  uint64_t max_hz = 0;
  for (uint32_t i = 0; i < power.perf_state_count && i < kMaxPerfStates; ++i) max_hz = power.perf_states[i].freq_hz > max_hz ? power.perf_states[i].freq_hz : max_hz;
  params_ = agx_params_global(gpu_.identity(), chip_info(gpu_.chip().soc).chip_id, max_hz, gpu_.fault_control());
  router_.emplace(gpu_.event_slots());
  handler_.emplace(static_cast<IAgxRecoveryHost&>(*this), *router_, &manager_, gpu_.time(), gpu_.layout());
  __atomic_store_n(&attached_, true, __ATOMIC_RELEASE);
  return Status::Ok;
}

void AgxDevice::detach() {
  if (!attached()) return;
  // The work in flight finishes (or the firmware fails it), then whatever is left is failed with ENODEV: the stop that follows halts the
  // firmware, and the memory freed here stays mapped until then (kernel-heap chunks are never unmapped while the firmware runs).
  const uint64_t start = gpu_.time().now_us();
  while (submits_in_flight() != 0 && gpu_.running() && gpu_.time().now_us() - start < kDetachTimeoutUs) {
    gpu_.service();
    reap_works();
    gpu_.time().delay_us(100);
  }
  router_->fail_all(Status::NoDevice, tracker_);
  reap_works();
  List<SharedPointer<AgxUserQueue>> closing(allocator_);
  {
    kernel::ScopedMutex guard(closing_lock_);
    (void)closing.swap(closing_);
  }
  for (SharedPointer<AgxUserQueue>& queue : closing) (void)queue->teardown();
  closing.clear();
  {
    // The lists' storage goes too, so a detached device holds no memory.
    List<UniquePointer<AgxSubmitWork>> no_works(allocator_);
    kernel::ScopedMutex guard(works_lock_);
    (void)works_.swap(no_works);
  }
  __atomic_store_n(&attached_, false, __ATOMIC_RELEASE);
  handler_.reset();
  router_.reset();
}

bool AgxDevice::refused() const {
  return !attached() || gpu_.has_crashed() || !gpu_.running() || (handler_.has_value() && handler_->refused());
}

void AgxDevice::event(const AgxEventMessage& message) {
  if (!attached()) [[unlikely]] {
    __atomic_fetch_add(&event_errors_, 1, __ATOMIC_RELAXED);
    return;
  }
  if (handler_->handle(message, tracker_) != Status::Ok) [[unlikely]] __atomic_fetch_add(&event_errors_, 1, __ATOMIC_RELAXED);
  reap_works();
}

void AgxDevice::log(AgxLogSource source, AgxLogLevel level, StringView context, StringView text) {
  if (log_listener_ != nullptr) log_listener_->log(source, level, context, text);
}

void AgxDevice::crashed(ConstByteView crash_log) {
  if (attached()) handler_->crashed(tracker_);   // 14.3: everything pending fails with ENODEV
  if (log_listener_ != nullptr) log_listener_->crashed(crash_log);
}

void AgxDevice::finished(uint64_t submit_id, Status error) {
  kernel::ScopedMutex guard(works_lock_);
  for (UniquePointer<AgxSubmitWork>& work : works_) {
    if (work->id != submit_id) continue;
    work->fence->signal(error);
    work->done = true;
    return;
  }
}

Status AgxDevice::kick() {
  {
    kernel::ScopedMutex guard(kick_lock_);
    AgxFwView globals = gpu_.init_data().globals();
    const uint32_t pending = globals.load32(I::Globals::pending_submissions);
    globals.store32(I::Globals::pending_submissions, pending + 1);
    if (!globals.ok()) [[unlikely]] return Status::Invalid;
  }
  return gpu_.ring_doorbell(fwmsg::kDoorbellKickFirmware);
}

void AgxDevice::unkick() {
  if (!gpu_.has_space()) return;
  kernel::ScopedMutex guard(kick_lock_);
  AgxFwView globals = gpu_.init_data().globals();
  const uint32_t pending = globals.load32(I::Globals::pending_submissions);
  if (pending != 0) globals.store32(I::Globals::pending_submissions, pending - 1);
}

void AgxDevice::reap_works() {
  List<UniquePointer<AgxSubmitWork>> done(allocator_);
  {
    kernel::ScopedMutex guard(works_lock_);
    for (uint64_t i = works_.count(); i-- > 0;) {
      if (!works_[i]->done) continue;
      if (!done.push_back(util::move(works_[i]))) [[unlikely]] break;   // the rest waits for the next reap
      (void)works_.remove_at(i);
    }
  }
  for (UniquePointer<AgxSubmitWork>& work : done) {
    agx_release_submit(gpu_, contexts_, *work);
    if (work->kicked) unkick();   // 10.10: once the submit's commands have been cleaned up
  }
}

void AgxDevice::reap() {
  kernel::ScopedMutex reaping(reap_lock_);
  reap_works();
  // Queues no submit holds any more (only the closing list does).
  List<SharedPointer<AgxUserQueue>> ready(allocator_);
  {
    kernel::ScopedMutex guard(closing_lock_);
    for (uint64_t i = closing_.count(); i-- > 0;) {
      if (closing_[i].use_count() != 1) continue;
      if (!ready.push_back(util::move(closing_[i]))) [[unlikely]] break;
      (void)closing_.remove_at(i);
    }
  }
  for (SharedPointer<AgxUserQueue>& queue : ready) {
    if (queue->teardown() == Status::Ok) continue;
    // The firmware did not confirm the context's destruction: keep the memory for the next attempt.
    kernel::ScopedMutex guard(closing_lock_);
    if (!closing_.push_back(util::move(queue))) [[unlikely]] {
      // No room to keep it: it is freed by its destructor. Only reachable when memory runs out at the same time.
    }
  }
}

uint32_t AgxDevice::submits_in_flight() const {
  kernel::ScopedMutex guard(works_lock_);
  return static_cast<uint32_t>(works_.count());
}

uint32_t AgxDevice::closing_queues() const {
  kernel::ScopedMutex guard(closing_lock_);
  return static_cast<uint32_t>(closing_.count());
}

void AgxDevice::queue_closed(SharedPointer<AgxUserQueue>&& queue) {
  if (!queue) return;
  {
    kernel::ScopedMutex guard(closing_lock_);
    if (closing_.push_back(util::move(queue))) return;
  }
  // No room in the list: tear it down now (it may still be used by submits, which keep it alive).
  if (queue.use_count() == 1) (void)queue->teardown();
}

Status AgxDevice::submit(AgxFile& file, const SharedPointer<AgxUserQueue>& queue, ConstByteView cmdbuf, ArrayView<const AgxSync> in_syncs,
                         ArrayView<const AgxSync> out_syncs) {
  if (refused()) [[unlikely]] return Status::NoDevice;
  reap();
  UniquePointer<AgxSubmitPlan> plan = UniquePointer<AgxSubmitPlan>::make(allocator_);
  if (!plan) [[unlikely]] return Status::OutOfMemory;
  AgxSubmitLimits limits;
  limits.chip_clusters = gpu_.identity().clusters;
  limits.g14x = gpu_.layout().gpu == GpuLayout::G14X;
  Status status = agx_parse_submit(cmdbuf, limits, plan.get());
  if (status != Status::Ok) [[unlikely]] return status;

  // 10.8: in-syncs (one wait per timeline object), then the out-syncs checked before anything runs.
  List<AgxFenceRef> waits(allocator_);
  for (uint64_t i = 0; i < in_syncs.size(); ++i) {
    const AgxSync& sync = in_syncs[i];
    if (sync.sync_type == uapi::kSyncTimeline) {
      for (uint64_t j = 0; j < i; ++j) {
        if (in_syncs[j].sync_type == uapi::kSyncTimeline && in_syncs[j].handle == sync.handle) [[unlikely]] return Status::Invalid;
      }
    }
    status = file.syncs_.wait_fences(sync.handle, sync.sync_type, sync.timeline_value, waits);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  for (const AgxSync& sync : out_syncs) {
    status = file.syncs_.check_attach(sync.handle, sync.sync_type, sync.timeline_value);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  for (AgxFenceRef& fence : waits) {
    status = fence->wait(kInSyncTimeoutUs);
    if (status != Status::Ok) [[unlikely]] return status;
    if (fence->error() != Status::Ok) [[unlikely]] return Status::Canceled;   // what it depends on failed: it is not run
  }
  waits.clear();

  UniquePointer<AgxSubmitWork> owned = UniquePointer<AgxSubmitWork>::make(allocator_, allocator_);
  if (!owned) [[unlikely]] return Status::OutOfMemory;
  owned->fence = AgxFenceRef::make(allocator_);
  if (!owned->fence) [[unlikely]] return Status::OutOfMemory;
  owned->queue = queue;
  Host host(*this, file);
  uint64_t cookie = 0;
  {
    kernel::ScopedMutex guard(works_lock_);
    owned->id = next_submit_++;
  }
  for (;;) {
    status = tracker_.open(owned->id, plan->completions(), &cookie);
    if (status != Status::Busy) break;
    status = host.wait_for_progress();
    if (status != Status::Ok) [[unlikely]] return status;
  }
  if (status != Status::Ok) [[unlikely]] return status;
  owned->cookie = cookie;
  AgxSubmitWork* work = owned.get();
  const AgxFenceRef fence = owned->fence;
  {
    kernel::ScopedMutex guard(works_lock_);
    if (!works_.push_back(util::move(owned))) [[unlikely]] {
      tracker_.abandon(cookie, plan->completions(), Status::OutOfMemory);
      return Status::OutOfMemory;
    }
  }

  uint32_t queued = 0;
  {
    kernel::ScopedMutex building(queue->submit_lock());
    status = agx_build_submit(gpu_, *queue, *plan, host, *work, &queued);
  }
  // `work` may be reaped from here on (once its fence signals); only the fence is used below.
  if (status != Status::Ok) [[unlikely]] tracker_.abandon(cookie, plan->completions() - queued, status);
  if (status == Status::Ok || queued != 0) {
    // The out-syncs follow the commands that were queued (a partly queued submit signals them with its error when those finish).
    for (const AgxSync& sync : out_syncs) {
      const Status attached = file.syncs_.attach(sync.handle, sync.sync_type, sync.timeline_value, fence);
      if (attached != Status::Ok && status == Status::Ok) [[unlikely]] status = attached;
    }
  }
  reap_works();
  return status;
}

// --- AgxFile

AgxFile::AgxFile(AgxDevice& device)
    : device_(device), allocator_(device.allocator_), vms_(allocator_), gems_(allocator_), objects_(allocator_), queues_(allocator_), syncs_(allocator_) {}

AgxFile::~AgxFile() {
  {
    kernel::ScopedMutex guard(lock_);
    for (SharedPointer<AgxUserQueue>& queue : queues_.slots()) device_.queue_closed(util::move(queue));
    queues_.slots().clear();
    objects_.slots().clear();
    vms_.slots().clear();
    gems_.slots().clear();
  }
  device_.reap();
}

Status AgxFile::ioctl(uint32_t number, ByteView argument, IAgxUserMemory& user) {
  if (argument.size() != uapi::ioctl_bytes(number)) [[unlikely]] return Status::Invalid;
  switch (number) {
    case uapi::kGetParams: return get_params(argument, user);
    case uapi::kGetTime: return get_time(argument);
    case uapi::kVmCreate: return vm_create(argument);
    case uapi::kVmDestroy: return vm_destroy(argument);
    case uapi::kVmBind: return vm_bind(argument, user);
    case uapi::kGemCreate: return gem_create(argument);
    case uapi::kGemMmapOffset: return gem_mmap_offset(argument);
    case uapi::kGemBindObject: return gem_bind_object(argument);
    case uapi::kQueueCreate: return queue_create(argument);
    case uapi::kQueueDestroy: return queue_destroy(argument);
    case uapi::kSubmit: return submit(argument, user);
    default: return Status::Invalid;
  }
}

Status AgxFile::get_params(ByteView block, IAgxUserMemory& user) {
  AgxGetParamsArgs args;
  Status status = agx_decode_get_params(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  uint8_t bytes[uapi::kParamsGlobalBytes] = {};
  agx_encode_params_global(device_.params(), ByteView(bytes, sizeof(bytes)));
  // The kernel writes at most `size` bytes: an older, shorter block gets its prefix (17.1).
  const uint64_t n = args.size < sizeof(bytes) ? args.size : sizeof(bytes);
  if (n == 0) return Status::Ok;
  return user.write(args.pointer, ConstByteView(bytes, n));
}

Status AgxFile::get_time(ByteView block) {
  AgxGetTimeArgs args;
  Status status = agx_decode_get_time(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  args.gpu_timestamp = agx_ticks_to_ns(device_.counter().ticks());
  return agx_encode_get_time(args, block);
}

Status AgxFile::vm_create(ByteView block) {
  AgxVmCreateArgs args;
  Status status = agx_decode_vm_create(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  if (device_.refused()) [[unlikely]] return Status::NoDevice;
  kernel::ScopedMutex guard(lock_);
  const uint32_t handle = vms_.next_handle();
  SharedPointer<AgxUserVm> vm = SharedPointer<AgxUserVm>::make(allocator_, allocator_, device_.gpu(), device_.contexts(), handle);
  if (!vm) [[unlikely]] return Status::OutOfMemory;
  status = vm->create(args.kernel_start, args.kernel_end);
  if (status != Status::Ok) [[unlikely]] return status;
  uint32_t added = 0;
  status = vms_.add(vm, &added);
  if (status != Status::Ok) [[unlikely]] return status;
  args.vm_id = added;
  return agx_encode_vm_create(args, block);
}

Status AgxFile::vm_destroy(ByteView block) {
  AgxIdArgs args;
  Status status = agx_decode_id(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  SharedPointer<AgxUserVm> vm;
  {
    kernel::ScopedMutex guard(lock_);
    vm = vms_.take(args.id);
  }
  if (!vm) [[unlikely]] return Status::NotFound;
  return Status::Ok;   // the VM goes when the queues and submits that use it are done (they hold references)
}

namespace {

// One element of a VM_BIND array at `address` (`stride` bytes): the first 32 bytes decoded, the rest read in pieces and checked to be zero.
[[nodiscard]] Status read_bind_op(IAgxUserMemory& user, uint64_t address, uint32_t stride, AgxBindOp* op) {
  uint8_t head[uapi::kBindOpBytes] = {};
  const uint32_t first = stride < uapi::kBindOpBytes ? stride : uapi::kBindOpBytes;
  Status status = user.read(address, ByteView(head, first));
  if (status != Status::Ok) [[unlikely]] return status;
  status = agx_decode_bind_op(ConstByteView(head, first), op);
  if (status != Status::Ok) [[unlikely]] return status;
  uint8_t tail[256];
  for (uint64_t done = first; done < stride;) {
    const uint64_t piece = stride - done < sizeof(tail) ? stride - done : sizeof(tail);
    status = user.read(address + done, ByteView(tail, piece));
    if (status != Status::Ok) [[unlikely]] return status;
    for (uint64_t i = 0; i < piece; ++i) {
      if (tail[i] != 0) [[unlikely]] return Status::Invalid;
    }
    done += piece;
  }
  return Status::Ok;
}

}  // namespace

Status AgxFile::vm_bind(ByteView block, IAgxUserMemory& user) {
  AgxVmBindArgs args;
  Status status = agx_decode_vm_bind(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  SharedPointer<AgxUserVm> vm;
  {
    kernel::ScopedMutex guard(lock_);
    vm = vms_.get(args.vm_id);
  }
  if (!vm) [[unlikely]] return Status::NotFound;
  if (args.num_binds != 0 && (uint64_t{args.num_binds} * args.stride > UINT64_MAX - args.userptr)) [[unlikely]] return Status::Invalid;
  for (uint32_t i = 0; i < args.num_binds; ++i) {
    AgxBindOp op;
    status = read_bind_op(user, args.userptr + uint64_t{i} * args.stride, args.stride, &op);
    if (status != Status::Ok) [[unlikely]] return status;
    SharedPointer<AgxGemObject> gem;
    if ((op.flags & vm::kBindUnbind) == 0) {
      kernel::ScopedMutex guard(lock_);
      gem = gems_.get(op.handle);
      if (!gem) [[unlikely]] return Status::NotFound;
    }
    status = vm->bind(op, gem);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  return Status::Ok;
}

Status AgxFile::gem_create(ByteView block) {
  AgxGemCreateArgs args;
  Status status = agx_decode_gem_create(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  kernel::ScopedMutex guard(lock_);
  if (args.vm_id != 0 && !vms_.get(args.vm_id)) [[unlikely]] return Status::NotFound;
  if ((args.flags & uapi::kGemVmPrivate) != 0 && args.vm_id == 0) [[unlikely]] return Status::NotFound;   // a private object names its VM
  SharedPointer<AgxGemObject> gem = SharedPointer<AgxGemObject>::make(allocator_, allocator_);
  if (!gem) [[unlikely]] return Status::OutOfMemory;
  status = gem->create(args.size, args.flags, args.vm_id);
  if (status != Status::Ok) [[unlikely]] return status;
  status = gems_.add(gem, &args.handle);
  if (status != Status::Ok) [[unlikely]] return status;
  if (uint64_t{args.handle} >= (uint64_t{1} << (64 - kMmapShift))) [[unlikely]] {
    (void)gems_.take(args.handle);
    return Status::OutOfMemory;
  }
  return agx_encode_gem_create(args, block);
}

Status AgxFile::gem_mmap_offset(ByteView block) {
  AgxGemMmapOffsetArgs args;
  Status status = agx_decode_gem_mmap_offset(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  {
    kernel::ScopedMutex guard(lock_);
    if (!gems_.get(args.handle)) [[unlikely]] return Status::NotFound;
  }
  args.offset = uint64_t{args.handle} << kMmapShift;
  return agx_encode_gem_mmap_offset(args, block);
}

Status AgxFile::gem_bind_object(ByteView block) {
  AgxGemBindObjectArgs args;
  Status status = agx_decode_gem_bind_object(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  if (device_.refused()) [[unlikely]] return Status::NoDevice;
  kernel::ScopedMutex guard(lock_);
  if (args.op == uapi::kBindObjectUnbind) {
    // Commands in flight keep the object (and its firmware mapping) until they finish.
    return objects_.take(args.object_handle) ? Status::Ok : Status::NotFound;
  }
  SharedPointer<AgxGemObject> gem = gems_.get(args.handle);
  if (!gem) [[unlikely]] return Status::NotFound;
  SharedPointer<AgxTimestampObject> object = SharedPointer<AgxTimestampObject>::make(allocator_, device_.gpu().space(), gem);
  if (!object) [[unlikely]] return Status::OutOfMemory;
  status = object->map(args.offset, args.range);
  if (status != Status::Ok) [[unlikely]] return status;
  status = objects_.add(object, &args.object_handle);
  if (status != Status::Ok) [[unlikely]] return status;
  return agx_encode_gem_bind_object(args, block);
}

Status AgxFile::queue_create(ByteView block) {
  AgxQueueCreateArgs args;
  Status status = agx_decode_queue_create(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  if (device_.refused()) [[unlikely]] return Status::NoDevice;
  SharedPointer<AgxUserVm> vm;
  {
    kernel::ScopedMutex guard(lock_);
    vm = vms_.get(args.vm_id);
  }
  if (!vm) [[unlikely]] return Status::NotFound;
  // The queue's firmware objects are kernel allocations: the lazily destroyed contexts go first (10.10).
  status = device_.gpu().before_kernel_allocation();
  if (status != Status::Ok) [[unlikely]] return status;
  const uint32_t queue_id = __atomic_fetch_add(&device_.next_queue_id_, 1u, __ATOMIC_RELAXED);
  SharedPointer<AgxUserQueue> queue =
      SharedPointer<AgxUserQueue>::make(allocator_, allocator_, device_.gpu(), device_.buffer_manager(), vm, queue_id);
  if (!queue) [[unlikely]] return Status::OutOfMemory;
  status = queue->create(args.priority, args.usc_exec_base);
  if (status != Status::Ok) [[unlikely]] return status;
  {
    kernel::ScopedMutex guard(lock_);
    status = queues_.add(queue, &args.queue_id);
  }
  if (status != Status::Ok) [[unlikely]] {
    device_.queue_closed(util::move(queue));
    return status;
  }
  return agx_encode_queue_create(args, block);
}

Status AgxFile::queue_destroy(ByteView block) {
  AgxIdArgs args;
  Status status = agx_decode_id(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  SharedPointer<AgxUserQueue> queue;
  {
    kernel::ScopedMutex guard(lock_);
    queue = queues_.take(args.id);
  }
  if (!queue) [[unlikely]] return Status::NotFound;
  device_.queue_closed(util::move(queue));
  device_.reap();
  return Status::Ok;
}

Status AgxFile::submit(ByteView block, IAgxUserMemory& user) {
  AgxSubmitArgs args;
  Status status = agx_decode_submit(block, &args);
  if (status != Status::Ok) [[unlikely]] return status;
  SharedPointer<AgxUserQueue> queue;
  {
    kernel::ScopedMutex guard(lock_);
    queue = queues_.get(args.queue_id);
  }
  if (!queue) [[unlikely]] return Status::NotFound;
  if (device_.refused()) [[unlikely]] return Status::NoDevice;
  if (args.cmdbuf_size == 0) [[unlikely]] return Status::Invalid;   // an empty submit is not allowed (10.8)
  List<uint8_t> cmdbuf(allocator_);
  if (!cmdbuf.resize(args.cmdbuf_size)) [[unlikely]] return Status::OutOfMemory;
  status = user.read(args.cmdbuf, cmdbuf.view());
  if (status != Status::Ok) [[unlikely]] return status;
  const uint64_t sync_count = uint64_t{args.in_sync_count} + args.out_sync_count;
  List<AgxSync> syncs(allocator_);
  if (sync_count != 0) {
    if (sync_count > AgxSyncObjects::kMaxObjects) [[unlikely]] return Status::Invalid;
    List<uint8_t> raw(allocator_);
    if (!raw.resize(sync_count * uapi::kSyncBytes) || !syncs.resize(sync_count)) [[unlikely]] return Status::OutOfMemory;
    status = user.read(args.syncs, raw.view());
    if (status != Status::Ok) [[unlikely]] return status;
    for (uint64_t i = 0; i < sync_count; ++i) {
      status = agx_decode_sync(ConstByteView(raw.view()).subview(i * uapi::kSyncBytes, uapi::kSyncBytes), &syncs[i]);
      if (status != Status::Ok) [[unlikely]] return status;
    }
  }
  const ArrayView<const AgxSync> all(syncs.view());
  return device_.submit(*this, queue, ConstByteView(cmdbuf.view()), all.first(args.in_sync_count), all.subview(args.in_sync_count));
}

Status AgxFile::timestamp(uint32_t handle, uint32_t offset, uint64_t* address, SharedPointer<AgxTimestampObject>* keep) {
  *address = 0;
  SharedPointer<AgxTimestampObject> object;
  {
    kernel::ScopedMutex guard(lock_);
    object = objects_.get(handle);
  }
  if (!object) [[unlikely]] return Status::NotFound;
  const Status status = object->address_of(offset, address);
  if (status != Status::Ok) [[unlikely]] return status;
  *keep = util::move(object);
  return Status::Ok;
}

Status AgxFile::gem_close(uint32_t handle) {
  SharedPointer<AgxGemObject> gem;
  {
    kernel::ScopedMutex guard(lock_);
    gem = gems_.take(handle);
  }
  return gem ? Status::Ok : Status::NotFound;   // VMs and timestamp objects that use it keep it alive
}

Status AgxFile::mmap_lookup(uint64_t offset, SharedPointer<AgxGemObject>* object, uint64_t* within) const {
  *object = SharedPointer<AgxGemObject>();
  *within = 0;
  const uint64_t handle = offset >> kMmapShift, rest = offset & ((uint64_t{1} << kMmapShift) - 1);
  if (handle == 0 || handle > UINT32_MAX) [[unlikely]] return Status::NotFound;
  SharedPointer<AgxGemObject> gem;
  {
    kernel::ScopedMutex guard(lock_);
    gem = gems_.get(static_cast<uint32_t>(handle));
  }
  if (!gem) [[unlikely]] return Status::NotFound;
  if (rest >= gem->size() || (rest & (uapi::kPageBytes - 1)) != 0) [[unlikely]] return Status::Invalid;
  *object = util::move(gem);
  *within = rest;
  return Status::Ok;
}

Status AgxFile::export_check(uint32_t handle) const {
  kernel::ScopedMutex guard(lock_);
  const SharedPointer<AgxGemObject> gem = gems_.get(handle);
  if (!gem) [[unlikely]] return Status::NotFound;
  return gem->exportable() ? Status::Ok : Status::Invalid;
}

}  // namespace hardware::agx
