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

#include "GpuScheduler/GpuThread.hpp"
#include "Kernel/Dxgkrnl/DxgKernel.hpp"
#include "Kernel/Dxgkrnl/KernelClients.hpp"
#include "Kernel/Dxgkrnl/CommandStream.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace dxgk {

namespace {
Kernel* g_system_kernel = nullptr;
constexpr uint32_t kMaxAllocationList = 1024;
}

// What a process's handles name. Each record says which device it was made on, so that destroying the device takes its objects with it.
struct AdapterRec {
  Adapter* adapter = nullptr;
};
struct AllocRec {
  SharedPointer<Allocation> allocation;
  Handle device = 0;
  bool locked = false, read_only = false;
  bool acquired = false;   // lent out by acquire_image (and pinned)
};
struct ContextRec {
  SharedPointer<ContextObject> context;
  Handle device = 0;
};
struct SyncRec {
  SharedPointer<SyncObject> sync;
  Handle device = 0;
};
struct ShaderRec {
  SharedPointer<ShaderObject> shader;
  Handle device = 0;
};
struct PipelineRec {
  SharedPointer<PipelineObject> pipeline;
  Handle device = 0;
};

struct SignatureRec {
  SharedPointer<RootSignatureObject> signature;
  Handle device = 0;
};
struct HeapRec {
  SharedPointer<DescriptorHeapObject> heap;
  Handle device = 0;
};
struct VideoDecoderRec {
  SharedPointer<VideoDecoderObject> decoder;
  Handle device = 0;
};

struct Kernel::ShareToken {
  uint32_t token = 0;
  ProcessId owner = 0;
  SharedPointer<Allocation> allocation;
};

struct Kernel::Process {
  explicit Process(allocators::IAllocator& allocator, ProcessId pid)
      : pid(pid), adapters(allocator, 1), devices(allocator, 2), contexts(allocator, 3), allocations(allocator, 4), syncs(allocator, 5), shaders(allocator, 6), pipelines(allocator, 7), signatures(allocator, 8), heaps(allocator, 9),
        video_decoders(allocator, 10) {}
  ProcessId pid;
  bool kernel_client = false;   // (a reserved kernel-mode client, KernelClients.hpp)
  HandleTable<AdapterRec> adapters;
  HandleTable<DeviceObject> devices;
  HandleTable<ContextRec> contexts;
  HandleTable<AllocRec> allocations;
  HandleTable<SyncRec> syncs;
  HandleTable<ShaderRec> shaders;
  HandleTable<PipelineRec> pipelines;
  HandleTable<SignatureRec> signatures;
  HandleTable<HeapRec> heaps;
  HandleTable<VideoDecoderRec> video_decoders;
};

namespace {

// The pipelines a stream may bind: this process's, made on the context's device.
class DeviceLookup final : public IPipelineLookup {
 public:
  DeviceLookup(const HandleTable<PipelineRec>& table, const HandleTable<SignatureRec>& signatures, const HandleTable<HeapRec>& heaps, const HandleTable<VideoDecoderRec>& decoders, Handle device)
      : table_(table), signatures_(signatures), heaps_(heaps), decoders_(decoders), device_(device) {}
  SharedPointer<PipelineObject> find_pipeline(Handle handle) override {
    SharedPointer<PipelineRec> rec = table_.get(handle);
    return rec && rec->device == device_ ? rec->pipeline : SharedPointer<PipelineObject>();
  }
  SharedPointer<RootSignatureObject> find_root_signature(Handle handle) override {
    SharedPointer<SignatureRec> rec = signatures_.get(handle);
    return rec && rec->device == device_ ? rec->signature : SharedPointer<RootSignatureObject>();
  }
  SharedPointer<DescriptorHeapObject> find_descriptor_heap(Handle handle) override {
    SharedPointer<HeapRec> rec = heaps_.get(handle);
    return rec && rec->device == device_ ? rec->heap : SharedPointer<DescriptorHeapObject>();
  }
  SharedPointer<VideoDecoderObject> find_video_decoder(Handle handle) override {
    SharedPointer<VideoDecoderRec> rec = decoders_.get(handle);
    return rec && rec->device == device_ ? rec->decoder : SharedPointer<VideoDecoderObject>();
  }

 private:
  const HandleTable<PipelineRec>& table_;
  const HandleTable<SignatureRec>& signatures_;
  const HandleTable<HeapRec>& heaps_;
  const HandleTable<VideoDecoderRec>& decoders_;
  Handle device_;
};

// The handles in `table` whose record was made on `device`.
template <class Table>
bool handles_of_device(const Table& table, Handle device, List<Handle>& out) {
  bool ok = true;
  table.for_each([&](Handle h, const auto& rec) {
    if (rec->device == device) ok &= out.push_back(h);
  });
  return ok;
}

}  // namespace

struct Kernel::Deferred {
  explicit Deferred(allocators::IAllocator& allocator) : handles(allocator), ranges(allocator), views(allocator), bytes(allocator) {}
  struct Range {
    uint64_t offset = 0, size = 0;
  };
  enum class Kind : uint8_t { Render, Buffers, Descriptors, Signal };
  Kind kind = Kind::Render;
  ProcessId pid = 0;
  Handle context = 0;
  Handle sync = 0;                    // a fence signal on the context: the fence and its value
  uint64_t value = 0;
  UniquePointer<Submission> stream;   // a render: the stream, copied
  List<Handle> handles;               // its allocation list, or the buffers written
  List<Range> ranges;                 // where in each buffer
  ByteBuffer bytes;                   // ... and what, one buffer's bytes after another's; or a WriteDescriptors escape from its heap word on
  SharedPointer<ByteBuffer> shared;   // buffers written whose bytes lie in a buffer of the caller's that is kept (write_buffers' owner): `views`, not `bytes`
  List<ConstByteView> views;          // ... each buffer's bytes in it
  uint64_t cost = 0;                  // the bytes it holds
};

class Kernel::Entry {
 public:
  explicit Entry(Kernel& kernel) : kernel_(kernel) {
    kernel_.lock_.lock();
    kernel_.drain_locked();
  }
  ~Entry() { kernel_.lock_.unlock(); }
  Entry(const Entry&) = delete;
  Entry& operator=(const Entry&) = delete;

 private:
  Kernel& kernel_;
};

Kernel::Kernel(allocators::IAllocator& allocator) : allocator_(allocator), lock_(allocator), adapters_(allocator), tokens_(allocator), processes_(allocator), inbox_(allocator), sync_values_(allocator) {}

bool Kernel::defer(UniquePointer<Deferred>& entry) {
  // (counted before the signal is read: set_work_signal(nullptr) waits for the threads in here, so none tells a signal that is gone, and none hands over
  // something nobody is left to apply)
  __atomic_fetch_add(&deferring_, 1, __ATOMIC_SEQ_CST);
  IWorkSignal* signal = __atomic_load_n(&work_signal_, __ATOMIC_SEQ_CST);
  bool handed = false;
  if (signal) {
    const uint64_t cost = entry->cost;
    const uint32_t count = __atomic_fetch_add(&inbox_count_, 1, __ATOMIC_ACQ_REL);
    const uint64_t bytes = __atomic_fetch_add(&inbox_bytes_, cost, __ATOMIC_ACQ_REL);
    if (count < kMaxDeferred && bytes <= kMaxDeferredBytes && cost <= kMaxDeferredBytes - bytes) {
      kernel::ScopedMutex m(inbox_lock_);
      handed = inbox_.enqueue(util::move(entry));
    }
    if (handed) {
      count_handed_over(false);
      signal->work_queued();
    } else {
      __atomic_fetch_sub(&inbox_count_, 1, __ATOMIC_ACQ_REL);
      __atomic_fetch_sub(&inbox_bytes_, cost, __ATOMIC_ACQ_REL);
    }
  }
  __atomic_fetch_sub(&deferring_, 1, __ATOMIC_SEQ_CST);
  return handed;
}

void Kernel::drain_locked() {
  while (__atomic_load_n(&inbox_count_, __ATOMIC_ACQUIRE) != 0) {
    UniquePointer<Deferred> d;
    {
      kernel::ScopedMutex m(inbox_lock_);
      if (!inbox_.dequeue(&d)) break;   // (counted, not in yet: its thread tells the signal when it is)
    }
    __atomic_fetch_sub(&inbox_count_, 1, __ATOMIC_ACQ_REL);
    __atomic_fetch_sub(&inbox_bytes_, d->cost, __ATOMIC_ACQ_REL);
    if (d->kind == Deferred::Kind::Render) {
      if (render_locked(d->pid, d->context, util::move(d->stream), ConstByteView(), d->handles.view()) != status::kSuccess) count_handed_over(true);
      continue;
    }
    if (d->kind == Deferred::Kind::Signal) {
      if (signal_sync_gpu_locked(d->pid, d->context, d->sync, d->value, true) != status::kSuccess) count_handed_over(true);
      continue;
    }
    if (d->kind == Deferred::Kind::Descriptors) {
      if (write_descriptors_locked(d->pid, d->bytes.view()) != status::kSuccess) count_handed_over(true);
      continue;
    }
    // (each buffer on its own: one that is refused does not take the others with it - what a program does that writes them one by one after a refusal)
    uint64_t at = 0;
    for (uint64_t i = 0; i < d->handles.count(); ++i) {
      BufferWrite w;
      w.allocation = d->handles[i];
      w.offset = d->ranges[i].offset;
      w.bytes = d->shared ? d->views[i] : d->bytes.view().subview(at, d->ranges[i].size);
      at += d->ranges[i].size;
      if (write_buffers_locked(d->pid, ArrayView<const BufferWrite>(&w, 1), d->shared ? &d->shared : nullptr) != status::kSuccess) count_handed_over(true);
    }
  }
}

Kernel::~Kernel() {
  Entry g(*this);
  while (processes_.count()) close_process_locked(processes_[0]->pid);
}

void Kernel::set_wait_hook(IWaitHook* hook) {
  Entry g(*this);
  hook_ = hook;
}

void Kernel::set_work_signal(IWorkSignal* signal) {
  Entry g(*this);
  __atomic_store_n(&work_signal_, signal, __ATOMIC_SEQ_CST);
  if (signal) return;
  // (what was left for the signal's thread: first what threads are handing over this moment - they have read the old signal -, then the queues)
  while (__atomic_load_n(&deferring_, __ATOMIC_SEQ_CST) != 0) kernel::yield();
  drain_locked();
  pump_locked();
}

void Kernel::queued_locked() {
  if (work_signal_) work_signal_->work_queued();
  else pump_locked();
}

uint32_t Kernel::add_adapter(graphics::IGraphicsDevice& device, const AdapterConfig& config) {
  Entry g(*this);
  if (adapters_.count() >= kMaxAdapters) return kInvalidIndex;
  const uint32_t index = static_cast<uint32_t>(adapters_.count());
  Luid luid = config.luid;
  if (luid.low == 0 && luid.high == 0) luid.low = next_luid_++;
  UniquePointer<Adapter> a = UniquePointer<Adapter>::make(allocator_, allocator_, device, config, index, luid);
  if (a) a->set_present_tap(present_tap_);
  // (a stream that has run for its slice stops for a thread standing at this lock: the worker lets the lock go between slices - pump_one)
  if (a) a->set_yield_hint([](void* kernel) { return static_cast<Kernel*>(kernel)->lock_.should_yield(); }, this);
  if (a) a->set_lock_scheduler(&lock_.scheduler());
  if (!a || !adapters_.push_back(util::move(a))) return kInvalidIndex;
  return index;
}

void Kernel::set_present_tap(IPresentTap* tap) {
  Entry g(*this);
  present_tap_ = tap;
  for (UniquePointer<Adapter>& a : adapters_.view()) a->set_present_tap(tap);
}

bool Kernel::make_default_adapter(uint32_t index, bool take_display) {
  Entry g(*this);
  if (index >= adapters_.count()) [[unlikely]] return false;
  if (processes_.count() != 0) [[unlikely]] return false;
  if (take_display && index != 0 && !adapters_[index]->display()) {
    adapters_[index]->set_display(adapters_[0]->display());
    adapters_[0]->set_display(nullptr);
  }
  // (each step moves the adapter one place forward; the one it passes goes one back)
  for (uint32_t i = index; i > 0; --i) {
    UniquePointer<Adapter> moving = util::move(adapters_[i]);
    adapters_[i] = util::move(adapters_[i - 1]);
    adapters_[i - 1] = util::move(moving);
  }
  for (uint32_t i = 0; i <= index; ++i) adapters_[i]->set_index(i);
  return true;
}

uint32_t Kernel::adapter_count() {
  Entry g(*this);
  return static_cast<uint32_t>(adapters_.count());
}

Adapter* Kernel::adapter(uint32_t index) {
  Entry g(*this);
  return index < adapters_.count() ? adapters_[index].get() : nullptr;
}

// --- Processes -----------------------------------------------------------------------------------------------------------------------------------------------

Kernel::Process* Kernel::find_process(ProcessId pid) {
  for (UniquePointer<Process>& p : processes_.view())
    if (p->pid == pid) return p.get();
  return nullptr;
}

NtStatus Kernel::open_process(ProcessId pid) {
  Entry g(*this);
  return open_process_locked(pid, is_kernel_client_process(pid));
}

NtStatus Kernel::open_kernel_client(ProcessId pid) {
  if (!is_kernel_client_process(pid)) [[unlikely]] return status::kInvalidParameter;
  Entry g(*this);
  return open_process_locked(pid, true);
}

NtStatus Kernel::open_webgl_client(ProcessId* pid) {
  if (!pid) [[unlikely]] return status::kInvalidParameter;
  Entry g(*this);
  for (uint32_t i = 0; i < kWebGlClientProcessCount; ++i) {
    const ProcessId candidate = kWebGlClientProcessBase + uint64_t{i} * kWebGlClientProcessStep;
    if (find_process(candidate)) continue;
    const NtStatus s = open_process_locked(candidate, true);
    if (s != status::kSuccess) return s;
    *pid = candidate;
    return status::kSuccess;
  }
  return status::kInsufficientResources;
}

NtStatus Kernel::open_process_locked(ProcessId pid, bool kernel_client) {
  if (Process* p = find_process(pid)) {
    if (kernel_client) p->kernel_client = true;
    return status::kSuccess;
  }
  if (processes_.count() >= kMaxProcesses) return status::kInsufficientResources;
  UniquePointer<Process> p = UniquePointer<Process>::make(allocator_, allocator_, pid);
  if (!p) [[unlikely]] return status::kNoMemory;
  p->kernel_client = kernel_client;
  if (!processes_.push_back(util::move(p))) [[unlikely]] return status::kNoMemory;
  return status::kSuccess;
}

void Kernel::close_process(ProcessId pid) {
  Entry g(*this);
  close_process_locked(pid);
}

void Kernel::close_process_locked(ProcessId pid) {
  Process* p = find_process(pid);
  if (!p) {
    // (a process that never opened the kernel may still have a class: one given to it, or - a Linux process - its nice value's)
    for (UniquePointer<Adapter>& a : adapters_.view()) a->scheduler().forget_client(pid);
    lock_.scheduler().forget_client(pid);
    return;
  }
  // The tokens the process made for others go; what others already opened stays alive in their tables.
  for (uint64_t i = tokens_.count(); i-- > 0;)
    if (tokens_[i]->owner == pid) tokens_.remove_at(i);
  for (;;) {
    Handle first = kNullHandle;
    p->devices.for_each([&](Handle h, const SharedPointer<DeviceObject>&) {
      if (!first) first = h;
    });
    if (!first) break;
    destroy_device_locked(*p, first);
  }
  for (uint64_t i = 0; i < processes_.count(); ++i)
    if (processes_[i].get() == p) {
      processes_.remove_at(i);
      break;
    }
  for (UniquePointer<Adapter>& a : adapters_.view()) a->scheduler().forget_client(pid);   // (its contexts went with its devices)
  lock_.scheduler().forget_client(pid);
  pump_locked();   // (fence signals the process owed, work other processes waited on it for)
}

bool Kernel::pump_locked() {
  bool any = false;
  for (UniquePointer<Adapter>& a : adapters_.view()) any |= a->pump();
  if (any && hook_) hook_->wake();
  return any;
}

bool Kernel::pump() {
  Entry g(*this);
  return pump_locked();
}

bool Kernel::pump_one(bool* held) {
  Entry g(*this);
  if (held) *held = false;
  for (UniquePointer<Adapter>& a : adapters_.view()) {
    bool adapter_held = false;
    if (a->pump_one(&adapter_held)) {
      if (hook_) hook_->wake();
      if (held) *held = false;   // (work ran: look again at once, whatever another adapter holds back)
      return true;
    }
    if (held && adapter_held) *held = true;
  }
  return false;
}

