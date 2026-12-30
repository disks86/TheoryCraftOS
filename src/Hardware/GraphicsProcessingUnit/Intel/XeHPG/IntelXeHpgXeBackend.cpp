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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgXeBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_xehpg {

using intel_mem::EngineClass;
using intel_mem::IntelMemDmaFence;
using intel_mem::XeBindStep;
using intel_mem::XeStepOp;
namespace err = intel_mem::err;
namespace u = intel_mem::uapi_xe;

namespace {

constexpr uint32_t kPlacementSystem = 1u << 0, kPlacementLocal = 1u << 1;   // region instances of 17.1

// The errno the xe interface reports for a status of this unit's layers.
int32_t errno_of(XeHpgStatus status) {
  switch (status) {
    case XeHpgStatus::Ok: return 0;
    case XeHpgStatus::OutOfMemory: return -err::kNoMem;
    case XeHpgStatus::NoSpace: return -err::kNoSpc;
    case XeHpgStatus::BadArgument:
    case XeHpgStatus::Invalid: return -err::kInval;
    case XeHpgStatus::Unsupported: return -err::kOpNotSupp;
    case XeHpgStatus::Fault: return -err::kFault;
    case XeHpgStatus::Busy: return -err::kBusy;
    case XeHpgStatus::Timeout: return -err::kTime;
    case XeHpgStatus::NotReady:
    case XeHpgStatus::Dead:
    case XeHpgStatus::NoDevice: return -err::kNoDev;
    default: return -err::kIo;
  }
}

// xe user engine classes (17.2) to the hardware's.
bool hardware_class(uint16_t user, EngineClass* out) {
  constexpr EngineClass kClasses[5] = {EngineClass::Render, EngineClass::Copy, EngineClass::Video, EngineClass::VideoEnhance,
                                       EngineClass::Compute};
  if (user >= 5) [[unlikely]] return false;
  *out = kClasses[user];
  return true;
}

}  // namespace

intel_mem::XeDeviceConfig xe_device_config() {
  intel_mem::XeDeviceConfig c;
  c.page_faults = false;
  c.scratch_with_faults = false;
  c.force_scratch = true;       // Wa_22014953428 (XeHpgVms: every VM has the scratch page)
  c.has_flat_ccs = false;       // bind-time decompression is Xe2's; flat CCS here is the kernel's (9.7)
  c.l2_flush_opt = false;
  c.multi_queue = false;
  c.has_uc = false;             // no GuC submission (G4b)
  c.parallel_class_mask = 0;
  c.timeslice_default_us = kDefaultTimesliceUs;
  return c;
}

XeHpgXeBackend::XeHpgXeBackend(IntelXeHpgDevice& device, XeHpgScheduler& scheduler, XeHpgObjects& objects, XeHpgVms& vms,
                               allocators::IAllocator& allocator, IXeHpgProcessMemory* process_memory)
    : device_(device), scheduler_(scheduler), objects_(objects), vms_(vms), allocator_(allocator), process_memory_(process_memory),
      objects_by_token_(allocator), object_order_(allocator), doomed_(allocator), vms_by_token_(allocator), queues_(allocator),
      user_fences_(allocator) {}

XeHpgXeBackend::~XeHpgXeBackend() { stop(); }

void XeHpgXeBackend::attach_user_fence_events(intel_mem::IntelMemXeUserFenceEvents* events) {
  kernel::ScopedMutex guard(mutex_);
  events_ = events;
}

bool XeHpgXeBackend::start_worker() {
  if (worker_) return true;
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  worker_ = kernel::spawn(&XeHpgXeBackend::worker_main, this, "intel-xehpg-xe");
  return worker_ != nullptr;
}

void XeHpgXeBackend::stop_worker() {
  if (!worker_) return;
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  wake_.set();
  (void)kernel::join(worker_, 0);
  worker_ = nullptr;
}

void XeHpgXeBackend::worker_main(void* context) {
  XeHpgXeBackend* self = static_cast<XeHpgXeBackend*>(context);
  while (!__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) {
    (void)self->wake_.wait(kTickUs);
    if (__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) break;
    self->process();
  }
}

void XeHpgXeBackend::stop() {
  stop_worker();
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  for (bool more = queues_.first(&cursor); more; more = queues_.next(&cursor)) {
    const Queue& q = queues_.element(cursor)->value;
    if (!q.bind_queue) scheduler_.destroy_context(q.context);
  }
  queues_.clear();
  for (uint32_t& n : engine_queues_) n = 0;
  for (bool more = vms_by_token_.first(&cursor); more; more = vms_by_token_.next(&cursor)) {
    Vm& vm = vms_by_token_.element(cursor)->value;
    vms_.destroy_vm(vm.id);
    if (vm.reserved_object != 0) (void)doomed_.push_back(vm.reserved_object);
  }
  vms_by_token_.clear();
  // What a TLB may still reach stays to XeHpgObjects::stop (the device is going: nothing runs).
  for (uint64_t token : object_order_)
    if (!vms_.object_busy(token)) objects_.destroy(token);
  for (uint64_t token : doomed_)
    if (!vms_.object_busy(token)) objects_.destroy(token);
  object_order_.clear();
  objects_by_token_.clear();
  doomed_.clear();
  for (UserFence& f : user_fences_)
    if (f.cpu_write) process_memory_->release(f.process);
  user_fences_.clear();
}

// ------------------------------------------------------------------------------------------------------------------------- objects

XeHpgStatus XeHpgXeBackend::make_room() {
  // Purgeable objects first (their contents may go), then objects that may live in system memory and that no VM maps.
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint64_t token : object_order_) {
      const Object* o = objects_by_token_.find(token);
      XeHpgObjectInfo info;
      if (!o || !objects_.info(token, &info) || !info.resident || info.backing.region != XeHpgRegion::Local) continue;
      if (pass == 0) {
        if (!info.purgeable) continue;
        if (vms_.unbind_object_pages(token) != XeHpgStatus::Ok) [[unlikely]] continue;
        if (!objects_.purge(token)) [[unlikely]] continue;
        ++counters_.purges;
        return XeHpgStatus::Ok;
      }
      if (!o->may_move || vms_.object_busy(token)) continue;
      if (objects_.evict(token) != XeHpgStatus::Ok) [[unlikely]] continue;
      ++counters_.evictions;
      return XeHpgStatus::Ok;
    }
  }
  return XeHpgStatus::NoSpace;
}

int32_t XeHpgXeBackend::create_object(const intel_mem::XeObjectDesc& desc, uint64_t* token) {
  *token = 0;
  // No PXP session exists (13.2: PXP is not brought up, item K2).
  if (desc.pxp) [[unlikely]] return -err::kNoDev;
  if (desc.size == 0 || (desc.placement & ~(kPlacementSystem | kPlacementLocal)) != 0 || desc.placement == 0) [[unlikely]]
    return -err::kInval;
  XeHpgObjectDesc d;
  d.size = desc.size;
  d.allow_system = (desc.placement & kPlacementSystem) != 0;
  d.allow_local = (desc.placement & kPlacementLocal) != 0;
  d.prefer_local = d.allow_local;   // xe places local memory before system memory
  d.cpu_visible = d.allow_local && (desc.flags & u::kDrmXeGemCreateFlagNeedsVisibleVram) != 0;
  d.defer_backing = (desc.flags & u::kDrmXeGemCreateFlagDeferBacking) != 0;
  if (d.allow_local && !objects_.has_local()) [[unlikely]] return -err::kInval;

  kernel::ScopedMutex guard(mutex_);
  // Room for its token in every list it may join, so that destroy_object cannot fail.
  const uint64_t n = objects_by_token_.count() + 1;
  if (!objects_by_token_.reserve(n) || !object_order_.reserve(n) || !reserve_doomed(1)) [[unlikely]] return -err::kNoMem;
  uint64_t t = 0;
  XeHpgStatus st = objects_.create(d, &t);
  while (st == XeHpgStatus::NoSpace && make_room() == XeHpgStatus::Ok) st = objects_.create(d, &t);
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  Object o;
  o.token = t;
  o.local_only = d.allow_local && !d.allow_system;
  o.may_move = d.allow_local && d.allow_system;
  (void)objects_by_token_.put(t, o);   // reserved
  (void)object_order_.push_back(t);
  *token = t;
  return 0;
}