// --- Adapters ------------------------------------------------------------------------------------------------------------------------------------------------

NtStatus Kernel::enum_adapters(ProcessId pid, ArrayView<AdapterEntry> out, uint32_t* total) {
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p) [[unlikely]] return status::kInvalidParameter;
  *total = static_cast<uint32_t>(adapters_.count());
  uint32_t filled = 0;
  for (UniquePointer<Adapter>& a : adapters_.view()) {
    if (filled >= out.size()) return status::kBufferTooSmall;
    SharedPointer<AdapterRec> rec = SharedPointer<AdapterRec>::make(allocator_);
    if (!rec) [[unlikely]] return status::kNoMemory;
    rec->adapter = a.get();
    const Handle h = p->adapters.insert(rec);
    if (!h) return status::kInsufficientResources;
    out[filled++] = {h, a->luid(), a->index()};
  }
  return status::kSuccess;
}

NtStatus Kernel::open_adapter_from_index(ProcessId pid, uint32_t index, Handle* adapter) {
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p) [[unlikely]] return status::kInvalidParameter;
  if (index >= adapters_.count()) return status::kNotFound;
  SharedPointer<AdapterRec> rec = SharedPointer<AdapterRec>::make(allocator_);
  if (!rec) [[unlikely]] return status::kNoMemory;
  rec->adapter = adapters_[index].get();
  *adapter = p->adapters.insert(rec);
  return *adapter ? status::kSuccess : status::kInsufficientResources;
}

NtStatus Kernel::open_adapter_from_luid(ProcessId pid, Luid luid, Handle* adapter) {
  uint32_t index = kInvalidIndex;
  {
    Entry g(*this);
    for (UniquePointer<Adapter>& a : adapters_.view())
      if (a->luid() == luid) index = a->index();
  }
  if (index == kInvalidIndex) return status::kNotFound;
  return open_adapter_from_index(pid, index, adapter);
}

NtStatus Kernel::close_adapter(ProcessId pid, Handle adapter) {
  Entry g(*this);
  Process* p = find_process(pid);
  return p && p->adapters.remove(adapter) ? status::kSuccess : status::kInvalidHandle;
}

NtStatus Kernel::query_adapter_caps(ProcessId pid, Handle adapter, AdapterCaps* out) {
  Entry g(*this);
  Process* p = find_process(pid);
  AdapterRec* rec = p ? p->adapters.raw(adapter) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  *out = rec->adapter->caps();
  return status::kSuccess;
}

NtStatus Kernel::query_video_memory_info(ProcessId pid, Handle adapter, MemorySegmentGroup group, VideoMemoryInfo* out) {
  Entry g(*this);
  Process* p = find_process(pid);
  AdapterRec* rec = p ? p->adapters.raw(adapter) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  VidMm& mm = rec->adapter->vidmm();
  *out = VideoMemoryInfo();
  if (group == MemorySegmentGroup::NonLocal) {
    // (system memory: what the backings may use)
    out->budget = 0;
    return status::kSuccess;
  }
  uint64_t mine = 0;
  p->allocations.for_each([&](Handle, const SharedPointer<AllocRec>& r) {
    if (&r->allocation->manager() == &mm && r->allocation->resident()) mine += r->allocation->device_bytes();
  });
  out->budget = mm.budget();
  out->current_usage = mine;
  out->available_for_reservation = mm.budget() - mm.resident_bytes() < mm.budget() ? mm.budget() - mm.resident_bytes() : 0;
  return status::kSuccess;
}

NtStatus Kernel::display_mode_count(ProcessId pid, Handle adapter, uint32_t* count) {
  Entry g(*this);
  Process* p = find_process(pid);
  AdapterRec* rec = p ? p->adapters.raw(adapter) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (!rec->adapter->display()) [[unlikely]] return status::kNotSupported;
  *count = rec->adapter->display()->mode_count();
  return status::kSuccess;
}

NtStatus Kernel::display_mode(ProcessId pid, Handle adapter, uint32_t index, DisplayModeInfo* out) {
  Entry g(*this);
  Process* p = find_process(pid);
  AdapterRec* rec = p ? p->adapters.raw(adapter) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (!rec->adapter->display()) [[unlikely]] return status::kNotSupported;
  hardware::DisplayMode m;
  if (!rec->adapter->display()->mode_info(index, &m)) [[unlikely]] return status::kInvalidParameter;
  *out = {m.width, m.height};
  return status::kSuccess;
}

NtStatus Kernel::current_display_mode(ProcessId pid, Handle adapter, uint32_t* index) {
  Entry g(*this);
  Process* p = find_process(pid);
  AdapterRec* rec = p ? p->adapters.raw(adapter) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (!rec->adapter->display()) [[unlikely]] return status::kNotSupported;
  *index = rec->adapter->display()->current_mode();
  return status::kSuccess;
}

NtStatus Kernel::set_display_mode(ProcessId pid, Handle adapter, uint32_t index) {
  Entry g(*this);
  Process* p = find_process(pid);
  AdapterRec* rec = p ? p->adapters.raw(adapter) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (!rec->adapter->display()) [[unlikely]] return status::kNotSupported;
  if (index >= rec->adapter->display()->mode_count()) [[unlikely]] return status::kInvalidParameter;
  return rec->adapter->display()->set_mode(index) ? status::kSuccess : status::kNotSupported;
}

// --- Devices and contexts --------------------------------------------------------------------------------------------------------------------------------------

NtStatus Kernel::create_device(ProcessId pid, Handle adapter, Handle* device) {
  Entry g(*this);
  Process* p = find_process(pid);
  AdapterRec* rec = p ? p->adapters.raw(adapter) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  SharedPointer<DeviceObject> d = SharedPointer<DeviceObject>::make(allocator_, *rec->adapter);
  if (!d) [[unlikely]] return status::kNoMemory;
  *device = p->devices.insert(d);
  return *device ? status::kSuccess : status::kInsufficientResources;
}

// Destroys a device and everything made on it, in the order the pieces depend on each other.
void Kernel::destroy_device_locked(Process& p, Handle device) {
  List<Handle> doomed(allocator_);
  if (handles_of_device(p.contexts, device, doomed))
    for (Handle h : doomed.view()) {
      SharedPointer<ContextRec> rec = p.contexts.get(h);
      rec->context->device->adapter().destroy_context(rec->context);
      p.contexts.remove(h);
    }
  doomed.clear();
  if (handles_of_device(p.pipelines, device, doomed))
    for (Handle h : doomed.view()) p.pipelines.remove(h);
  doomed.clear();
  if (handles_of_device(p.signatures, device, doomed))
    for (Handle h : doomed.view()) p.signatures.remove(h);
  doomed.clear();
  if (handles_of_device(p.heaps, device, doomed))
    for (Handle h : doomed.view()) p.heaps.remove(h);
  doomed.clear();
  if (handles_of_device(p.video_decoders, device, doomed))
    for (Handle h : doomed.view()) p.video_decoders.remove(h);
  doomed.clear();
  if (handles_of_device(p.shaders, device, doomed))
    for (Handle h : doomed.view()) p.shaders.remove(h);
  doomed.clear();
  if (handles_of_device(p.allocations, device, doomed))
    for (Handle h : doomed.view()) {
      SharedPointer<AllocRec> rec = p.allocations.get(h);
      if (rec->locked) rec->allocation->manager().lock_released(*rec->allocation);
      p.allocations.remove(h);
    }
  doomed.clear();
  if (handles_of_device(p.syncs, device, doomed))
    for (Handle h : doomed.view()) {
      forget_sync(p.pid, h);
      p.syncs.remove(h);
    }
  p.devices.remove(device);
}

NtStatus Kernel::destroy_device(ProcessId pid, Handle device) {
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p || !p->devices.raw(device)) [[unlikely]] return status::kInvalidHandle;
  destroy_device_locked(*p, device);
  pump_locked();
  return status::kSuccess;
}

NtStatus Kernel::get_device_state(ProcessId pid, Handle device, DeviceState* out) {
  Entry g(*this);
  Process* p = find_process(pid);
  DeviceObject* d = p ? p->devices.raw(device) : nullptr;
  if (!d) [[unlikely]] return status::kInvalidHandle;
  *out = d->state;
  return status::kSuccess;
}

NtStatus Kernel::create_context(ProcessId pid, Handle device, ContextPriority priority, Handle* context, ClientHint hint, uint32_t gl_token) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<DeviceObject> d = p ? p->devices.get(device) : SharedPointer<DeviceObject>();
  if (!d) [[unlikely]] return status::kInvalidHandle;
  SharedPointer<ContextObject> c;
  // A kernel client's work belongs to the drawing thread (docs/GpuScheduling.md), not to its reserved process id.
  const ProcessId owner = p->kernel_client ? gpusched::caller().client : pid;
  NtStatus s = d->adapter().create_context(d, priority, &c, owner, hint, gl_token);
  if (s != status::kSuccess) [[unlikely]] return s;
  SharedPointer<ContextRec> rec = SharedPointer<ContextRec>::make(allocator_);
  if (!rec) [[unlikely]] {
    d->adapter().destroy_context(c);
    return status::kNoMemory;
  }
  rec->context = c;
  rec->device = device;
  *context = p->contexts.insert(rec);
  if (!*context) {
    d->adapter().destroy_context(c);
    return status::kInsufficientResources;
  }
  return status::kSuccess;
}

NtStatus Kernel::destroy_context(ProcessId pid, Handle context) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<ContextRec> rec = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  rec->context->device->adapter().destroy_context(rec->context);
  p->contexts.remove(context);
  pump_locked();
  return status::kSuccess;
}

// --- GPU scheduling ------------------------------------------------------------------------------------------------------------------------------------------

NtStatus Kernel::set_context_priority(ProcessId pid, Handle context, int32_t priority, bool in_process) {
  if (priority < gpusched::kMinEntityPriority || priority > gpusched::kMaxEntityPriority) [[unlikely]] return status::kInvalidParameter;
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<ContextRec> rec = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  rec->context->device->adapter().set_context_priority(*rec->context, priority, in_process);
  return status::kSuccess;
}

NtStatus Kernel::get_context_priority(ProcessId pid, Handle context, int32_t* priority, bool in_process) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<ContextRec> rec = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  *priority = rec->context->device->adapter().context_priority(*rec->context, in_process);
  return status::kSuccess;
}

NtStatus Kernel::set_context_realtime(ProcessId pid, Handle context, bool realtime) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<ContextRec> rec = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  rec->context->device->adapter().set_context_realtime(*rec->context, realtime);
  return status::kSuccess;
}

NtStatus Kernel::get_context_realtime(ProcessId pid, Handle context, bool* realtime) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<ContextRec> rec = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  *realtime = rec->context->device->adapter().context_realtime(*rec->context);
  return status::kSuccess;
}

NtStatus Kernel::set_process_priority_class(ProcessId target, gpusched::PriorityClass priority_class) {
  if (!target || static_cast<uint32_t>(priority_class) >= gpusched::kPriorityClasses) [[unlikely]] return status::kInvalidParameter;
  Entry g(*this);
  bool ok = true;
  // (adapters that share a device share its scheduler: setting the class there twice is harmless)
  for (UniquePointer<Adapter>& a : adapters_.view()) ok = a->scheduler().set_client_class(target, priority_class, gpusched::clock_ns()) && ok;
  ok = lock_.scheduler().set_client_class(target, priority_class, gpusched::clock_ns()) && ok;   // (the process's calls at the kernel's lock, too)
  return ok ? status::kSuccess : status::kNoMemory;
}

NtStatus Kernel::get_process_priority_class(ProcessId target, gpusched::PriorityClass* priority_class) {
  if (!target) [[unlikely]] return status::kInvalidParameter;
  Entry g(*this);
  *priority_class = adapters_.count() ? adapters_[0]->scheduler().client_class(target) : gpusched::PriorityClass::Normal;
  return status::kSuccess;
}

void Kernel::set_foreground_process(ProcessId pid) {
  Entry g(*this);
  for (UniquePointer<Adapter>& a : adapters_.view()) a->scheduler().set_foreground(pid);
  lock_.scheduler().set_foreground(pid);
}

void Kernel::query_lock(gpusched::SchedulerStatistics* totals, ArrayView<gpusched::ClientStatistics> clients, uint32_t* count) {
  if (totals) *totals = lock_.scheduler().totals();
  const uint32_t n = lock_.scheduler().statistics(clients);
  if (count) *count = n;
}

NtStatus Kernel::query_scheduler(uint32_t index, gpusched::SchedulerStatistics* totals, ArrayView<gpusched::ClientStatistics> clients, uint32_t* count) {
  Entry g(*this);
  if (index >= adapters_.count()) [[unlikely]] return status::kInvalidParameter;
  gpusched::IScheduler& scheduler = adapters_[index]->scheduler();
  if (totals) *totals = scheduler.totals();
  const uint32_t n = scheduler.statistics(clients);
  if (count) *count = n;
  return status::kSuccess;
}

void Kernel::query_gpu_clients(ArrayView<gpusched::ClientStatistics> clients, uint32_t* count) {
  Entry g(*this);
  constexpr uint32_t kBatch = 64;
  gpusched::ClientStatistics batch[kBatch];
  uint32_t total = 0;
  for (uint64_t a = 0; a < adapters_.count(); ++a) {
    gpusched::IScheduler& scheduler = adapters_[a]->scheduler();
    bool seen = false;
    for (uint64_t before = 0; before < a; ++before) seen = seen || &adapters_[before]->scheduler() == &scheduler;
    if (seen) continue;
    uint32_t n = scheduler.statistics(ArrayView<gpusched::ClientStatistics>(batch, kBatch));
    if (n > kBatch) n = kBatch;   // (the first 64 clients of a scheduler: more than draw at once in practice)
    for (uint32_t i = 0; i < n; ++i) {
      gpusched::ClientStatistics* merged = nullptr;
      for (uint32_t k = 0; k < total && k < clients.size() && !merged; ++k)
        if (clients[k].client == batch[i].client) merged = &clients[k];
      if (merged) {
        merged->gpu_time_ns += batch[i].gpu_time_ns;
        merged->runs += batch[i].runs;
        merged->waited_ns += batch[i].waited_ns;
        merged->entities += batch[i].entities;
        if (batch[i].max_wait_ns > merged->max_wait_ns) merged->max_wait_ns = batch[i].max_wait_ns;
        continue;
      }
      if (total < clients.size()) clients[total] = batch[i];
      ++total;
    }
  }
  if (count) *count = total;
}

// --- Allocations ---------------------------------------------------------------------------------------------------------------------------------------------

NtStatus Kernel::create_allocation(ProcessId pid, Handle device, const AllocationDesc& desc, Handle* allocation) {
  Entry g(*this);
  Process* p = find_process(pid);
  DeviceObject* d = p ? p->devices.raw(device) : nullptr;
  if (!d) [[unlikely]] return status::kInvalidHandle;
  SharedPointer<Allocation> a, heap;
  if (desc.heap) {
    SharedPointer<AllocRec> h = p->allocations.get(desc.heap);
    if (!h || h->device != device) [[unlikely]] return status::kInvalidHandle;
    heap = h->allocation;
  }
  NtStatus s = d->adapter().vidmm().create(desc, &a, heap);
  if (s != status::kSuccess) [[unlikely]] return s;
  SharedPointer<AllocRec> rec = SharedPointer<AllocRec>::make(allocator_);
  if (!rec) [[unlikely]] return status::kNoMemory;
  rec->allocation = a;
  rec->device = device;
  *allocation = p->allocations.insert(rec);
  return *allocation ? status::kSuccess : status::kInsufficientResources;
}

NtStatus Kernel::destroy_allocation(ProcessId pid, Handle allocation) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<AllocRec> rec = p ? p->allocations.get(allocation) : SharedPointer<AllocRec>();
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (rec->locked) rec->allocation->manager().lock_released(*rec->allocation);
  p->allocations.remove(allocation);
  return status::kSuccess;
}

NtStatus Kernel::write_buffers(ProcessId pid, ArrayView<const BufferWrite> writes, const SharedPointer<ByteBuffer>* owner) {
  {
    uint64_t bytes = 0;
    for (const BufferWrite& w : writes) bytes += w.bytes.size();
    count_buffer_writes(writes.size(), bytes);
  }
  if (deferring() && !writes.empty() && writes.size() <= kMaxAllocationList) {
    UniquePointer<Deferred> d = UniquePointer<Deferred>::make(allocator_, allocator_);
    bool ok = static_cast<bool>(d);
    if (ok) d->pid = pid, d->kind = Deferred::Kind::Buffers;
    const bool kept = ok && owner && *owner;
    if (kept) d->shared = *owner;
    uint64_t total = 0;
    for (const BufferWrite& w : writes) total += w.bytes.size();
    // (room for all of them at once: growing as each is added copied what was there, again and again)
    if (ok && !kept) ok = d->bytes.reserve_more(total);
    for (const BufferWrite& w : writes) {
      if (!ok) break;
      ok = d->handles.push_back(w.allocation) && d->ranges.push_back(Deferred::Range{w.offset, w.bytes.size()}) && (kept ? d->views.push_back(w.bytes) : d->bytes.append(w.bytes));
    }
    if (ok) d->cost = total;
    if (ok && defer(d)) return status::kSuccess;
  }
  Entry g(*this);
  return write_buffers_locked(pid, writes, owner);
}