void XeHpgXeBackend::destroy_object(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  if (!objects_by_token_.remove(token)) return;
  for (uint64_t i = 0; i < object_order_.count(); ++i) {
    if (object_order_[i] != token) continue;
    (void)object_order_.remove_at(i);
    break;
  }
  // An unbind may still be on its way to the page tables, or a TLB may still hold the pages.
  if (vms_.object_busy(token)) {
    (void)doomed_.push_back(token);   // reserved by create_object
    return;
  }
  objects_.destroy(token);
}

// Every doomed entry comes from a live object or a live VM's reserved page: room for all of them and `more` new ones means that no
// push_back to doomed_ can fail.
bool XeHpgXeBackend::reserve_doomed(uint64_t more) {
  return doomed_.reserve(objects_by_token_.count() + vms_by_token_.count() + doomed_.count() + more);
}

void XeHpgXeBackend::free_doomed() {
  for (uint64_t i = 0; i < doomed_.count();) {
    if (vms_.object_busy(doomed_[i])) {
      ++i;
      continue;
    }
    objects_.destroy(doomed_[i]);
    (void)doomed_.remove_at(i);
  }
}

bool XeHpgXeBackend::object_purged(uint64_t token) { return objects_.purged(token); }

void XeHpgXeBackend::set_purgeable(uint64_t token, bool purgeable) { objects_.set_purgeable(token, purgeable); }

// No object is protected (create_object refuses PXP): no key is the current session's.
bool XeHpgXeBackend::pxp_key_valid(uint64_t) { return false; }

XeHpgStatus XeHpgXeBackend::object_backing(uint64_t token, XeHpgBacking* out) { return objects_.backing(token, out); }

// ------------------------------------------------------------------------------------------------------------------------- VMs

bool XeHpgXeBackend::reserved_page_needed() const {
  const uint16_t v = device_.identity().graphics_version;
  return v >= 1255 && v <= 1271;   // 10.5: the copy engine's restore blit on 12.55 to 12.71
}

XeHpgXeBackend::Vm* XeHpgXeBackend::find_vm(uint64_t token) { return vms_by_token_.find(token); }

int32_t XeHpgXeBackend::reserve_page(Vm& vm) {
  XeHpgObjectDesc d;
  d.size = kUserPage;
  d.allow_system = true;
  uint64_t object = 0;
  XeHpgStatus st = objects_.create(d, &object);
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  XeBindStep step;
  step.op = XeStepOp::Map;
  step.kind = intel_mem::XeVmaKind::Object;
  step.start = kReservedVa;
  step.end = kVmAddressLimit;
  step.object_token = object;
  SharedPointer<IntelMemDmaFence> fence;
  st = vms_.bind(vm.id, 0, ArrayView<const XeBindStep>(&step, 1), {}, &fence);
  if (st == XeHpgStatus::Ok && (!fence->signaled() || fence->failed())) [[unlikely]] st = XeHpgStatus::OutOfMemory;
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    objects_.destroy(object);   // never mapped (a failed bind leaves the VM as it was)
    return errno_of(st);
  }
  vm.reserved_object = object;
  return 0;
}