NtStatus Kernel::write_buffers_locked(ProcessId pid, ArrayView<const BufferWrite> writes, const SharedPointer<ByteBuffer>* owner) {
  Process* p = find_process(pid);
  if (!p) [[unlikely]] return status::kInvalidHandle;
  for (const BufferWrite& w : writes) {
    AllocRec* rec = p->allocations.raw(w.allocation);
    if (!rec) [[unlikely]] return status::kInvalidHandle;
    const Allocation& a = *rec->allocation;
    if (rec->locked || !a.is_buffer() || a.is_heap() || a.desc().flags & kAllocReserved) [[unlikely]] return status::kInvalidParameter;
    const uint64_t size = a.backing().size();
    if (w.offset > size || w.bytes.size() > size - w.offset) [[unlikely]] return status::kInvalidParameter;
  }
  // Queued work that uses a buffer comes first. When it is all in one context's queue the write goes into that queue behind it, and neither this thread nor
  // the one that applies a handed-over write runs the work to get there (a game writes its constants before every list while the lists before are still
  // queued); otherwise the work is run now, as for a lock, and one still waiting for a fence keeps the buffer busy.
  for (const BufferWrite& w : writes) {
    AllocRec* rec = p->allocations.raw(w.allocation);
    Allocation& a = *rec->allocation;
    if (Adapter* adapter = adapter_of_locked(a)) {
      if (adapter->allocation_in_use(a)) {
        ContextObject* user = w.bytes.empty() ? nullptr : adapter->sole_user(a);
        if (user && adapter->queue_write(*user, rec->allocation, w.offset, w.bytes, owner) == status::kSuccess) {
          queued_locked();
          continue;
        }
        pump_for_locked(*adapter, a);
      }
      if (adapter->allocation_in_use(a)) return status::kGraphicsAllocationBusy;
      adapter->complete_pending_results(a);
    }
    if (w.bytes.empty()) continue;
    if (a.gpu_newer() && !a.manager().read_back(a)) [[unlikely]] return status::kInvalidDeviceState;   // (the rest of it is what the GPU wrote)
    if (!a.writable_backing().subview(w.offset, w.bytes.size()).copy_from(w.bytes)) [[unlikely]] return status::kInvalidDeviceState;
    a.manager().note_cpu_write_range(a, w.offset, w.bytes.size());
  }
  return status::kSuccess;
}

NtStatus Kernel::read_buffers(ProcessId pid, ArrayView<const BufferRead> reads, ByteWriter& out) {
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p) [[unlikely]] return status::kInvalidHandle;
  uint64_t total = 0;
  for (const BufferRead& r : reads) {
    AllocRec* rec = p->allocations.raw(r.allocation);
    if (!rec) [[unlikely]] return status::kInvalidHandle;
    const Allocation& a = *rec->allocation;
    if (!a.is_buffer() || a.is_heap() || a.desc().flags & kAllocReserved) [[unlikely]] return status::kInvalidParameter;
    const uint64_t size = a.backing().size();
    if (r.offset > size || r.size > size - r.offset) [[unlikely]] return status::kInvalidParameter;
    total += (r.size + 3) & ~uint64_t{3};
  }
  if (total > out.space()) return status::kBufferTooSmall;
  for (const BufferRead& r : reads) {
    Allocation& a = *p->allocations.raw(r.allocation)->allocation;
    if (Adapter* adapter = adapter_of_locked(a)) {
      if (adapter->allocation_in_use(a)) pump_for_locked(*adapter, a);
      if (adapter->allocation_in_use(a)) return status::kGraphicsAllocationBusy;
      adapter->complete_pending_results(a, r.offset, r.size);
    }
  }
  for (const BufferRead& r : reads) {
    Allocation& a = *p->allocations.raw(r.allocation)->allocation;
    if (!a.manager().read_back_range(a, r.offset, r.size)) [[unlikely]] return status::kInvalidDeviceState;
    out.bytes(a.backing().subview(r.offset, r.size));
    out.zeros((4 - r.size % 4) % 4);
  }
  return out.ok() ? status::kSuccess : status::kBufferTooSmall;
}

NtStatus Kernel::query_stream_output(ProcessId pid, Handle allocation, uint64_t* offset) {
  Entry g(*this);
  Process* p = find_process(pid);
  AllocRec* rec = p ? p->allocations.raw(allocation) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (!(rec->allocation->desc().flags & kAllocStreamOutput)) [[unlikely]] return status::kInvalidParameter;
  pump_locked();   // (where the streams queued so far got to)
  *offset = rec->allocation->stream_output_filled();
  return status::kSuccess;
}

NtStatus Kernel::query_allocation(ProcessId pid, Handle allocation, AllocationInfo* out) {
  Entry g(*this);
  Process* p = find_process(pid);
  AllocRec* rec = p ? p->allocations.raw(allocation) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  const Allocation& a = *rec->allocation;
  out->desc = a.desc();
  out->bytes = a.backing().size();
  out->pitch = a.pitch();
  out->resident = a.resident();
  out->shared = (a.desc().flags & kAllocShared) != 0;
  return status::kSuccess;
}

NtStatus Kernel::share_allocation(ProcessId pid, Handle allocation, uint32_t* token) {
  Entry g(*this);
  Process* p = find_process(pid);
  AllocRec* rec = p ? p->allocations.raw(allocation) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (!(rec->allocation->desc().flags & kAllocShared)) [[unlikely]] return status::kAccessDenied;
  UniquePointer<ShareToken> t = UniquePointer<ShareToken>::make(allocator_);
  if (!t) [[unlikely]] return status::kNoMemory;
  t->token = next_token_++;
  t->owner = pid;
  t->allocation = rec->allocation;
  *token = t->token;
  return tokens_.push_back(util::move(t)) ? status::kSuccess : status::kNoMemory;
}

NtStatus Kernel::open_shared_allocation(ProcessId pid, Handle device, uint32_t token, Handle* allocation, AllocationDesc* desc) {
  Entry g(*this);
  Process* p = find_process(pid);
  DeviceObject* d = p ? p->devices.raw(device) : nullptr;
  if (!d) [[unlikely]] return status::kInvalidHandle;
  for (UniquePointer<ShareToken>& t : tokens_.view()) {
    if (t->token != token) continue;
    if (&t->allocation->manager() != &d->adapter().vidmm()) [[unlikely]] return status::kInvalidParameter;   // (another adapter's memory)
    SharedPointer<AllocRec> rec = SharedPointer<AllocRec>::make(allocator_);
    if (!rec) [[unlikely]] return status::kNoMemory;
    rec->allocation = t->allocation;
    rec->device = device;
    *allocation = p->allocations.insert(rec);
    if (desc) *desc = t->allocation->desc();
    return *allocation ? status::kSuccess : status::kInsufficientResources;
  }
  return status::kNotFound;
}

NtStatus Kernel::close_share(ProcessId pid, uint32_t token) {
  Entry g(*this);
  for (uint64_t i = 0; i < tokens_.count(); ++i)
    if (tokens_[i]->token == token) {
      if (tokens_[i]->owner != pid) [[unlikely]] return status::kAccessDenied;
      tokens_.remove_at(i);
      return status::kSuccess;
    }
  return status::kNotFound;
}

// --- Exports (Linux dmabufs) -----------------------------------------------------------------------------------------------------------------------------------

class ExportedAllocation {
 public:
  ExportedAllocation(Kernel& kernel, SharedPointer<Allocation> allocation, Adapter& adapter, const ExportInfo& info)
      : kernel_(kernel), allocation_(util::move(allocation)), adapter_(adapter), info_(info) {}
  // What the kernel's readers still hold is given back, and the allocation let go, under the kernel's lock (the video memory manager is not safe without it).
  ~ExportedAllocation() {
    Kernel::Entry g(kernel_);
    for (; reads_; --reads_) allocation_->manager().lock_released(*allocation_);
    for (; acquires_; --acquires_) allocation_->manager().unpin(*allocation_);
    allocation_.reset();
  }
  ExportedAllocation(const ExportedAllocation&) = delete;
  ExportedAllocation& operator=(const ExportedAllocation&) = delete;

 private:
  friend class Kernel;
  friend const ExportInfo& export_info(const ExportedAllocation& exported);
  friend bool copy_export(ExportedAllocation& exported, ByteView bytes, bool to_image);
  friend bool export_idle(ExportedAllocation& exported);
  Kernel& kernel_;
  SharedPointer<Allocation> allocation_;
  Adapter& adapter_;
  const ExportInfo info_;
  uint32_t reads_ = 0, acquires_ = 0;      // (under the kernel's lock)
};

const ExportInfo& export_info(const ExportedAllocation& exported) { return exported.info_; }

bool export_idle(ExportedAllocation& exported) {
  Kernel::Entry g(exported.kernel_);
  exported.adapter_.pump();
  return !exported.adapter_.allocation_in_use(*exported.allocation_);
}

bool copy_export(ExportedAllocation& exported, ByteView bytes, bool to_image) {
  if (!exported.info_.image) return false;      // (an NT handle's export: not a dmabuf's image)
  Kernel::Entry g(exported.kernel_);
  Allocation& a = *exported.allocation_;
  exported.adapter_.pump();
  if (exported.adapter_.allocation_in_use(a)) return false;
  uint64_t offset = 0, level = 0;
  ByteView image;
  if (!a.level_range(0, &offset, &level) || !a.writable_backing().try_subview(offset, level, &image)) return false;
  const uint64_t n = image.size() < bytes.size() ? image.size() : bytes.size();
  if (to_image) {
    if (n < image.size()) {
      if (!a.manager().read_back(a)) [[unlikely]] return false;      // (the part not given stays what the GPU has)
    } else {
      a.manager().discard_gpu_contents(a);
    }
    image.first(n).copy_from(ConstByteView(bytes.first(n)));
    a.manager().note_cpu_write(a);
    return true;
  }
  if (!a.manager().read_back(a)) [[unlikely]] return false;
  bytes.first(n).copy_from(ConstByteView(image.first(n)));
  return true;
}

Adapter* Kernel::adapter_of_locked(const Allocation& a) {
  for (UniquePointer<Adapter>& ad : adapters_.view())
    if (&ad->vidmm() == &a.manager()) return ad.get();
  return nullptr;
}

namespace {
// The formats a compositor takes: 8 bits a channel, four channels.
bool exportable_format(Format f) {
  return f == Format::A8R8G8B8 || f == Format::X8R8G8B8 || f == Format::A8B8G8R8 || f == Format::X8B8G8R8 || f == Format::A8R8G8B8Srgb || f == Format::A8B8G8R8Srgb;
}
}  // namespace

class ExportedSync {
 public:
  ExportedSync(Kernel& kernel, SharedPointer<SyncObject> sync) : kernel_(kernel), sync_(util::move(sync)) {}
  ~ExportedSync() {
    Kernel::Entry g(kernel_);
    sync_.reset();
  }
  ExportedSync(const ExportedSync&) = delete;
  ExportedSync& operator=(const ExportedSync&) = delete;

 private:
  friend class Kernel;
  friend uint64_t exported_sync_value(ExportedSync& exported);
  friend void signal_exported_sync(ExportedSync& exported, uint64_t point);
  Kernel& kernel_;
  SharedPointer<SyncObject> sync_;
};

// (without the kernel's lock: one word of an object the export keeps alive - the desktop asks for every picture it shows)
uint64_t exported_sync_value(ExportedSync& exported) { return exported.sync_->value(); }

void signal_exported_sync(ExportedSync& exported, uint64_t point) {
  Kernel& k = exported.kernel_;
  Kernel::Entry g(k);
  if (exported.sync_->value() >= point) return;
  exported.sync_->signal(point);
  k.pump_locked();
  if (k.hook_) k.hook_->wake();
}

NtStatus Kernel::export_sync(ProcessId pid, Handle sync, SharedPointer<ExportedSync>* out) {
  SharedPointer<ExportedSync> made;
  {
    Entry g(*this);
    Process* p = find_process(pid);
    SyncRec* rec = p ? p->syncs.raw(sync) : nullptr;
    if (!rec) [[unlikely]] return status::kInvalidHandle;
    if (rec->sync->type() != SyncType::Fence) [[unlikely]] return status::kNotSupported;
    made = SharedPointer<ExportedSync>::make(allocator_, *this, rec->sync);
    if (!made) [[unlikely]] return status::kNoMemory;
  }
  *out = util::move(made);      // (with the lock let go, as export_allocation)
  return status::kSuccess;
}

NtStatus Kernel::import_sync(ProcessId pid, Handle device, const ExportedSync& exported, Handle* sync) {
  if (&exported.kernel_ != this) [[unlikely]] return status::kInvalidParameter;
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p || !p->devices.raw(device)) [[unlikely]] return status::kInvalidHandle;
  SharedPointer<SyncRec> rec = SharedPointer<SyncRec>::make(allocator_);
  if (!rec) [[unlikely]] return status::kNoMemory;
  rec->sync = exported.sync_;
  rec->device = device;
  *sync = p->syncs.insert(rec);
  if (*sync) remember_sync(pid, *sync, rec->sync);
  return *sync ? status::kSuccess : status::kInsufficientResources;
}

NtStatus Kernel::export_allocation(ProcessId pid, Handle allocation, SharedPointer<ExportedAllocation>* out) { return export_locked_common(pid, allocation, true, out); }
NtStatus Kernel::export_shared_allocation(ProcessId pid, Handle allocation, SharedPointer<ExportedAllocation>* out) { return export_locked_common(pid, allocation, false, out); }

NtStatus Kernel::export_locked_common(ProcessId pid, Handle allocation, bool image_only, SharedPointer<ExportedAllocation>* out) {
  SharedPointer<ExportedAllocation> made;
  {
    Entry g(*this);
    Process* p = find_process(pid);
    AllocRec* rec = p ? p->allocations.raw(allocation) : nullptr;
    if (!rec) [[unlikely]] return status::kInvalidHandle;
    const Allocation& a = *rec->allocation;
    const AllocationDesc& d = a.desc();
    if (!(d.flags & kAllocShared)) [[unlikely]] return status::kAccessDenied;
    if (image_only && (!a.is_image() || a.is_depth() || a.is_staging() || d.samples != 1 || d.mip_levels != 1 || d.kind != graphics::TextureKind::Texture2D || d.layers > 1 ||
                       d.heap != 0 || !exportable_format(d.format))) [[unlikely]]
      return status::kNotSupported;
    Adapter* adapter = adapter_of_locked(a);
    if (!adapter) [[unlikely]] return status::kInvalidDeviceState;
    ExportInfo info;
    info.desc = d;
    info.pitch = a.pitch();
    info.bytes = a.backing().size();
    info.adapter = adapter->index();
    info.image = image_only;
    made = SharedPointer<ExportedAllocation>::make(allocator_, *this, rec->allocation, *adapter, info);
    if (!made) [[unlikely]] return status::kNoMemory;
  }
  *out = util::move(made);      // (with the lock let go: what *out held before may have been the last use of another export)
  return status::kSuccess;
}

NtStatus Kernel::import_allocation(ProcessId pid, Handle device, const ExportedAllocation& exported, Handle* allocation, AllocationDesc* desc) {
  if (&exported.kernel_ != this) [[unlikely]] return status::kInvalidParameter;
  Entry g(*this);
  Process* p = find_process(pid);
  DeviceObject* d = p ? p->devices.raw(device) : nullptr;
  if (!d) [[unlikely]] return status::kInvalidHandle;
  if (&exported.allocation_->manager() != &d->adapter().vidmm()) [[unlikely]] return status::kInvalidParameter;   // (another adapter's memory)
  SharedPointer<AllocRec> rec = SharedPointer<AllocRec>::make(allocator_);
  if (!rec) [[unlikely]] return status::kNoMemory;
  rec->allocation = exported.allocation_;
  rec->device = device;
  *allocation = p->allocations.insert(rec);
  if (desc) *desc = exported.info_.desc;
  return *allocation ? status::kSuccess : status::kInsufficientResources;
}

NtStatus Kernel::read_export(ExportedAllocation& exported, LockResult* out) {
  if (&exported.kernel_ != this) [[unlikely]] return status::kInvalidParameter;
  if (!exported.info_.image) [[unlikely]] return status::kNotSupported;
  Entry g(*this);
  Allocation& a = *exported.allocation_;
  exported.adapter_.pump();
  if (exported.adapter_.allocation_in_use(a)) return status::kGraphicsAllocationBusy;
  if (!a.manager().read_back(a)) [[unlikely]] return status::kInvalidDeviceState;
  uint64_t offset = 0, bytes = 0;
  ByteView data;
  if (!a.level_range(0, &offset, &bytes) || !a.writable_backing().try_subview(offset, bytes, &data)) [[unlikely]] return status::kInvalidDeviceState;
  a.manager().lock_taken(a);
  ++exported.reads_;
  out->data = data;
  out->pitch = exported.info_.pitch;
  return status::kSuccess;
}

NtStatus Kernel::end_read_export(ExportedAllocation& exported) {
  if (&exported.kernel_ != this) [[unlikely]] return status::kInvalidParameter;
  Entry g(*this);
  if (!exported.reads_) [[unlikely]] return status::kInvalidDeviceState;
  exported.allocation_->manager().lock_released(*exported.allocation_);
  --exported.reads_;
  return status::kSuccess;
}

NtStatus Kernel::acquire_export_image(ExportedAllocation& exported, AcquiredImage* out, bool wait) {
  if (&exported.kernel_ != this || !out) [[unlikely]] return status::kInvalidParameter;
  if (!exported.info_.image) [[unlikely]] return status::kNotSupported;
  Entry g(*this);
  Allocation& a = *exported.allocation_;
  if (!(a.desc().flags & kAllocTexture) || !(a.desc().flags & kAllocRenderTarget)) [[unlikely]] return status::kNotSupported;
  if (a.lock_count() != exported.reads_) [[unlikely]] return status::kInvalidDeviceState;      // (the CPU of a process has it locked: its picture may be half written)
  if (wait) {
    exported.adapter_.pump();
    if (exported.adapter_.allocation_in_use(a)) return status::kGraphicsAllocationBusy;
  } else if (!a.image() && exported.adapter_.allocation_in_use(a)) {
    return status::kGraphicsAllocationBusy;      // (the queued work puts it on the device)
  }
  const NtStatus s = a.manager().make_resident(a);
  if (s != status::kSuccess) [[unlikely]] return s;
  if (!a.image()) [[unlikely]] return status::kInvalidDeviceState;
  a.manager().pin(a);
  ++exported.acquires_;
  out->device = &exported.adapter_.device();
  out->image = a.image();
  return status::kSuccess;
}

NtStatus Kernel::release_export_image(ExportedAllocation& exported) {
  if (&exported.kernel_ != this) [[unlikely]] return status::kInvalidParameter;
  Entry g(*this);
  if (!exported.acquires_) [[unlikely]] return status::kInvalidDeviceState;
  exported.allocation_->manager().unpin(*exported.allocation_);
  --exported.acquires_;
  return status::kSuccess;
}

NtStatus Kernel::lock(ProcessId pid, Handle allocation, uint32_t flags, uint32_t subresource, LockResult* out) {
  Entry g(*this);
  Process* p = find_process(pid);
  AllocRec* rec = p ? p->allocations.raw(allocation) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  Allocation& a = *rec->allocation;
  if (flags & ~(kLockReadOnly | kLockDoNotWait | kLockDiscard)) [[unlikely]] return status::kInvalidParameter;
  if (rec->locked) [[unlikely]] return status::kInvalidDeviceState;
  if (a.is_depth() || a.desc().samples != 1) [[unlikely]] return status::kNotSupported;
  uint64_t offset = 0, bytes = 0;
  if (!a.level_range(subresource, &offset, &bytes)) [[unlikely]] return status::kInvalidParameter;
  // Queued work that uses the allocation has to be done before the CPU may touch it. The queues run on their own as soon as they can, so what is still queued is waiting for a fence.
  Adapter* adapter = nullptr;
  for (UniquePointer<Adapter>& ad : adapters_.view())
    if (&ad->vidmm() == &a.manager()) adapter = ad.get();
  if (adapter) {
    // (only when queued work uses it: running everything queued here would bring the streams back onto the program's thread - Kernel::set_work_signal)
    if (adapter->allocation_in_use(a)) pump_for_locked(*adapter, a);
    if (adapter->allocation_in_use(a)) return status::kGraphicsAllocationBusy;
    adapter->complete_pending_results(a);   // (query results a stream left to be counted, and copied, into it)
  }
  if (flags & kLockDiscard) a.manager().discard_gpu_contents(a);
  else if (!a.manager().read_back(a)) [[unlikely]] return status::kInvalidDeviceState;
  ByteView data;
  if (!a.writable_backing().try_subview(offset, bytes, &data)) [[unlikely]] return status::kInvalidDeviceState;
  a.manager().lock_taken(a);
  rec->locked = true;
  rec->read_only = (flags & kLockReadOnly) != 0;
  out->data = data;
  out->block = a.cpu_block();
  out->block_offset = a.cpu_block_offset() + offset;
  out->pitch = a.is_image() ? static_cast<uint32_t>(image_row_bytes(a.desc().format, graphics::mip_extent(a.desc().width, subresource))) : 0;   // (a compressed one's: a row of blocks)
  return status::kSuccess;
}

NtStatus Kernel::unlock(ProcessId pid, Handle allocation) {
  Entry g(*this);
  Process* p = find_process(pid);
  AllocRec* rec = p ? p->allocations.raw(allocation) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (!rec->locked) [[unlikely]] return status::kInvalidDeviceState;
  if (!rec->read_only) rec->allocation->manager().note_cpu_write(*rec->allocation);
  rec->allocation->manager().lock_released(*rec->allocation);
  rec->locked = false;
  return status::kSuccess;
}

NtStatus Kernel::acquire_image(ProcessId pid, Handle allocation, AcquiredImage* out) {
  Entry g(*this);
  Process* p = find_process(pid);
  AllocRec* rec = p ? p->allocations.raw(allocation) : nullptr;
  if (!rec || !out) [[unlikely]] return status::kInvalidHandle;
  Allocation& a = *rec->allocation;
  if (!a.is_image() || a.is_depth() || a.is_staging() || !(a.desc().flags & kAllocTexture) || !(a.desc().flags & kAllocRenderTarget)) [[unlikely]] return status::kNotSupported;
  if (rec->locked || rec->acquired) [[unlikely]] return status::kInvalidDeviceState;
  Adapter* adapter = nullptr;
  for (UniquePointer<Adapter>& ad : adapters_.view())
    if (&ad->vidmm() == &a.manager()) adapter = ad.get();
  if (!adapter) [[unlikely]] return status::kInvalidDeviceState;
  adapter->pump();
  if (adapter->allocation_in_use(a)) return status::kGraphicsAllocationBusy;
  const NtStatus s = a.manager().make_resident(a);
  if (s != status::kSuccess) [[unlikely]] return s;
  if (!a.image()) [[unlikely]] return status::kInvalidDeviceState;
  a.manager().pin(a);
  rec->acquired = true;
  out->device = &adapter->device();
  out->image = a.image();
  return status::kSuccess;
}

NtStatus Kernel::release_image(ProcessId pid, Handle allocation) {
  Entry g(*this);
  Process* p = find_process(pid);
  AllocRec* rec = p ? p->allocations.raw(allocation) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (!rec->acquired) [[unlikely]] return status::kInvalidDeviceState;
  rec->allocation->manager().unpin(*rec->allocation);
  rec->acquired = false;
  return status::kSuccess;
}

NtStatus Kernel::make_resident(ProcessId pid, Handle device, ArrayView<const Handle> allocations) {
  Entry g(*this);
  Process* p = find_process(pid);
  DeviceObject* d = p ? p->devices.raw(device) : nullptr;
  if (!d) [[unlikely]] return status::kInvalidHandle;
  if (allocations.size() > kMaxAllocationList) [[unlikely]] return status::kInvalidParameter;
  List<SharedPointer<Allocation>> list(allocator_);
  for (Handle h : allocations) {
    AllocRec* rec = p->allocations.raw(h);
    if (!rec || &rec->allocation->manager() != &d->adapter().vidmm()) [[unlikely]] return status::kInvalidHandle;
    if (!list.push_back(rec->allocation)) [[unlikely]] return status::kNoMemory;
  }
  VidMm& mm = d->adapter().vidmm();
  for (SharedPointer<Allocation>& a : list.view()) mm.pin(*a);   // (so that making the later ones resident does not push the earlier ones out)
  NtStatus s = status::kSuccess;
  for (SharedPointer<Allocation>& a : list.view()) {
    s = mm.make_resident(*a);
    if (s != status::kSuccess) break;
  }
  for (SharedPointer<Allocation>& a : list.view()) mm.unpin(*a);
  return s;
}

NtStatus Kernel::evict(ProcessId pid, Handle device, ArrayView<const Handle> allocations) {
  Entry g(*this);
  Process* p = find_process(pid);
  DeviceObject* d = p ? p->devices.raw(device) : nullptr;
  if (!d) [[unlikely]] return status::kInvalidHandle;
  for (Handle h : allocations) {
    AllocRec* rec = p->allocations.raw(h);
    if (!rec || &rec->allocation->manager() != &d->adapter().vidmm()) [[unlikely]] return status::kInvalidHandle;
    d->adapter().vidmm().evict(*rec->allocation);
  }
  return status::kSuccess;
}

NtStatus Kernel::trim(ProcessId pid, Handle device) {
  Entry g(*this);
  Process* p = find_process(pid);
  DeviceObject* d = p ? p->devices.raw(device) : nullptr;
  if (!d) [[unlikely]] return status::kInvalidHandle;
  p->allocations.for_each([&](Handle, const SharedPointer<AllocRec>& rec) {
    if (rec->device == device) d->adapter().vidmm().evict(*rec->allocation);
  });
  return status::kSuccess;
}

// --- Synchronization -------------------------------------------------------------------------------------------------------------------------------------------

NtStatus Kernel::create_sync(ProcessId pid, Handle device, SyncType type, uint64_t initial, uint64_t limit, Handle* sync) {
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p || !p->devices.raw(device)) [[unlikely]] return status::kInvalidHandle;
  if (type != SyncType::Fence && type != SyncType::Semaphore) [[unlikely]] return status::kInvalidParameter;
  if (type == SyncType::Semaphore && (limit == 0 || initial > limit)) [[unlikely]] return status::kInvalidParameter;
  SharedPointer<SyncRec> rec = SharedPointer<SyncRec>::make(allocator_);
  if (!rec) [[unlikely]] return status::kNoMemory;
  rec->sync = SharedPointer<SyncObject>::make(allocator_, type, initial, limit);
  if (!rec->sync) [[unlikely]] return status::kNoMemory;
  rec->device = device;
  *sync = p->syncs.insert(rec);
  if (*sync) remember_sync(pid, *sync, rec->sync);
  return *sync ? status::kSuccess : status::kInsufficientResources;
}

NtStatus Kernel::destroy_sync(ProcessId pid, Handle sync) {
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p || !p->syncs.raw(sync)) [[unlikely]] return status::kInvalidHandle;
  forget_sync(pid, sync);
  return p->syncs.remove(sync) ? status::kSuccess : status::kInvalidHandle;
}

// (with the kernel's lock held; an object that cannot be remembered - no memory - is found the slow way, under the lock)
void Kernel::remember_sync(ProcessId pid, Handle sync, const SharedPointer<SyncObject>& object) {
  uint64_t key = 0;
  if (!sync_key(pid, sync, &key)) return;
  kernel::ScopedMutex m(sync_values_lock_);
  (void)sync_values_.put(key, object);
}

void Kernel::forget_sync(ProcessId pid, Handle sync) {
  uint64_t key = 0;
  if (!sync_key(pid, sync, &key)) return;
  SharedPointer<SyncObject> last;   // (let go of after the short lock)
  kernel::ScopedMutex m(sync_values_lock_);
  if (const SharedPointer<SyncObject>* found = sync_values_.find(key)) last = *found;
  sync_values_.remove(key);
}

NtStatus Kernel::query_sync(ProcessId pid, Handle sync, uint64_t* value) {
  // (without the kernel's lock when the object is known by its handle: the value is one word, and a signal handed over but not yet applied has not
  // raised it either way)
  uint64_t key = 0;
  if (sync_key(pid, sync, &key)) {
    SharedPointer<SyncObject> object;
    {
      kernel::ScopedMutex m(sync_values_lock_);
      if (const SharedPointer<SyncObject>* found = sync_values_.find(key)) object = *found;
    }
    if (object) {
      *value = object->value();
      return status::kSuccess;
    }
  }
  Entry g(*this);
  Process* p = find_process(pid);
  SyncRec* rec = p ? p->syncs.raw(sync) : nullptr;
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  *value = rec->sync->value();
  return status::kSuccess;
}

NtStatus Kernel::signal_sync_cpu(ProcessId pid, ArrayView<const Handle> syncs, ArrayView<const uint64_t> values) {
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p) [[unlikely]] return status::kInvalidParameter;
  if (syncs.size() != values.size() || syncs.empty() || syncs.size() > kMaxSyncWait) [[unlikely]] return status::kInvalidParameter;
  SharedPointer<SyncObject> objects[kMaxSyncWait];
  for (uint64_t i = 0; i < syncs.size(); ++i) {
    SyncRec* rec = p->syncs.raw(syncs[i]);
    if (!rec) [[unlikely]] return status::kInvalidHandle;
    objects[i] = rec->sync;
  }
  // Everything or nothing: a fence cannot go back, a semaphore cannot go past its limit.
  for (uint64_t i = 0; i < syncs.size(); ++i) {
    SyncObject probe = *objects[i];
    if (!probe.signal(values[i])) [[unlikely]] return status::kInvalidParameter;
  }
  for (uint64_t i = 0; i < syncs.size(); ++i) objects[i]->signal(values[i]);
  pump_locked();
  if (hook_) hook_->wake();
  return status::kSuccess;
}

NtStatus Kernel::wait_sync_cpu(ProcessId pid, ArrayView<const Handle> syncs, ArrayView<const uint64_t> values, bool wait_all, uint64_t timeout_ns) {
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p) [[unlikely]] return status::kInvalidParameter;
  if (syncs.size() != values.size() || syncs.empty() || syncs.size() > kMaxSyncWait) [[unlikely]] return status::kInvalidParameter;
  SharedPointer<SyncObject> objects[kMaxSyncWait];
  const uint64_t n = syncs.size();
  for (uint64_t i = 0; i < n; ++i) {
    SyncRec* rec = p->syncs.raw(syncs[i]);
    if (!rec) [[unlikely]] return status::kInvalidHandle;
    objects[i] = rec->sync;
  }
  const uint64_t start = hook_ ? hook_->now_ns() : 0;
  for (;;) {
    // Queued work is run, in the GPU scheduler's order, until the wait is satisfied - not until every queue is empty: a thread waiting for its own frame does
    // not stand in for every other process's backlog, and what the scheduler puts before its work is what it would have waited for anyway. With no thread
    // of the kernel's to run the queues (no work signal) nothing else will run the work, so Idle work is not left waiting for quiet.
    uint64_t ready = 0;
    uint64_t first = n;
    for (;;) {
      ready = 0;
      first = n;
      for (uint64_t i = 0; i < n; ++i)
        if (objects[i]->satisfied(values[i])) {
          ++ready;
          if (first == n) first = i;
        }
      if (wait_all ? ready == n : ready > 0) break;
      bool ran = false, held = false;
      for (UniquePointer<Adapter>& a : adapters_.view()) {
        bool adapter_held = false;
        ran = a->pump_one(&adapter_held, work_signal_ == nullptr) || ran;
        held = held || adapter_held;
      }
      if (ran) {
        if (hook_) hook_->wake();
        continue;
      }
      if (!held || work_signal_) break;   // (nothing can run now; with a work signal its thread runs what is held when its time comes, and wakes the hook)
      kernel::sleep_us(50);               // (a full hardware queue, and nobody else to wait for it)
    }
    if (wait_all ? ready == n : ready > 0) {
      if (wait_all) {
        for (uint64_t i = 0; i < n; ++i) objects[i]->consume();
      } else {
        objects[first]->consume();
      }
      return status::kSuccess;
    }
    if (timeout_ns == 0 || !hook_) return status::kTimeout;
    uint64_t remaining = ~uint64_t{0};
    if (timeout_ns != ~uint64_t{0}) {
      const uint64_t elapsed = hook_->now_ns() - start;
      if (elapsed >= timeout_ns) return status::kTimeout;
      remaining = timeout_ns - elapsed;
    }
    lock_.unlock();
    hook_->wait(remaining);
    lock_.lock();
    drain_locked();
  }
}