int32_t XeHpgXeBackend::create_vm(uint32_t flags, uint64_t* token) {
  *token = 0;
  kernel::ScopedMutex guard(mutex_);
  if (!vms_by_token_.reserve(vms_by_token_.count() + 1) || !reserve_doomed(1)) [[unlikely]] return -err::kNoMem;
  uint32_t id = 0;
  // A fault-mode VM needs recoverable page faults, which this family does not take (XeDeviceConfig::page_faults).
  const XeHpgStatus st = vms_.create_vm((flags & u::kDrmXeVmCreateFlagFaultMode) != 0, &id);
  if (st == XeHpgStatus::Unsupported) [[unlikely]] return -err::kInval;
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  Vm vm;
  vm.id = id;
  vm.flags = flags;
  if (reserved_page_needed()) {
    const int32_t r = reserve_page(vm);
    if (r != 0) [[unlikely]] {
      vms_.destroy_vm(id);
      return r;
    }
  }
  const uint64_t t = ++next_token_;
  (void)vms_by_token_.put(t, vm);   // reserved
  *token = t;
  return 0;
}

void XeHpgXeBackend::destroy_vm(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find_vm(token);
  if (!vm) return;
  vms_.destroy_vm(vm->id);
  if (vm->faults) vm->faults->close();
  if (vm->reserved_object != 0) {
    if (vms_.object_busy(vm->reserved_object)) (void)doomed_.push_back(vm->reserved_object);   // reserved by create_vm
    else objects_.destroy(vm->reserved_object);
  }
  (void)vms_by_token_.remove(token);
}

// The page-fault reports come from the GuC (G4b); the log is kept for them and for VM_GET_PROPERTY.
void XeHpgXeBackend::attach_fault_log(uint64_t token, const SharedPointer<intel_mem::IntelMemXeFaultLog>& log) {
  kernel::ScopedMutex guard(mutex_);
  if (Vm* vm = find_vm(token)) vm->faults = log;
}

bool XeHpgXeBackend::vm_id(uint64_t token, uint32_t* id) {
  kernel::ScopedMutex guard(mutex_);
  const Vm* vm = find_vm(token);
  if (!vm) return false;
  *id = vm->id;
  return true;
}

// The reserved page: maps and prefetches over it are refused, unmaps end below it.
bool XeHpgXeBackend::clip_steps(ArrayView<const XeBindStep> steps, List<XeBindStep>& out) const {
  if (!out.reserve(steps.size())) [[unlikely]] return false;
  const bool reserved = reserved_page_needed();
  for (const XeBindStep& s : steps) {
    if (reserved && s.end > kReservedVa) {   // an unmap (the caller refused the rest)
      XeBindStep clipped = s;
      clipped.end = kReservedVa;
      if (clipped.start >= clipped.end) continue;
      (void)out.push_back(clipped);
      continue;
    }
    (void)out.push_back(s);
  }
  return true;
}

int32_t XeHpgXeBackend::add_user_fence(UserFence&& f) {
  if (!user_fences_.push_back(static_cast<UserFence&&>(f))) [[unlikely]] return -err::kNoMem;
  return 0;
}

int32_t XeHpgXeBackend::bind(const intel_mem::XeBindJob& job, SharedPointer<IntelMemDmaFence>* fence) {
  *fence = SharedPointer<IntelMemDmaFence>();
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find_vm(job.vm_token);
  if (!vm) [[unlikely]] return -err::kInval;
  if (job.queue_token != 0) {
    const Queue* q = queues_.find(job.queue_token);
    if (!q || !q->bind_queue || q->vm != job.vm_token) [[unlikely]] return -err::kInval;
  }
  bool refused = false;
  for (const XeBindStep& s : job.steps) refused |= reserved_page_needed() && s.end > kReservedVa && s.op != XeStepOp::Unmap;
  if (refused) [[unlikely]] return -err::kInval;
  List<XeBindStep> steps(allocator_);
  if (!clip_steps(job.steps.view(), steps)) [[unlikely]] return -err::kNoMem;
  // The user fence is written from process() into the caller's memory: the process is taken now, and room for the entry made first.
  UserFence uf;
  if (job.user_fence.present) {
    if (!process_memory_) [[unlikely]] return -err::kOpNotSupp;
    if (!user_fences_.reserve(user_fences_.count() + 1)) [[unlikely]] return -err::kNoMem;
    const XeHpgStatus st = process_memory_->acquire_current(&uf.process);
    if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
    uf.cpu_write = true;
    uf.address = job.user_fence.address;
    uf.value = job.user_fence.value;
  }
  SharedPointer<IntelMemDmaFence> done;
  const XeHpgStatus st = vms_.bind(vm->id, job.queue_token, steps.view(), job.waits.view(), &done);
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    if (uf.cpu_write) process_memory_->release(uf.process);
    return errno_of(st);
  }
  ++vm->generation;
  if (uf.cpu_write) {
    uf.fence = done;
    (void)add_user_fence(static_cast<UserFence&&>(uf));   // reserved
    wake_.set();
  }
  *fence = done;
  return 0;
}