NtStatus Kernel::signal_sync_gpu(ProcessId pid, Handle context, Handle sync, uint64_t value) {
  // (handed over with a work signal, like the streams it follows: Kernel::set_work_signal)
  if (deferring()) {
    UniquePointer<Deferred> d = UniquePointer<Deferred>::make(allocator_, allocator_);
    if (d) {
      d->kind = Deferred::Kind::Signal;
      d->pid = pid, d->context = context, d->sync = sync, d->value = value;
      if (defer(d)) return status::kSuccess;
    }
  }
  Entry g(*this);
  return signal_sync_gpu_locked(pid, context, sync, value, false);
}

NtStatus Kernel::signal_sync_gpu_locked(ProcessId pid, Handle context, Handle sync, uint64_t value, bool handed_over) {
  Process* p = find_process(pid);
  SharedPointer<ContextRec> c = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  SharedPointer<SyncRec> s = p ? p->syncs.get(sync) : SharedPointer<SyncRec>();
  if (!c || !s) [[unlikely]] return status::kInvalidHandle;
  if (handed_over) make_room_locked(c->context->device->adapter(), *c->context, 0);
  const NtStatus st = c->context->device->adapter().queue_signal(*c->context, s->sync, value);
  if (st == status::kSuccess) queued_locked();
  return st;
}

NtStatus Kernel::wait_sync_gpu(ProcessId pid, Handle context, Handle sync, uint64_t value) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<ContextRec> c = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  SharedPointer<SyncRec> s = p ? p->syncs.get(sync) : SharedPointer<SyncRec>();
  if (!c || !s) [[unlikely]] return status::kInvalidHandle;
  const NtStatus st = c->context->device->adapter().queue_wait(*c->context, s->sync, value);
  if (st == status::kSuccess) queued_locked();
  return st;
}

// --- Work -------------------------------------------------------------------------------------------------------------------------------------------------------------

NtStatus Kernel::render(ProcessId pid, Handle context, ConstByteView commands, ArrayView<const Handle> allocation_list) {
  // (a stream of a size that is refused whatever it holds goes the locked way, which says so)
  UniquePointer<Deferred> d;
  if (deferring() && allocation_list.size() <= kMaxAllocationList && !commands.empty() && commands.size() <= kMaxCommandBytes && commands.size() % 4 == 0) {
    d = UniquePointer<Deferred>::make(allocator_, allocator_);
    bool ok = static_cast<bool>(d);
    if (ok) {
      d->pid = pid;
      d->context = context;
      d->cost = commands.size();
      d->stream = UniquePointer<Submission>::make(allocator_, allocator_);
      ok = d->stream && d->stream->commands.append(commands);
    }
    for (Handle h : allocation_list) ok = ok && d->handles.push_back(h);
    if (ok && defer(d)) return status::kSuccess;
    if (!ok && d) d->stream.reset();
  }
  // (too much is handed over already: this thread takes the lock, which applies it, and its stream - copied, when it was - waits for room like those)
  Entry g(*this);
  return render_locked(pid, context, d ? util::move(d->stream) : UniquePointer<Submission>(), commands, allocation_list);
}

// Runs the queued work that uses `a` (Adapter::pump_for) and wakes the fence waiters: a signal may have been among it.
void Kernel::pump_for_locked(Adapter& adapter, const Allocation& a) {
  if (adapter.pump_for(a) && hook_) hook_->wake();
}

// Runs the adapter's queues until `bytes` more fit in the context's (or nothing can run any more): for what was handed over, whose caller is gone and cannot
// be told to come again.
void Kernel::make_room_locked(Adapter& adapter, ContextObject& context, uint64_t bytes) {
  bool ran = false;
  while (!context.lost && !adapter.queue_room(context, bytes)) {
    bool held = false;
    if (adapter.pump_one(&held, true)) ran = true;
    else if (held) kernel::sleep_us(50);   // (as in Adapter::pump)
    else break;
  }
  if (ran && hook_) hook_->wake();
}

// `stream`: the commands, copied already (a stream that was handed over; `commands` is not looked at). Such a stream's caller is gone, so when the context's
// queue is full it waits here for the queue to run, where the caller would have been told to come again.
NtStatus Kernel::render_locked(ProcessId pid, Handle context, UniquePointer<Submission> stream, ConstByteView commands, ArrayView<const Handle> allocation_list) {
  Process* p = find_process(pid);
  SharedPointer<ContextRec> c = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  if (!c) [[unlikely]] return status::kInvalidHandle;
  if (allocation_list.size() > kMaxAllocationList) [[unlikely]] return status::kInvalidParameter;
  Adapter& adapter = c->context->device->adapter();
  if (stream) make_room_locked(adapter, *c->context, stream->commands.size());
  List<SharedPointer<Allocation>> list(allocator_);
  for (Handle h : allocation_list) {
    AllocRec* rec = p->allocations.raw(h);
    if (!rec) [[unlikely]] return status::kInvalidHandle;
    if (&rec->allocation->manager() != &adapter.vidmm()) [[unlikely]] return status::kInvalidParameter;
    if (!list.push_back(rec->allocation)) [[unlikely]] return status::kNoMemory;
  }
  // (a buffer with writes queued behind another context's work - write_buffers -: that work and the writes run before this stream is queued, or the stream
  // could run ahead of them and read the old bytes)
  for (SharedPointer<Allocation>& a : list.view())
    if (a->queued_writes() && a->write_queue() != c->context.get()) pump_for_locked(adapter, *a);
  DeviceLookup lookup(p->pipelines, p->signatures, p->heaps, p->video_decoders, c->device);
  const ArrayView<const SharedPointer<Allocation>> allocations(list.view().data(), list.count());
  const NtStatus st = stream ? adapter.queue_render(*c->context, util::move(stream), allocations, lookup) : adapter.queue_render(*c->context, commands, allocations, lookup);
  if (st == status::kSuccess) queued_locked();
  return st;
}

NtStatus Kernel::submit_gl(ProcessId pid, Handle context, ConstByteView words, uint64_t kept_base, ConstByteView kept) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<ContextRec> c = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  if (!c) [[unlikely]] return status::kInvalidHandle;
  if (c->context->hint != ClientHint::OpenGL) [[unlikely]] return status::kNotSupported;
  Adapter& adapter = c->context->device->adapter();
  const NtStatus st = adapter.queue_gl(*c->context, words, kept_base, kept);
  if (st == status::kSuccess) queued_locked();
  return st;
}

NtStatus Kernel::present(ProcessId pid, Handle context, const PresentArgs& args) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<ContextRec> c = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  if (!c) [[unlikely]] return status::kInvalidHandle;
  Adapter& adapter = c->context->device->adapter();
  SharedPointer<AllocRec> source = p->allocations.get(args.source);
  SharedPointer<AllocRec> destination = args.destination ? p->allocations.get(args.destination) : SharedPointer<AllocRec>();
  if (!source || (args.destination && !destination)) [[unlikely]] return status::kInvalidHandle;
  if (&source->allocation->manager() != &adapter.vidmm() || (destination && &destination->allocation->manager() != &adapter.vidmm())) [[unlikely]] return status::kInvalidParameter;
  const NtStatus st = adapter.queue_present(*c->context, args, source->allocation, destination ? destination->allocation : SharedPointer<Allocation>());
  if (st == status::kSuccess) queued_locked();
  return st;
}

NtStatus Kernel::context_idle(ProcessId pid, Handle context, bool* idle) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<ContextRec> c = p ? p->contexts.get(context) : SharedPointer<ContextRec>();
  if (!c) [[unlikely]] return status::kInvalidHandle;
  pump_locked();
  *idle = c->context->device->adapter().context_idle(*c->context);
  return status::kSuccess;
}

// --- Shaders, pipelines and the escape ----------------------------------------------------------------------------------------------------------------------------

NtStatus Kernel::create_shader_locked(Process& p, Handle device, const ShaderDesc& desc, Handle* shader) {
  DeviceObject* d = p.devices.raw(device);
  if (!d) [[unlikely]] return status::kInvalidHandle;
  SharedPointer<ShaderObject> s;
  NtStatus st = d->adapter().create_shader(desc, &s);
  if (st != status::kSuccess) [[unlikely]] return st;
  SharedPointer<ShaderRec> rec = SharedPointer<ShaderRec>::make(allocator_);
  if (!rec) [[unlikely]] return status::kNoMemory;
  rec->shader = s;
  rec->device = device;
  *shader = p.shaders.insert(rec);
  return *shader ? status::kSuccess : status::kInsufficientResources;
}

NtStatus Kernel::create_pipeline_locked(Process& p, Handle device, const PipelineDesc& desc, Handle* pipeline) {
  DeviceObject* d = p.devices.raw(device);
  if (!d) [[unlikely]] return status::kInvalidHandle;
  if (desc.compute_shader) {
    SharedPointer<ShaderRec> cs = p.shaders.get(desc.compute_shader);
    if (!cs || cs->device != device) [[unlikely]] return status::kInvalidHandle;
    SharedPointer<PipelineObject> compute;
    const NtStatus ct = d->adapter().create_compute_pipeline(cs->shader, &compute);
    if (ct != status::kSuccess) [[unlikely]] return ct;
    SharedPointer<PipelineRec> crec = SharedPointer<PipelineRec>::make(allocator_);
    if (!crec) [[unlikely]] return status::kNoMemory;
    crec->pipeline = compute;
    crec->device = device;
    *pipeline = p.pipelines.insert(crec);
    return *pipeline ? status::kSuccess : status::kInsufficientResources;
  }
  SharedPointer<ShaderRec> vs = p.shaders.get(desc.vertex_shader), fs = p.shaders.get(desc.fragment_shader);
  if (!vs || !fs || vs->device != device || fs->device != device) [[unlikely]] return status::kInvalidHandle;
  SharedPointer<ShaderRec> gs = desc.geometry_shader ? p.shaders.get(desc.geometry_shader) : SharedPointer<ShaderRec>();
  if (desc.geometry_shader && (!gs || gs->device != device)) [[unlikely]] return status::kInvalidHandle;
  SharedPointer<ShaderRec> hs = desc.hull_shader ? p.shaders.get(desc.hull_shader) : SharedPointer<ShaderRec>(), ds = desc.domain_shader ? p.shaders.get(desc.domain_shader) : SharedPointer<ShaderRec>();
  if ((desc.hull_shader && (!hs || hs->device != device)) || (desc.domain_shader && (!ds || ds->device != device))) [[unlikely]] return status::kInvalidHandle;
  SharedPointer<PipelineObject> pipe;
  NtStatus st = d->adapter().create_pipeline(desc, vs->shader, fs->shader, &pipe, gs ? gs->shader : SharedPointer<ShaderObject>(), hs ? hs->shader : SharedPointer<ShaderObject>(),
                                             ds ? ds->shader : SharedPointer<ShaderObject>());
  if (st != status::kSuccess) [[unlikely]] return st;
  SharedPointer<PipelineRec> rec = SharedPointer<PipelineRec>::make(allocator_);
  if (!rec) [[unlikely]] return status::kNoMemory;
  rec->pipeline = pipe;
  rec->device = device;
  *pipeline = p.pipelines.insert(rec);
  return *pipeline ? status::kSuccess : status::kInsufficientResources;
}

NtStatus Kernel::create_shader(ProcessId pid, Handle device, const ShaderDesc& desc, Handle* shader) {
  Entry g(*this);
  Process* p = find_process(pid);
  return p ? create_shader_locked(*p, device, desc, shader) : status::kInvalidParameter;
}

NtStatus Kernel::create_pipeline(ProcessId pid, Handle device, const PipelineDesc& desc, Handle* pipeline) {
  Entry g(*this);
  Process* p = find_process(pid);
  return p ? create_pipeline_locked(*p, device, desc, pipeline) : status::kInvalidParameter;
}

// --- Direct3D 12 binding objects ------------------------------------------------------------------------------------------------------------------------------------

NtStatus Kernel::create_root_signature(ProcessId pid, Handle device, ConstByteView blob, Handle* out) {
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p || !p->devices.raw(device)) [[unlikely]] return status::kInvalidHandle;
  SharedPointer<SignatureRec> rec = SharedPointer<SignatureRec>::make(allocator_);
  if (!rec) [[unlikely]] return status::kNoMemory;
  rec->signature = SharedPointer<RootSignatureObject>::make(allocator_);
  if (!rec->signature) [[unlikely]] return status::kNoMemory;
  const NtStatus st = parse_root_signature(blob, &rec->signature->desc);
  if (st != status::kSuccess) [[unlikely]] return st;
  rec->device = device;
  *out = p->signatures.insert(rec);
  return *out ? status::kSuccess : status::kInsufficientResources;
}

NtStatus Kernel::destroy_root_signature(ProcessId pid, Handle signature) {
  Entry g(*this);
  Process* p = find_process(pid);
  return p && p->signatures.remove(signature) ? status::kSuccess : status::kInvalidHandle;
}

NtStatus Kernel::create_descriptor_heap(ProcessId pid, Handle device, DescriptorHeapType type, uint32_t count, Handle* out) {
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p || !p->devices.raw(device)) [[unlikely]] return status::kInvalidHandle;
  if (count == 0 || count > kMaxHeapDescriptors) [[unlikely]] return status::kInvalidParameter;
  SharedPointer<HeapRec> rec = SharedPointer<HeapRec>::make(allocator_);
  if (!rec) [[unlikely]] return status::kNoMemory;
  rec->heap = SharedPointer<DescriptorHeapObject>::make(allocator_, allocator_, type);
  if (!rec->heap || !rec->heap->resize(count)) [[unlikely]] return status::kNoMemory;
  rec->device = device;
  *out = p->heaps.insert(rec);
  return *out ? status::kSuccess : status::kInsufficientResources;
}

NtStatus Kernel::destroy_descriptor_heap(ProcessId pid, Handle heap) {
  Entry g(*this);
  Process* p = find_process(pid);
  return p && p->heaps.remove(heap) ? status::kSuccess : status::kInvalidHandle;
}

// A heap's descriptors are read by the streams that set it when they run, so a write waits for the streams queued before it: the WriteDescriptors escape's
// go into the queue behind them (begin_descriptors_locked); a single one, and a copy between heaps, have them run first.
Adapter* Kernel::heap_adapter_locked(Process& p, const HeapRec& heap) {
  DeviceObject* d = p.devices.raw(heap.device);
  return d ? &d->adapter() : nullptr;
}

void Kernel::settle_heap_locked(Process& p, const HeapRec& heap) {
  Adapter* adapter = heap_adapter_locked(p, heap);
  if (adapter && adapter->heap_in_use(*heap.heap) && adapter->pump_for_heap(*heap.heap) && hook_) hook_->wake();
}

NtStatus Kernel::put_descriptor_locked(HeapRec& heap, uint32_t index, const Descriptor& d) {
  if (descriptor_batch_) {
    if (!descriptor_batch_->descriptors.push_back(QueuedDescriptor{index, d})) [[unlikely]] return status::kNoMemory;
    heap.heap->put_latest(index, d);   // (what the streams queued from now on are checked against; the queued ones read it when the batch has run)
    return status::kSuccess;
  }
  heap.heap->put(index, d);
  return status::kSuccess;
}

NtStatus Kernel::write_descriptor(ProcessId pid, Handle heap, uint32_t index, const DescriptorDesc& desc) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<HeapRec> h = p ? p->heaps.get(heap) : SharedPointer<HeapRec>();
  if (!h) [[unlikely]] return status::kInvalidHandle;
  settle_heap_locked(*p, *h);
  return write_descriptor_locked(*p, *h, index, desc);
}

// (the lock held, the heap found: the WriteDescriptors escape writes thousands at a time into one heap, and takes the lock and looks the heap up once for all of them)
NtStatus Kernel::write_descriptor_locked(Process& process, HeapRec& heap_rec, uint32_t index, const DescriptorDesc& desc) {
  Process* p = &process;
  HeapRec* h = &heap_rec;
  if (index >= h->heap->count()) [[unlikely]] return status::kInvalidParameter;
  Descriptor d;
  d.kind = desc.kind;
  d.sampler = desc.sampler;
  if (desc.kind == DescriptorKind::None) {
    return put_descriptor_locked(*h, index, d);
  }
  if ((desc.kind == DescriptorKind::Sampler) != (h->heap->type() == DescriptorHeapType::Sampler)) [[unlikely]] return status::kInvalidParameter;
  if (desc.kind != DescriptorKind::Sampler) {
    SharedPointer<AllocRec> a = p->allocations.get(desc.allocation);
    if (!a || a->device != h->device) [[unlikely]] return status::kInvalidHandle;
    const Allocation& alloc = *a->allocation;
    const bool buffer_view = desc.kind == DescriptorKind::Srv && alloc.is_buffer();
    bool stencil = desc.stencil;
    if (desc.kind == DescriptorKind::UavTexture) {
      // (a level of the image and layers it has; the image a storage image)
      const graphics::StorageImageView& v = desc.image;
      graphics::Format view = graphics::Format::Undefined;
      if (!alloc.is_image() || !(alloc.desc().flags & kAllocStorageImage) || v.level >= alloc.mip_levels() || v.layer_count == 0 || v.first_layer >= alloc.level_layers(v.level) ||
          v.layer_count > alloc.level_layers(v.level) - v.first_layer || !is_known_format(desc.view_format) ||
          !storage_view_format(alloc.desc().format, static_cast<Format>(desc.view_format), &view)) [[unlikely]]
        return status::kInvalidParameter;
      d.allocation = a->allocation;
      d.image = v;
      d.image.format = view;
      d.view_format = desc.view_format;
      return put_descriptor_locked(*h, index, d);
    }
    if (desc.kind == DescriptorKind::Srv ? (buffer_view ? !(alloc.desc().flags & kAllocUnorderedAccess) : (!alloc.is_image() || !(alloc.desc().flags & kAllocTexture)))
        : desc.kind == DescriptorKind::Uav ? !(alloc.desc().flags & kAllocUnorderedAccess)
                                           : !alloc.is_buffer() || alloc.is_query_result()) [[unlikely]]
      return status::kInvalidParameter;
    if (desc.kind != DescriptorKind::Srv || buffer_view) {
      // (a typed view: whole elements of its format - an unordered access view's a format that can be stored -; the others whole words)
      const graphics::TexelFormat texel = static_cast<graphics::TexelFormat>(desc.texel_format);
      const bool typed = desc.texel_format != 0 && desc.kind != DescriptorKind::Cbv;
      if (typed && (!graphics::texel_format_valid(texel) || (desc.kind == DescriptorKind::Uav && !graphics::texel_format_storable(texel)))) [[unlikely]] return status::kInvalidParameter;
      const uint64_t unit = typed ? graphics::texel_bytes(texel) : 4;
      if (desc.offset > alloc.desc().size || desc.offset % unit || desc.size > alloc.desc().size - desc.offset || desc.size % unit) [[unlikely]] return status::kInvalidParameter;
      d.offset = desc.offset;
      d.size = desc.size ? desc.size : (alloc.desc().size - desc.offset) / unit * unit;
      if (typed) d.texel_format = desc.texel_format;
      if (desc.counter) {
        // (an unordered access view's counter: a word of a buffer of the same device that shaders write)
        SharedPointer<AllocRec> c = p->allocations.get(desc.counter);
        if (!c || c->device != h->device) [[unlikely]] return status::kInvalidHandle;
        const Allocation& ca = *c->allocation;
        if (desc.kind != DescriptorKind::Uav || !ca.is_buffer() || !(ca.desc().flags & kAllocUnorderedAccess) || desc.counter_offset % 4 || desc.counter_offset > ca.desc().size ||
            ca.desc().size - desc.counter_offset < 4) [[unlikely]]
          return status::kInvalidParameter;
        d.counter = c->allocation;
        d.counter_offset = desc.counter_offset;
      }
    } else {
      // (a texture's view: its levels and layers from the offset words, each a level or layer the image has; a volume's all its slices)
      graphics::TextureView v;
      v.base_level = static_cast<uint32_t>(desc.offset & 0xFFFF), v.level_count = static_cast<uint32_t>(desc.offset >> 16 & 0xFFFF);
      v.first_layer = static_cast<uint32_t>(desc.offset >> 32 & 0xFFFF), v.layer_count = static_cast<uint32_t>(desc.offset >> 48);
      if (v.level_count == 0 && v.base_level < alloc.mip_levels()) v.level_count = alloc.mip_levels() - v.base_level;
      if (v.layer_count == 0 && v.first_layer < alloc.layers()) v.layer_count = alloc.layers() - v.first_layer;
      if (v.base_level >= alloc.mip_levels() || v.level_count > alloc.mip_levels() - v.base_level || v.first_layer >= alloc.layers() || v.layer_count > alloc.layers() - v.first_layer ||
          (alloc.texture_kind() == graphics::TextureKind::Texture3D && v.layer_count != alloc.layers())) [[unlikely]]
        return status::kInvalidParameter;
      v.kind = alloc.texture_kind();
      d.view = v;
      // (the texture view's plane of a depth buffer - the escape's texel-format word, which a texture's view has no other use for: 1 the stencil plane; DescriptorDesc::stencil)
      if (desc.texel_format > 1) [[unlikely]] return status::kInvalidParameter;
      if (desc.texel_format == 1) stencil = true;
      // (the most detailed level the view's lookups take - Direct3D's ResourceMinLODClamp: 0 or more, of the image's levels, a level past the view's last reading its last)
      if (!(desc.min_lod_clamp >= 0.0f && desc.min_lod_clamp <= 1000.0f)) [[unlikely]] return status::kInvalidParameter;
      d.min_lod_clamp = desc.min_lod_clamp;
    }
    d.allocation = a->allocation;
    if (stencil) {
      // (a view of the stencil plane: of a depth buffer read as a texture that has one)
      if (desc.kind != DescriptorKind::Srv || !alloc.is_depth() || alloc.desc().format != Format::D24S8) [[unlikely]] return status::kInvalidParameter;
      d.stencil = true;
    }
    if (desc.alternate) {
      // (an image's view only: the alternate is a 2D array of the same device, sampled)
      SharedPointer<AllocRec> alt = p->allocations.get(desc.alternate);
      if (!alt || alt->device != h->device) [[unlikely]] return status::kInvalidHandle;
      if (desc.kind != DescriptorKind::Srv || !alloc.is_image() || !alt->allocation->is_image() || !(alt->allocation->desc().flags & kAllocTexture) ||
          alt->allocation->texture_kind() != graphics::TextureKind::Texture2DArray) [[unlikely]]
        return status::kInvalidParameter;
      d.alternate = alt->allocation;
    }
  }
  return put_descriptor_locked(*h, index, d);
}

NtStatus Kernel::copy_descriptors(ProcessId pid, Handle destination, uint32_t destination_index, Handle source, uint32_t source_index, uint32_t count) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<HeapRec> to = p ? p->heaps.get(destination) : SharedPointer<HeapRec>(), from = p ? p->heaps.get(source) : SharedPointer<HeapRec>();
  if (!to || !from) [[unlikely]] return status::kInvalidHandle;
  settle_heap_locked(*p, *to);
  settle_heap_locked(*p, *from);
  if (to->heap->type() != from->heap->type() || count == 0 || destination_index > to->heap->count() || count > to->heap->count() - destination_index || source_index > from->heap->count() ||
      count > from->heap->count() - source_index) [[unlikely]]
    return status::kInvalidParameter;
  // (an overlap within one heap: copied the way memmove would)
  if (destination_index <= source_index) {
    for (uint32_t i = 0; i < count; ++i) to->heap->put(destination_index + i, Descriptor(from->heap->latest(source_index + i)));
  } else {
    for (uint32_t i = count; i-- > 0;) to->heap->put(destination_index + i, Descriptor(from->heap->latest(source_index + i)));
  }
  return status::kSuccess;
}

NtStatus Kernel::update_tile_mappings(ProcessId pid, Handle reserved, uint32_t first_tile, Handle heap, uint64_t heap_offset, uint32_t tile_count) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<AllocRec> r = p ? p->allocations.get(reserved) : SharedPointer<AllocRec>();
  if (!r) [[unlikely]] return status::kInvalidHandle;
  SharedPointer<Allocation> heap_allocation;
  if (heap) {
    SharedPointer<AllocRec> h = p->allocations.get(heap);
    if (!h || h->device != r->device) [[unlikely]] return status::kInvalidHandle;
    heap_allocation = h->allocation;
  }
  return r->allocation->manager().map_tiles(*r->allocation, first_tile, heap_allocation, heap_offset, tile_count);
}

NtStatus Kernel::set_mirror(ProcessId pid, Handle mirror, uint32_t mode, uint32_t channels, ArrayView<const Handle> sources, ArrayView<const uint32_t> subresources) {
  Entry g(*this);
  Process* p = find_process(pid);
  SharedPointer<AllocRec> m = p ? p->allocations.get(mirror) : SharedPointer<AllocRec>();
  if (!m) [[unlikely]] return status::kInvalidHandle;
  if (sources.size() > graphics::kMaxTextureLayers) [[unlikely]] return status::kInvalidParameter;
  List<SharedPointer<Allocation>> found(allocator_);
  for (const Handle h : sources) {
    SharedPointer<AllocRec> s = p->allocations.get(h);
    if (!s || s->device != m->device) [[unlikely]] return status::kInvalidHandle;
    if (!found.push_back(s->allocation)) [[unlikely]] return status::kNoMemory;
  }
  return m->allocation->manager().set_mirror(*m->allocation, ArrayView<const SharedPointer<Allocation>>(found.view().data(), found.count()), mode, channels, subresources);
}

// --- Video decoders -----------------------------------------------------------------------------------------------------------------------------------------------------

bool Kernel::video_decode_supported(uint32_t profile, uint32_t surface_format, uint32_t width, uint32_t height) const {
  // (the planes are 2D images: no bigger than the kernel's textures)
  if (profile >= hardware::kDxvaProfileCount || surface_format >= hardware::kDxvaSurfaceFormatCount || width > kMinTextureDimension || height > kMinTextureDimension) return false;
  return hardware::dxva_profile_supports(static_cast<hardware::DxvaProfile>(profile), static_cast<hardware::DxvaSurfaceFormat>(surface_format), width, height);
}

NtStatus Kernel::create_video_decoder(ProcessId pid, Handle device, const VideoDecoderDesc& desc, Handle* out) {
  *out = 0;
  Entry g(*this);
  Process* p = find_process(pid);
  if (!p || !p->devices.raw(device)) [[unlikely]] return status::kInvalidHandle;
  if (desc.surfaces == 0 || desc.surfaces > kMaxVideoDecodeSurfaces || desc.surface_format >= hardware::kDxvaSurfaceFormatCount) [[unlikely]] return status::kInvalidParameter;
  if (!video_decode_supported(desc.profile, desc.surface_format, desc.width, desc.height)) [[unlikely]] return status::kNotSupported;
  hardware::DxvaDecoderConfig config;
  config.profile = static_cast<hardware::DxvaProfile>(desc.profile);
  config.width = desc.width;
  config.height = desc.height;
  config.surfaces = desc.surfaces;
  config.surface = static_cast<hardware::DxvaSurfaceFormat>(desc.surface_format);
  UniquePointer<hardware::IDxvaDecoder> decoder = hardware::create_dxva_decoder(allocator_, config);
  if (!decoder) [[unlikely]] return status::kNoMemory;
  SharedPointer<VideoDecoderRec> rec = SharedPointer<VideoDecoderRec>::make(allocator_);
  if (!rec) [[unlikely]] return status::kNoMemory;
  rec->decoder = SharedPointer<VideoDecoderObject>::make(allocator_, util::move(decoder), desc);
  if (!rec->decoder) [[unlikely]] return status::kNoMemory;
  rec->device = device;
  *out = p->video_decoders.insert(rec);
  return *out ? status::kSuccess : status::kInsufficientResources;
}

NtStatus Kernel::destroy_video_decoder(ProcessId pid, Handle decoder) {
  Entry g(*this);
  Process* p = find_process(pid);
  return p && p->video_decoders.remove(decoder) ? status::kSuccess : status::kInvalidHandle;
}

NtStatus Kernel::destroy_shader(ProcessId pid, Handle shader) {
  Entry g(*this);
  Process* p = find_process(pid);
  return p && p->shaders.remove(shader) ? status::kSuccess : status::kInvalidHandle;
}

NtStatus Kernel::destroy_pipeline(ProcessId pid, Handle pipeline) {
  Entry g(*this);
  Process* p = find_process(pid);
  return p && p->pipelines.remove(pipeline) ? status::kSuccess : status::kInvalidHandle;
}

// The WriteDescriptors escape from its heap word on: one look for the heap for all of them.
NtStatus Kernel::write_descriptors_locked(ProcessId pid, ConstByteView request) {
  ByteReader in(request);
  const Handle heap = in.le32();
  const uint32_t count = in.le32();
  if (!in.ok() || count > 4096) [[unlikely]] return status::kInvalidParameter;
  Process* p = find_process(pid);
  SharedPointer<HeapRec> h = p ? p->heaps.get(heap) : SharedPointer<HeapRec>();
  if (!h) [[unlikely]] return status::kInvalidHandle;
  // Streams queued before this read the heap when they run: with all of them in one context's queue the descriptors go into that queue behind them (those
  // written before one that is refused, too, as without a queue); otherwise the streams run first.
  struct Batch {
    Kernel& k;
    Adapter* adapter = nullptr;
    ContextObject* user = nullptr;
    SharedPointer<DescriptorHeapObject> heap;
    UniquePointer<Submission> batch;
    ~Batch() {
      k.descriptor_batch_ = nullptr;
      if (!batch || batch->descriptors.count() == 0) return;
      k.make_room_locked(*adapter, *user, 0);
      if (adapter->queue_descriptors(*user, heap, batch) == status::kSuccess) {
        k.queued_locked();
        return;
      }
      // (the queue does not take them - it is full behind a fence, or the context is lost: the streams that can run do, and the descriptors go in now)
      if (adapter->pump_for_heap(*heap) && k.hook_) k.hook_->wake();
      if (!batch) return;   // (gone with a queue that could not grow)
      for (const QueuedDescriptor& q : batch->descriptors.view())
        if (q.index < heap->count()) heap->put_running(q.index, q.descriptor);
    }
  } queued{*this};
  if (Adapter* adapter = heap_adapter_locked(*p, *h); adapter && adapter->heap_in_use(*h->heap)) {
    queued.adapter = adapter;
    queued.user = adapter->sole_heap_user(*h->heap);
    queued.heap = h->heap;
    if (queued.user) queued.batch = adapter->new_descriptor_batch();
    if (queued.batch) descriptor_batch_ = queued.batch.get();
    else if (adapter->pump_for_heap(*h->heap) && hook_) hook_->wake();
  }
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t index = in.le32(), kind_word = in.le32(), allocation = in.le32(), off_lo = in.le32(), off_hi = in.le32(), size_lo = in.le32(), size_hi = in.le32();
    const uint32_t filter = in.le32(), au = in.le32(), av = in.le32(), mip = in.le32(), bias = in.le32(), min_lod = in.le32(), max_lod = in.le32();
    DescriptorDesc d;
    // (kDescriptorSamplerExtras in the kind word: six more words follow, a sampler's anisotropy, whether its border colour is its own, and the colour's r, g, b, a)
    const uint32_t kind = kind_word & ~kDescriptorSamplerExtras;
    if (kind_word & kDescriptorSamplerExtras) {
      const uint32_t anisotropy = in.le32(), custom = in.le32();
      for (float& c : d.sampler.border_rgba) c = bits_float(in.le32());
      if (!in.ok() || anisotropy < 1 || anisotropy > graphics::kMaxAnisotropy || custom > 1) [[unlikely]] return status::kInvalidParameter;
      d.sampler.max_anisotropy = static_cast<uint8_t>(anisotropy);
      d.sampler.custom_border = custom != 0;
    }
    graphics::BorderColor no_border;
    if (!in.ok() || kind > static_cast<uint32_t>(DescriptorKind::UavTexture) || !decode_filter_word(filter, &d.sampler) || !decode_address_word(au, &d.sampler.address_u, &d.sampler.border) ||
        !decode_address_word(av, &d.sampler.address_v, &no_border) || mip > 2) [[unlikely]]
      return status::kInvalidParameter;
    d.kind = static_cast<DescriptorKind>(kind);
    d.allocation = allocation;
    d.offset = off_lo | (uint64_t{off_hi} << 32);
    d.size = size_lo | (uint64_t{size_hi} << 32);
    d.sampler.mip_filter = static_cast<graphics::MipFilter>(mip);
    d.sampler.lod_bias = bits_float(bias);
    d.sampler.min_lod = bits_float(min_lod);
    d.sampler.max_lod = bits_float(max_lod);
    // (a texture's view has no range: its size word names the array image a shader that declares one reads instead - Descriptor::alternate)
    if (d.kind == DescriptorKind::Srv && size_hi == 0xFFFFFFFFu) {
      d.alternate = size_lo;
      d.size = 0;
    }
    // (a sampler: the offset's low word is its comparison, a graphics::CompareOp - SampleCmp, GatherCmp -; nothing for the others, whose offsets are buffers' ranges - or a
    // texture's view: its levels and layers, DescriptorDesc::view)
    if (d.kind == DescriptorKind::Sampler) {
      if (off_lo > static_cast<uint32_t>(graphics::CompareOp::Always) || off_hi) [[unlikely]] return status::kInvalidParameter;
      d.sampler.compare = static_cast<graphics::CompareOp>(off_lo);
      d.offset = 0;
    }
    // (a view of a buffer has no sampler: those words are the view's element format - typed views - and an unordered access view's counter, its buffer and offset; a texture's
    // view has no sampler either: its element-format word is the plane of a depth buffer it reads, 1 the stencil - write_descriptor)
    if (d.kind == DescriptorKind::Srv || d.kind == DescriptorKind::Uav) {
      d.texel_format = bias;
      d.counter = min_lod;
      d.counter_offset = max_lod;
      if (d.kind == DescriptorKind::Srv) d.min_lod_clamp = bits_float(min_lod);   // (a texture's view: its min_lod word is the clamp; a buffer's is 0)
      d.sampler.lod_bias = d.sampler.min_lod = 0.0f;
      d.sampler.max_lod = 1000.0f;
    }
    // (a texture's unordered access view: the level, the first layer and the layer count)
    if (d.kind == DescriptorKind::UavTexture) {
      d.image.level = off_lo, d.image.first_layer = off_hi, d.image.layer_count = size_lo;
      d.view_format = size_hi;   // (the view's format: 0, the allocation's own)
      d.offset = d.size = 0;
    }
    const NtStatus st = write_descriptor_locked(*p, *h, index, d);
    if (st != status::kSuccess) [[unlikely]] return st;
  }
  return in.at_end() ? status::kSuccess : status::kInvalidParameter;
}