void XeHpgXeBackend::invalidate_range(uint64_t vm_token, uint64_t start, uint64_t end) {
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find_vm(vm_token);
  if (!vm) [[unlikely]] return;
  // The reserved page keeps its mapping (the copy engine's restore blit uses it at every restore).
  if (reserved_page_needed() && end > kReservedVa) end = kReservedVa;
  if (start >= end) return;
  // Whatever the invalidation's outcome, the mappings are off the page table now and revalidate() maps them at the next exec.
  (void)vms_.invalidate_range(vm->id, start, end);
  ++vm->generation;
}

int32_t XeHpgXeBackend::repin_userptrs(uint64_t vm_token) {
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find_vm(vm_token);
  if (!vm) [[unlikely]] return -err::kInval;
  const XeHpgStatus st = vms_.repin_userptrs(vm->id);
  ++vm->generation;
  return errno_of(st);
}

// ------------------------------------------------------------------------------------------------------------------------- queues

bool XeHpgXeBackend::pick_engine(const intel_mem::XeQueueDesc& desc, uint32_t* index, uint32_t* instance) {
  EngineClass engine_class = EngineClass::Render;
  if (!hardware_class(desc.engine_class, &engine_class) || desc.gt_id > 1) [[unlikely]] return false;
  const GtKind kind = desc.gt_id == 0 ? GtKind::Primary : GtKind::Media;
  const XeHpgGtState* g = device_.gt(kind);
  if (!g || desc.logical_mask == 0) [[unlikely]] return false;
  // Logical instances are the class's engines of the GT in list order (17.1: as DEVICE_QUERY numbers them).
  uint32_t logical = 0;
  bool found = false;
  uint32_t best_load = 0;
  for (uint32_t i = 0; i < g->engines.count; ++i) {
    const XeHpgEngine& e = g->engines.engines[i];
    if (e.engine_class != engine_class) continue;
    const uint32_t bit = logical++;
    if (bit >= 32 || (desc.logical_mask & (1u << bit)) == 0) continue;
    uint32_t k = 0;
    if (!scheduler_.engine_index(kind, engine_class, e.instance, &k)) [[unlikely]] continue;
    if (!found || engine_queues_[k] < best_load) {
      found = true;
      best_load = engine_queues_[k];
      *index = k;
      *instance = e.instance;
    }
  }
  // Every bit of the mask must name an engine of the class.
  if (logical < 32 && (desc.logical_mask >> logical) != 0) [[unlikely]] return false;
  return found;
}