NtStatus Kernel::escape_d3d12(ProcessId pid, Handle device, uint32_t op, ByteReader& in, ByteWriter& out, ByteView reply, const SharedPointer<ByteBuffer>* owner) {
  switch (static_cast<EscapeOp>(op)) {
    case EscapeOp::CreateRootSignature: {
      const uint32_t bytes = in.le32();
      ConstByteView blob = in.take(bytes);
      if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
      if (reply.size() < 4) return status::kBufferTooSmall;
      Handle h = 0;
      const NtStatus st = create_root_signature(pid, device, blob, &h);
      if (st == status::kSuccess) out.le32(h);
      return st;
    }
    case EscapeOp::CreateVideoDecoder: {
      VideoDecoderDesc desc;
      desc.profile = in.le32();
      desc.width = in.le32();
      desc.height = in.le32();
      desc.surfaces = in.le32();
      desc.surface_format = in.le32();
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      if (reply.size() < 4) return status::kBufferTooSmall;
      Handle h = 0;
      const NtStatus st = create_video_decoder(pid, device, desc, &h);
      if (st == status::kSuccess) out.le32(h);
      return st;
    }
    case EscapeOp::DestroyVideoDecoder: {
      const Handle h = in.le32();
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      return destroy_video_decoder(pid, h);
    }
    case EscapeOp::QueryVideoDecodeSupport: {
      const uint32_t profile = in.le32(), surface_format = in.le32(), width = in.le32(), height = in.le32();
      if (!in.ok() || !in.at_end() || surface_format >= hardware::kDxvaSurfaceFormatCount) [[unlikely]] return status::kInvalidParameter;
      if (reply.size() < 4) return status::kBufferTooSmall;
      out.le32(video_decode_supported(profile, surface_format, width, height) ? 1u : 0u);
      return status::kSuccess;
    }
    case EscapeOp::DestroyRootSignature:
    case EscapeOp::DestroyDescriptorHeap: {
      const Handle h = in.le32();
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      return static_cast<EscapeOp>(op) == EscapeOp::DestroyRootSignature ? destroy_root_signature(pid, h) : destroy_descriptor_heap(pid, h);
    }
    case EscapeOp::CreateDescriptorHeap: {
      const uint32_t type = in.le32(), count = in.le32();
      if (!in.ok() || !in.at_end() || type > 1) [[unlikely]] return status::kInvalidParameter;
      if (reply.size() < 4) return status::kBufferTooSmall;
      Handle h = 0;
      const NtStatus st = create_descriptor_heap(pid, device, static_cast<DescriptorHeapType>(type), count, &h);
      if (st == status::kSuccess) out.le32(h);
      return st;
    }
    case EscapeOp::WriteDescriptors: {
      const ConstByteView request = in.take(in.remaining());
      ByteReader head(request);
      (void)head.le32();
      const uint32_t count = head.le32();
      if (!head.ok() || count > 4096) [[unlikely]] return status::kInvalidParameter;
      if (count == 0) return head.at_end() ? status::kSuccess : status::kInvalidParameter;
      // (handed over like a stream when there is a signal's thread - Kernel::set_work_signal: a Direct3D 11 program writes tens of thousands a frame, in some
      // forty calls, and each stood at the lock for the rest of a piece of work)
      if (deferring()) {
        UniquePointer<Deferred> d = UniquePointer<Deferred>::make(allocator_, allocator_);
        if (d && d->bytes.append(request)) {
          d->kind = Deferred::Kind::Descriptors;
          d->pid = pid;
          d->cost = request.size();
          if (defer(d)) return status::kSuccess;
        }
      }
      Entry g(*this);
      return write_descriptors_locked(pid, request);
    }
    case EscapeOp::CopyDescriptors: {
      const Handle dst = in.le32();
      const uint32_t dst_index = in.le32();
      const Handle src = in.le32();
      const uint32_t src_index = in.le32(), count = in.le32();
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      return copy_descriptors(pid, dst, dst_index, src, src_index, count);
    }
    case EscapeOp::UpdateTileMappings: {
      const Handle reserved = in.le32();
      const uint32_t first = in.le32();
      const Handle heap = in.le32();
      const uint32_t lo = in.le32(), hi = in.le32(), count = in.le32();
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      return update_tile_mappings(pid, reserved, first, heap, lo | (uint64_t{hi} << 32), count);
    }
    case EscapeOp::SetMirror: {
      const Handle mirror = in.le32();
      const uint32_t mode = in.le32(), channels = in.le32(), count = in.le32();
      if (!in.ok() || count > graphics::kMaxTextureLayers * 16) [[unlikely]] return status::kInvalidParameter;   // (a mirror's subresources: its layers - at most kMaxTextureLayers - at each of its levels)
      List<Handle> sources(allocator_);
      List<uint32_t> subresources(allocator_);
      for (uint32_t i = 0; i < count; ++i)
        if (!sources.push_back(in.le32())) [[unlikely]] return status::kNoMemory;
      // (optionally the subresource of each source)
      if (in.ok() && !in.at_end())
        for (uint32_t i = 0; i < count; ++i)
          if (!subresources.push_back(in.le32())) [[unlikely]] return status::kNoMemory;
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      return set_mirror(pid, mirror, mode, channels, ArrayView<const Handle>(sources.view().data(), sources.count()),
                        ArrayView<const uint32_t>(subresources.view().data(), subresources.count()));
    }
    case EscapeOp::QueryStreamOutput: {
      const Handle allocation = in.le32();
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      if (reply.size() < 8) return status::kBufferTooSmall;
      uint64_t offset = 0;
      const NtStatus st = query_stream_output(pid, allocation, &offset);
      if (st == status::kSuccess) {
        out.le32(static_cast<uint32_t>(offset));
        out.le32(static_cast<uint32_t>(offset >> 32));
      }
      return st;
    }
    case EscapeOp::ReadBuffers: {
      const uint32_t count = in.le32();
      // (what follows the ranges is the room the caller left for the bytes read: the reply goes into the request's own buffer, so a request is as long as its reply)
      if (!in.ok() || count == 0 || count > kMaxAllocationList || in.remaining() / 16 < count) [[unlikely]] return status::kInvalidParameter;
      List<BufferRead> reads(allocator_);
      for (uint32_t i = 0; i < count; ++i) {
        BufferRead r;
        r.allocation = in.le32();
        r.offset = in.le64();
        r.size = in.le32();
        if (!reads.push_back(r)) [[unlikely]] return status::kNoMemory;
      }
      if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
      return read_buffers(pid, reads.view(), out);
    }
    case EscapeOp::WriteBuffers: {
      const uint32_t count = in.le32();
      if (!in.ok() || count == 0 || count > kMaxAllocationList || in.remaining() / 16 < count) [[unlikely]] return status::kInvalidParameter;
      List<BufferWrite> writes(allocator_);
      List<uint32_t> sizes(allocator_);
      for (uint32_t i = 0; i < count; ++i) {
        BufferWrite w;
        w.allocation = in.le32();
        w.offset = in.le64();
        const uint32_t size = in.le32();
        if (!writes.push_back(w) || !sizes.push_back(size)) [[unlikely]] return status::kNoMemory;
      }
      for (uint32_t i = 0; i < count; ++i) {
        writes[i].bytes = in.take(sizes[i]);
        in.skip((4 - sizes[i] % 4) % 4);
      }
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      return write_buffers(pid, writes.view(), owner);
    }
    case EscapeOp::QuerySync: {
      const Handle sync = in.le32();
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      if (reply.size() < 8) return status::kBufferTooSmall;
      uint64_t value = 0;
      const NtStatus st = query_sync(pid, sync, &value);
      if (st == status::kSuccess) {
        out.le32(static_cast<uint32_t>(value));
        out.le32(static_cast<uint32_t>(value >> 32));
      }
      return st;
    }
    case EscapeOp::SetContextRealtime: {
      const Handle context = in.le32();
      const uint32_t on = in.le32();
      if (!in.ok() || !in.at_end() || on > 1) [[unlikely]] return status::kInvalidParameter;
      return set_context_realtime(pid, context, on != 0);
    }
    default: return status::kNotSupported;
  }
}