int32_t XeHpgXeBackend::create_queue(const intel_mem::XeQueueDesc& desc, uint64_t* token) {
  *token = 0;
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find_vm(desc.vm_token);
  if (!vm) [[unlikely]] return -err::kInval;
  if (!queues_.reserve(queues_.count() + 1)) [[unlikely]] return -err::kNoMem;
  Queue q;
  q.vm = desc.vm_token;
  if (desc.bind_queue) {
    q.bind_queue = true;
    const uint64_t t = ++next_token_;
    (void)queues_.put(t, q);   // reserved
    *token = t;
    return 0;
  }
  // What needs the GuC or PXP: the reference's answers for a device without them.
  if (desc.group_primary || desc.group_token != 0) [[unlikely]] return -err::kNoDev;
  if (desc.width != 1) [[unlikely]] return -err::kOpNotSupp;
  if (desc.pxp_type != 0) [[unlikely]] return -err::kNoDev;
  if (desc.disable_state_cache_fix) [[unlikely]] return -err::kOpNotSupp;
  if (desc.priority > intel_mem::kXeQueuePriorityHigh) [[unlikely]] return -err::kInval;

  XeHpgContextDesc c;
  uint32_t index = 0, instance = 0;
  if (!pick_engine(desc, &index, &instance)) [[unlikely]] return -err::kInval;
  (void)hardware_class(desc.engine_class, &c.engine_class);
  c.gt = desc.gt_id == 0 ? GtKind::Primary : GtKind::Media;
  c.instance = instance;
  if (!vms_.vm_root(vm->id, &c.pml4)) [[unlikely]] return -err::kInval;
  c.scratch_va = vm->reserved_object != 0 ? kReservedVa : 0;
  c.priority = static_cast<XeHpgPriority>(desc.priority);
  c.timeslice_us = desc.timeslice_us;
  // A long-running VM's jobs run until they end (or the queue is killed): no job timeout, as the reference's long-running queues have none.
  c.job_timeout_us = desc.long_running ? kNoJobTimeout : 0;
  ByteBuffer replay(allocator_);
  if (desc.hang_replay != 0) {
    if (!process_memory_) [[unlikely]] return -err::kOpNotSupp;
    uint64_t process = 0;
    const XeHpgStatus st = process_memory_->acquire_current(&process);
    if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
    const uint64_t bytes = hang_replay_bytes(c.engine_class);
    bool reserved = false;
    const bool held = desc.hang_replay <= ~uint64_t{0} - bytes && replay.append_filled(bytes, [&](ByteView out) {
      reserved = true;
      return process_memory_->read(process, desc.hang_replay, out);
    });
    process_memory_->release(process);
    // (append_filled calls the reader only once it has the room.)
    if (!held) [[unlikely]] return reserved || desc.hang_replay > ~uint64_t{0} - bytes ? -err::kFault : -err::kNoMem;
    c.replay = replay.view();
  }
  uint32_t context = 0;
  const XeHpgStatus st = scheduler_.create_context(c, &context);
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  q.context = context;
  q.engine = index;
  q.long_running = desc.long_running;
  ++engine_queues_[index];
  const uint64_t t = ++next_token_;
  (void)queues_.put(t, q);   // reserved
  *token = t;
  return 0;
}

void XeHpgXeBackend::kill_queue(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  const Queue* q = queues_.find(token);
  if (!q) return;
  if (!q->bind_queue) {
    scheduler_.destroy_context(q->context);
    if (engine_queues_[q->engine] > 0) --engine_queues_[q->engine];
  }
  (void)queues_.remove(token);
}

intel_mem::XeQueueStatus XeHpgXeBackend::queue_status(uint64_t token) {
  intel_mem::XeQueueStatus s;
  kernel::ScopedMutex guard(mutex_);
  const Queue* q = queues_.find(token);
  if (!q || q->bind_queue) return s;
  XeHpgContextState state;
  if (!scheduler_.context_state(q->context, &state)) [[unlikely]] return s;
  s.jobs_in_flight = state.jobs_in_flight;
  s.banned = state.banned;
  // Reset in the xe sense is the guilty queue's (the innocent contexts an engine reset took were replayed and carry on, 15.4).
  s.reset = state.banned;
  s.ban_reasons = state.banned ? u::kDrmXeExecQueueBanReasonGpuHang : 0;
  return s;
}

// No queue of this backend is in a multi-queue group (create_queue refuses them).
int32_t XeHpgXeBackend::set_group_priority(uint64_t, uint64_t) { return -err::kInval; }

bool XeHpgXeBackend::queue_context(uint64_t token, uint32_t* context) {
  kernel::ScopedMutex guard(mutex_);
  const Queue* q = queues_.find(token);
  if (!q || q->bind_queue) return false;
  *context = q->context;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------- EXEC

int32_t XeHpgXeBackend::submit(const intel_mem::XeExecJob& job, SharedPointer<IntelMemDmaFence>* fence) {
  *fence = SharedPointer<IntelMemDmaFence>();
  kernel::ScopedMutex guard(mutex_);
  Queue* q = queues_.find(job.queue_token);
  if (!q || q->bind_queue || q->vm != job.vm_token || job.batches.count() != 1) [[unlikely]] return -err::kInval;
  Vm* vm = find_vm(job.vm_token);
  if (!vm) [[unlikely]] return -err::kInval;
  // What was moved or zapped goes back into the page table before the job can use it.
  uint32_t remapped = 0;
  XeHpgStatus st = vms_.revalidate(vm->id, &remapped);
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  if (remapped != 0) ++vm->generation;
  if (job.user_fence.present && !user_fences_.reserve(user_fences_.count() + 1)) [[unlikely]] return -err::kNoMem;
  XeHpgJobDesc d;
  d.batch = job.batches[0];
  d.ppgtt = true;
  d.tlb_invalidate = q->seen_generation != vm->generation;
  d.user_fence = job.user_fence.present;
  d.user_fence_address = job.user_fence.address;
  d.user_fence_value = job.user_fence.value;
  d.waits = job.waits.view();
  SharedPointer<IntelMemDmaFence> done;
  st = scheduler_.submit(q->context, d, &done);
  if (st == XeHpgStatus::Busy) [[unlikely]] return -err::kCanceled;   // banned after a hang
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  q->seen_generation = vm->generation;
  if (job.user_fence.present) {
    UserFence uf;
    uf.fence = done;
    (void)add_user_fence(static_cast<UserFence&&>(uf));   // reserved; the GPU writes it (10.4 step 10), process() notifies
  }
  *fence = done;
  return 0;
}

void XeHpgXeBackend::user_fence_after(const SharedPointer<IntelMemDmaFence>& fence, uint64_t address, uint64_t value) {
  kernel::ScopedMutex guard(mutex_);
  UserFence uf;
  if (!fence || !process_memory_ || process_memory_->acquire_current(&uf.process) != XeHpgStatus::Ok) [[unlikely]] {
    ++counters_.user_fences_lost;
    return;
  }
  uf.fence = fence;
  uf.address = address;
  uf.value = value;
  uf.cpu_write = true;
  const uint64_t process = uf.process;
  if (add_user_fence(static_cast<UserFence&&>(uf)) != 0) [[unlikely]] {
    process_memory_->release(process);
    ++counters_.user_fences_lost;
    return;
  }
  wake_.set();
}

// ------------------------------------------------------------------------------------------------------------------------- progress

void XeHpgXeBackend::process() {
  intel_mem::IntelMemXeUserFenceEvents* events = nullptr;
  {
    kernel::ScopedMutex guard(mutex_);
    bool woke = false;
    for (uint64_t i = 0; i < user_fences_.count();) {
      UserFence& f = user_fences_[i];
      if (!f.fence->signaled()) {
        ++i;
        continue;
      }
      // The reference writes a bind's or a sync's user fence whatever the fence's error, then wakes the waiters.
      if (f.cpu_write) {
        const uint64_t value = f.value;
        if (process_memory_->write(f.process, f.address, bytes_of(value))) ++counters_.user_fences_written;
        else ++counters_.user_fences_lost;
        process_memory_->release(f.process);
      }
      woke = true;
      (void)user_fences_.remove_at(i);
    }
    free_doomed();
    if (woke && events_) {
      events = events_;
      ++counters_.notifies;
    }
  }
  if (events) events->notify();
}

uint32_t XeHpgXeBackend::pending_user_fences() {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(user_fences_.count());
}

uint32_t XeHpgXeBackend::doomed_objects() {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(doomed_.count());
}

XeHpgXeBackendCounters XeHpgXeBackend::counters() {
  kernel::ScopedMutex guard(mutex_);
  return counters_;
}

}  // namespace hardware::intel_xehpg