NtStatus Kernel::escape(ProcessId pid, Handle device, ConstByteView request, ByteView reply, uint32_t* reply_bytes, const SharedPointer<ByteBuffer>* owner) {
  {
    // (the Direct3D 12 operations call the public methods, which take the lock themselves)
    ByteReader peek(request);
    const uint32_t first = peek.le32();
    if (peek.ok() && first >= static_cast<uint32_t>(EscapeOp::CreateRootSignature)) {
      *reply_bytes = 0;
      ByteWriter w(reply);
      const NtStatus st = escape_d3d12(pid, device, first, peek, w, reply, owner);
      if (st != status::kSuccess) [[unlikely]] return st;
      if (!w.ok()) return status::kBufferTooSmall;
      *reply_bytes = static_cast<uint32_t>(w.position());
      return status::kSuccess;
    }
  }
  Entry g(*this);
  Process* p = find_process(pid);
  DeviceObject* d = p ? p->devices.raw(device) : nullptr;
  if (!d) [[unlikely]] return status::kInvalidHandle;
  *reply_bytes = 0;
  ByteReader in(request);
  ByteWriter out(reply);
  const uint32_t op = in.le32();
  if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
  switch (static_cast<EscapeOp>(op)) {
    case EscapeOp::CreateShader: {
      ShaderDesc desc;
      // (the kind is the low byte; above it, for Dxbc, the register its constant buffers begin at: ShaderDesc::constant_base)
      const uint32_t kind_word = in.le32(), stage = in.le32(), bytes = in.le32();
      const uint32_t kind = kind_word & 0xFF;
      if (!in.ok() || kind > static_cast<uint32_t>(ShaderKind::Dxbc) || stage > 5) [[unlikely]] return status::kInvalidParameter;
      if ((kind_word >> 8) != 0 && kind != static_cast<uint32_t>(ShaderKind::Dxbc)) [[unlikely]] return status::kInvalidParameter;
      desc.kind = static_cast<ShaderKind>(kind);
      desc.constant_base = kind_word >> 8;
      desc.stage = static_cast<graphics::ShaderStage>(stage);
      desc.code = in.take(bytes);
      if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
      // (the tagged parts after the code: kShaderBoundConstantsTag, the bound constant buffers of a Dxbc shader - each part at most once)
      bool have_bound = false;
      while (!in.at_end()) {
        const uint32_t tag = in.le32();
        if (!in.ok() || tag != kShaderBoundConstantsTag || have_bound || kind != static_cast<uint32_t>(ShaderKind::Dxbc)) [[unlikely]] return status::kInvalidParameter;
        desc.bound_constant_buffers = in.le32();
        if (!in.ok() || desc.bound_constant_buffers == 0 || (desc.bound_constant_buffers >> graphics::kMaxBoundConstantBuffers) != 0) [[unlikely]] return status::kInvalidParameter;
        have_bound = true;
      }
      if (reply.size() < 4) return status::kBufferTooSmall;
      Handle h = 0;
      const NtStatus st = create_shader_locked(*p, device, desc, &h);
      if (st != status::kSuccess) [[unlikely]] return st;
      out.le32(h);
      break;
    }
    case EscapeOp::CreatePipeline: {
      PipelineDesc desc;
      desc.vertex_shader = in.le32();
      desc.fragment_shader = in.le32();
      desc.vertex_stride = in.le32();
      desc.attribute_count = in.le32();
      desc.varying_count = in.le32();
      desc.texture_count = in.le32();
      const uint32_t cull = in.le32(), front = in.le32(), flags = in.le32();
      for (uint32_t ai = 0; ai < 4; ++ai) {      // (the first four attributes are in the base layout; more come in the last, optional part)
        graphics::VertexAttribute& a = desc.attributes[ai];
        a.location = in.le32();
        const uint32_t format = in.le32();
        a.offset = in.le32();
        if (format >= graphics::kVertexFormatCount) [[unlikely]] return status::kInvalidParameter;
        a.format = static_cast<graphics::VertexFormat>(format);
      }
      const uint32_t enable = in.le32(), compare = in.le32(), fail = in.le32(), depth_fail = in.le32(), pass = in.le32();
      const uint32_t compare_mask = in.le32(), write_mask = in.le32(), reference = in.le32();
      constexpr uint32_t kLastFactor = graphics::kBlendFactorCount - 1;
      // Optional trailing words (the state of Direct3D 10): depth_compare, then blend custom, enable, the four factors, the two ops, the write mask, and a bit per attribute for
      // per_instance (then the number of colour outputs, then independent blending). Their absence is the base state.
      if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
      if (!in.at_end()) {
        const uint32_t depth_compare = in.le32(), custom = in.le32(), blend_enable = in.le32(), sc = in.le32(), dc = in.le32(), sa = in.le32(), da = in.le32(), cop = in.le32(), aop = in.le32(),
                       mask = in.le32(), instance_bits = in.le32();
        if (!in.ok() || depth_compare > 7 || custom > 1 || blend_enable > 1 || sc > kLastFactor || dc > kLastFactor || sa > kLastFactor || da > kLastFactor || cop > 4 || aop > 4 || mask > 15 || instance_bits > 15) [[unlikely]] return status::kInvalidParameter;
        desc.depth_compare = static_cast<graphics::CompareOp>(depth_compare);
        desc.blend.custom = custom != 0, desc.blend.enable = blend_enable != 0;
        desc.blend.src_color = static_cast<graphics::BlendFactor>(sc), desc.blend.dst_color = static_cast<graphics::BlendFactor>(dc);
        desc.blend.src_alpha = static_cast<graphics::BlendFactor>(sa), desc.blend.dst_alpha = static_cast<graphics::BlendFactor>(da);
        desc.blend.color_op = static_cast<graphics::BlendOp>(cop), desc.blend.alpha_op = static_cast<graphics::BlendOp>(aop);
        desc.blend.write_mask = static_cast<uint8_t>(mask);
        for (uint32_t i = 0; i < 4; ++i) desc.attributes[i].per_instance = (instance_bits >> i) & 1;
        if (!in.at_end()) {   // (and, after that, the number of colour outputs)
          desc.color_target_count = in.le32();
          if (!in.ok() || desc.color_target_count == 0 || desc.color_target_count > graphics::kMaxColorTargets) [[unlikely]] return status::kInvalidParameter;
          if (!in.at_end()) {   // (and, after that, independent blending: a flag, then for targets 1 .. 3 the nine words of the blend state)
            const uint32_t independent = in.le32();
            if (!in.ok() || independent > 1) [[unlikely]] return status::kInvalidParameter;
            desc.independent_blend = independent != 0;
            for (uint32_t ti = 0; ti < 3; ++ti) {
              graphics::BlendState& t = desc.target_blend[ti];
              const uint32_t tc = in.le32(), te = in.le32(), tsc = in.le32(), tdc = in.le32(), tsa = in.le32(), tda = in.le32(), tcop = in.le32(), taop = in.le32(), tmask = in.le32();
              if (!in.ok() || tc > 1 || te > 1 || tsc > kLastFactor || tdc > kLastFactor || tsa > kLastFactor || tda > kLastFactor || tcop > 4 || taop > 4 || tmask > 15) [[unlikely]] return status::kInvalidParameter;
              t.custom = tc != 0, t.enable = te != 0;
              t.src_color = static_cast<graphics::BlendFactor>(tsc), t.dst_color = static_cast<graphics::BlendFactor>(tdc);
              t.src_alpha = static_cast<graphics::BlendFactor>(tsa), t.dst_alpha = static_cast<graphics::BlendFactor>(tda);
              t.color_op = static_cast<graphics::BlendOp>(tcop), t.alpha_op = static_cast<graphics::BlendOp>(taop);
              t.write_mask = static_cast<uint8_t>(tmask);
            }
            if (!in.at_end()) {   // (and, after that, whether coverage is per sample)
              const uint32_t multisample = in.le32();
              if (!in.ok() || multisample > 3) [[unlikely]] return status::kInvalidParameter;   // (bit 0: coverage per sample, bit 1: alpha to coverage)
              desc.multisample = (multisample & 1) != 0;
              desc.alpha_to_coverage = (multisample & 2) != 0;
              if (!in.at_end()) {   // (and, after that, a geometry shader, then a hull and a domain shader)
                desc.geometry_shader = in.le32();
                if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
                if (!in.at_end()) {
                  desc.hull_shader = in.le32();
                  desc.domain_shader = in.le32();
                  if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
                  if (!in.at_end()) {   // (and, after that, stream output: the entry count, and if there are entries the rasterized stream (-1: none), the strides, then the entries)
                    const uint32_t entries = in.le32();
                    if (!in.ok() || entries > graphics::kMaxStreamOutputEntries) [[unlikely]] return status::kInvalidParameter;
                    if (entries) {
                      desc.rasterized_stream = static_cast<int32_t>(in.le32());
                      for (uint32_t& stride : desc.stream_output_stride) stride = in.le32();
                      for (uint32_t e = 0; e < entries; ++e) {
                        const uint32_t packed = in.le32(), buffer = in.le32();
                        if (!in.ok() || buffer >= graphics::kMaxStreamOutputBuffers) [[unlikely]] return status::kInvalidParameter;
                        graphics::StreamOutputEntry& entry = desc.stream_output[e];
                        entry.stream = static_cast<uint8_t>(packed), entry.output = static_cast<uint8_t>(packed >> 8), entry.start_component = static_cast<uint8_t>(packed >> 16);
                        entry.component_count = static_cast<uint8_t>(packed >> 24), entry.buffer = static_cast<uint8_t>(buffer);
                      }
                    }
                    if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
                    desc.stream_output_count = entries;
                    if (!in.at_end()) {   // (and, after that, the vertex layout beyond four attributes and one vertex buffer, and the blend state of targets 4 .. 7)
                      const uint32_t extra = in.le32();
                      if (!in.ok() || extra > graphics::kMaxVertexAttributes - 4) [[unlikely]] return status::kInvalidParameter;
                      for (uint32_t k = 0; k < extra; ++k) {
                        graphics::VertexAttribute& a = desc.attributes[4 + k];
                        a.location = in.le32();
                        const uint32_t packed = in.le32();      // format | slot << 8
                        a.offset = in.le32();
                        if ((packed & 0xFF) >= graphics::kVertexFormatCount || (packed >> 8) >= graphics::kMaxVertexBuffers) [[unlikely]] return status::kInvalidParameter;
                        a.format = static_cast<graphics::VertexFormat>(packed & 0xFF);
                        a.slot = static_cast<uint8_t>(packed >> 8);
                      }
                      const uint32_t instance_high = in.le32(), slots_low = in.le32(), strides = in.le32();      // (per_instance of the extra attributes, the slots of the first four: 4 bits each)
                      if (!in.ok() || strides >= graphics::kMaxVertexBuffers) [[unlikely]] return status::kInvalidParameter;
                      for (uint32_t k = 0; k < extra; ++k) desc.attributes[4 + k].per_instance = (instance_high >> k) & 1;
                      for (uint32_t k = 0; k < 4; ++k) {
                        desc.attributes[k].slot = static_cast<uint8_t>((slots_low >> (4 * k)) & 0xF);
                        if (desc.attributes[k].slot >= graphics::kMaxVertexBuffers) [[unlikely]] return status::kInvalidParameter;
                      }
                      for (uint32_t k = 1; k <= strides; ++k) desc.slot_strides[k] = in.le32();
                      const uint32_t more_blends = in.le32();
                      if (!in.ok() || more_blends > graphics::kMaxColorTargets - 4) [[unlikely]] return status::kInvalidParameter;
                      for (uint32_t k = 0; k < more_blends; ++k) {
                        graphics::BlendState& t = desc.target_blend[3 + k];
                        const uint32_t tc = in.le32(), te = in.le32(), tsc = in.le32(), tdc = in.le32(), tsa = in.le32(), tda = in.le32(), tcop = in.le32(), taop = in.le32(), tmask = in.le32();
                        if (!in.ok() || tc > 1 || te > 1 || tsc > kLastFactor || tdc > kLastFactor || tsa > kLastFactor || tda > kLastFactor || tcop > 4 || taop > 4 || tmask > 15) [[unlikely]] return status::kInvalidParameter;
                        t.custom = tc != 0, t.enable = te != 0;
                        t.src_color = static_cast<graphics::BlendFactor>(tsc), t.dst_color = static_cast<graphics::BlendFactor>(tdc);
                        t.src_alpha = static_cast<graphics::BlendFactor>(tsa), t.dst_alpha = static_cast<graphics::BlendFactor>(tda);
                        t.color_op = static_cast<graphics::BlendOp>(tcop), t.alpha_op = static_cast<graphics::BlendOp>(taop);
                        t.write_mask = static_cast<uint8_t>(tmask);
                      }
                      if (!in.at_end()) {   // (and, after that, the colour of the constant blend factors: red, green, blue, alpha as floats; every target's)
                        float constant[4];
                        for (float& c : constant) {
                          const uint32_t bits = in.le32();
                          __builtin_memcpy(&c, &bits, 4);
                          if (c != c) [[unlikely]] return status::kInvalidParameter;      // (NaN)
                        }
                        if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
                        for (uint32_t c = 0; c < 4; ++c) {
                          desc.blend.constant[c] = constant[c];
                          for (graphics::BlendState& t : desc.target_blend) t.constant[c] = constant[c];
                        }
                        // (and, after that, tagged parts in any order, each at most once: a tag, the count of the words that follow, the words)
                        bool seen_raster = false, seen_step_rates = false, seen_lines = false, seen_forced = false, seen_gl = false, seen_gl_bias = false;
                        while (!in.at_end()) {
                          const uint32_t tag = in.le32(), words = in.le32();
                          if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
                          if (tag == kPipelineLineTag) {
                            // kPipelineLineTag: how the lines are drawn (graphics::LineMode)
                            const uint32_t mode = in.le32();
                            if (seen_lines || words != kPipelineLineWords || !in.ok() || mode > static_cast<uint32_t>(graphics::LineMode::QuadrilateralNarrow)) [[unlikely]] return status::kInvalidParameter;
                            seen_lines = true;
                            desc.line_mode = static_cast<graphics::LineMode>(mode);
                            continue;
                          }
                          if (tag == kPipelineForcedSamplesTag) {
                            // kPipelineForcedSamplesTag: the forced sample count (0 not forced, else 1, 2, 4, 8 or 16)
                            const uint32_t count = in.le32();
                            if (seen_forced || words != kPipelineForcedSamplesWords || !in.ok() || count > 16 || (count & (count - 1)) != 0) [[unlikely]] return status::kInvalidParameter;
                            seen_forced = true;
                            desc.forced_samples = count;
                            continue;
                          }
                          if (tag == kPipelineGlRasterTag) {
                            // kPipelineGlRasterTag: provoking vertex, sized points (on, size, least, greatest, origin), the back faces' own fill mode (on, mode)
                            const uint32_t provoking = in.le32(), sized = in.le32(), size = in.le32(), least = in.le32(), greatest = in.le32(), origin = in.le32();
                            const uint32_t back = in.le32(), back_mode = in.le32();
                            if (seen_gl || words != kPipelineGlRasterWords || !in.ok() || provoking > 1 || sized > 1 || origin > 1 || back > 1 || back_mode >= graphics::kFillModeCount) [[unlikely]]
                              return status::kInvalidParameter;
                            graphics::PointState points;
                            points.enable = sized != 0, points.lower_left = origin != 0;
                            __builtin_memcpy(&points.size, &size, 4);
                            __builtin_memcpy(&points.min_size, &least, 4);
                            __builtin_memcpy(&points.max_size, &greatest, 4);
                            if (!(points.size >= 0.0f && points.size <= graphics::kMaxPointSize && points.min_size >= 0.0f && points.max_size >= points.min_size &&
                                  points.max_size <= graphics::kMaxPointSize)) [[unlikely]]   // (NaNs and sizes out of range)
                              return status::kInvalidParameter;
                            seen_gl = true;
                            desc.provoking_last = provoking != 0;
                            desc.points = points;
                            desc.separate_back_fill = back != 0;
                            desc.back_fill_mode = static_cast<graphics::FillMode>(back_mode);
                            continue;
                          }
                          if (tag == kPipelineGlBiasTag) {
                            // kPipelineGlBiasTag: OpenGL polygon offset (modes, units and factor as float bits)
                            const uint32_t modes = in.le32(), units = in.le32(), factor = in.le32();
                            if (seen_gl_bias || words != kPipelineGlBiasWords || !in.ok() || (modes & ~7u) != 0) [[unlikely]] return status::kInvalidParameter;
                            seen_gl_bias = true;
                            desc.depth_bias_modes = static_cast<uint8_t>(modes);
                            __builtin_memcpy(&desc.depth_bias_units, &units, 4);
                            __builtin_memcpy(&desc.depth_bias_factor, &factor, 4);
                            continue;
                          }
                          if (tag == kPipelineStepRateTag) {
                            // kPipelineStepRateTag: the step rates of the per-instance attributes, a word for each attribute from the first (a per-vertex one's is 0)
                            if (seen_step_rates || words > desc.attribute_count || words > graphics::kMaxVertexAttributes) [[unlikely]] return status::kInvalidParameter;
                            seen_step_rates = true;
                            for (uint32_t k = 0; k < words; ++k) {
                              const uint32_t rate = in.le32();
                              if (!in.ok() || (!desc.attributes[k].per_instance && rate != 0)) [[unlikely]] return status::kInvalidParameter;
                              if (desc.attributes[k].per_instance) desc.attributes[k].step_rate = rate;
                            }
                            continue;
                          }
                          if (tag != kPipelineRasterTag || words != kPipelineRasterWords || seen_raster) [[unlikely]] return status::kInvalidParameter;
                          seen_raster = true;
                          // kPipelineRasterTag: fill mode, depth clip, depth bias (constant, slope and clamp as float bits, the format's bits), the back faces' stencil state (separate, compare,
                          // fail, depth fail, pass, compare mask, write mask), logic operation (enable, op), the back faces' stencil reference (with separate)
                          const uint32_t fill = in.le32(), clip = in.le32(), bias = in.le32(), slope = in.le32(), clamp = in.le32(), bits = in.le32();
                          const uint32_t separate = in.le32(), bcompare = in.le32(), bfail = in.le32(), bdepth_fail = in.le32(), bpass = in.le32(), bcompare_mask = in.le32(), bwrite_mask = in.le32();
                          const uint32_t logic = in.le32(), logic_op = in.le32(), breference = in.le32();
                          if (!in.ok() || fill >= graphics::kFillModeCount || clip > 1 || (bits != 0 && bits != 16 && bits != 24) || separate > 1 || bcompare > 7 || bfail > 7 || bdepth_fail > 7 || bpass > 7 || bcompare_mask > 255 ||
                              bwrite_mask > 255 || logic > 1 || logic_op >= graphics::kLogicOpCount || breference > 255) [[unlikely]]
                            return status::kInvalidParameter;
                          desc.fill_mode = static_cast<graphics::FillMode>(fill);
                          desc.depth_clip = clip != 0;
                          __builtin_memcpy(&desc.depth_bias.constant, &bias, 4);   // (a float: Direct3D 12's RASTERIZER1/2 bias, or the integer one of the others as a float)
                          __builtin_memcpy(&desc.depth_bias.slope, &slope, 4);
                          __builtin_memcpy(&desc.depth_bias.clamp, &clamp, 4);
                          desc.depth_bias.unorm_bits = static_cast<uint8_t>(bits);
                          desc.separate_back_stencil = separate != 0;
                          desc.back_stencil.compare = static_cast<graphics::CompareOp>(bcompare);
                          desc.back_stencil.fail_op = static_cast<graphics::StencilOp>(bfail);
                          desc.back_stencil.depth_fail_op = static_cast<graphics::StencilOp>(bdepth_fail);
                          desc.back_stencil.pass_op = static_cast<graphics::StencilOp>(bpass);
                          desc.back_stencil.compare_mask = static_cast<uint8_t>(bcompare_mask);
                          desc.back_stencil.write_mask = static_cast<uint8_t>(bwrite_mask);
                          desc.back_stencil.reference = static_cast<uint8_t>(breference);
                          desc.logic_op_enable = logic != 0;
                          desc.logic_op = static_cast<graphics::LogicOp>(logic_op);
                        }
                      }
                    }
                  }
                }
              }
            }
          }
        }
      }
      if (!in.ok() || !in.at_end() || (cull & ~kCullConservative) > 2 || front > 1 || compare > 7 || fail > 7 || depth_fail > 7 || pass > 7 || compare_mask > 255 || write_mask > 255 || reference > 255 || enable > 1) [[unlikely]]
        return status::kInvalidParameter;
      if (reply.size() < 4) return status::kBufferTooSmall;
      desc.cull_mode = static_cast<graphics::CullMode>(cull & ~kCullConservative);
      desc.conservative = (cull & kCullConservative) != 0;
      desc.front_face = static_cast<graphics::FrontFace>(front);
      desc.depth_test = (flags & 1) != 0;
      desc.depth_write = (flags & 2) != 0;
      desc.alpha_blend = (flags & 4) != 0;
      desc.stand_in_fragment = (flags & kPipelineFlagStandInFragment) != 0;
      desc.stencil.enable = enable != 0;
      desc.stencil.compare = static_cast<graphics::CompareOp>(compare);
      desc.stencil.fail_op = static_cast<graphics::StencilOp>(fail);
      desc.stencil.depth_fail_op = static_cast<graphics::StencilOp>(depth_fail);
      desc.stencil.pass_op = static_cast<graphics::StencilOp>(pass);
      desc.stencil.compare_mask = static_cast<uint8_t>(compare_mask);
      desc.stencil.write_mask = static_cast<uint8_t>(write_mask);
      desc.stencil.reference = static_cast<uint8_t>(reference);
      Handle h = 0;
      const NtStatus st = create_pipeline_locked(*p, device, desc, &h);
      if (st != status::kSuccess) [[unlikely]] return st;
      out.le32(h);
      break;
    }
    case EscapeOp::CreateComputePipeline: {
      PipelineDesc desc;
      desc.compute_shader = in.le32();
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      if (reply.size() < 4) return status::kBufferTooSmall;
      Handle h = 0;
      const NtStatus st = create_pipeline_locked(*p, device, desc, &h);
      if (st != status::kSuccess) [[unlikely]] return st;
      out.le32(h);
      break;
    }
    case EscapeOp::DestroyShader:
    case EscapeOp::DestroyPipeline: {
      const Handle h = in.le32();
      if (!in.ok() || !in.at_end()) [[unlikely]] return status::kInvalidParameter;
      const bool removed = static_cast<EscapeOp>(op) == EscapeOp::DestroyShader ? p->shaders.remove(h) : p->pipelines.remove(h);
      return removed ? status::kSuccess : status::kInvalidHandle;
    }
    default: return status::kNotSupported;
  }
  if (!out.ok()) return status::kBufferTooSmall;
  *reply_bytes = static_cast<uint32_t>(out.position());
  return status::kSuccess;
}

void set_system_kernel(Kernel* kernel) { g_system_kernel = kernel; }
Kernel* system_kernel() { return g_system_kernel; }

KernelClient::~KernelClient() { close(); }

bool KernelClient::open(Kernel& kernel, ProcessId pid) {
  if (!is_kernel_client_process(pid)) [[unlikely]] return false;
  close();
  if (kernel.open_kernel_client(pid) != status::kSuccess) return false;
  kernel_ = &kernel;
  pid_ = pid;
  return true;
}

void KernelClient::close() {
  if (!kernel_ || !pid_) return;
  kernel_->close_process(pid_);
  kernel_ = nullptr;
  pid_ = 0;
}

}  // namespace dxgk
