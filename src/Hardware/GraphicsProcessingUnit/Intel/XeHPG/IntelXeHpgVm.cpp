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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVm.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGtt.hpp"

namespace hardware::intel_xehpg {

using intel_mem::IntelMemDmaFence;
using intel_mem::XeBindStep;
using intel_mem::XeStepOp;
using intel_mem::XeVmaKind;

namespace {

constexpr uint64_t kLocalAlign = 64 * 1024;   // 9.1: local memory is mapped with 64 KiB pages on DG2 / ATS-M
constexpr GtKind kGts[2] = {GtKind::Primary, GtKind::Media};

uint64_t max64(uint64_t a, uint64_t b) { return a > b ? a : b; }
uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

}  // namespace

XeHpgVms::UserPin::~UserPin() {
  if (source) source->unpin(handle);
}

XeHpgVms::XeHpgVms(IntelXeHpgDevice& device, XeHpgObjects& objects, allocators::IAllocator& allocator, IXeHpgUserPages* user_pages)
    : device_(device), objects_(objects), allocator_(allocator), user_pages_(user_pages), vms_(allocator), held_pins_(allocator),
      held_objects_(allocator), held_vms_(allocator), blocked_queues_(allocator) {}

XeHpgVms::~XeHpgVms() { stop(); }

// ------------------------------------------------------------------------------------------------------------------------- start, stop

XeHpgStatus XeHpgVms::start() {
  kernel::ScopedMutex guard(mutex_);
  if (started_) [[unlikely]] return XeHpgStatus::Busy;
  if (!device_.running()) [[unlikely]] return XeHpgStatus::NotReady;
  for (uint32_t k = 0; k < 2; ++k) {
    tlb_[k] = UniquePointer<intel_mem::IntelMemTlb>();
    if (!device_.gt(kGts[k])) continue;
    intel_mem::IntelMemUncore* uncore = device_.uncore(kGts[k]);
    if (!uncore) [[unlikely]] return XeHpgStatus::NotReady;
    tlb_[k] = UniquePointer<intel_mem::IntelMemTlb>::make(allocator_, *uncore, device_.mcr(kGts[k]));
    if (!tlb_[k]) [[unlikely]] {
      tlb_[0] = UniquePointer<intel_mem::IntelMemTlb>();
      return XeHpgStatus::OutOfMemory;
    }
  }
  pat_entries_ = expected_pat(device_.identity()).count;
  started_ = true;
  return XeHpgStatus::Ok;
}

void XeHpgVms::stop() {
  stop_worker();
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  for (bool more = vms_.first(&cursor); more; more = vms_.next(&cursor)) fail_pending(*vms_.element(cursor)->value);
  vms_.clear();
  held_pins_.clear();
  held_objects_.clear();
  held_vms_.clear();
  for (UniquePointer<intel_mem::IntelMemTlb>& t : tlb_) t = UniquePointer<intel_mem::IntelMemTlb>();
  started_ = false;
}

bool XeHpgVms::start_worker() {
  if (worker_) return true;
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  worker_ = kernel::spawn(&XeHpgVms::worker_main, this, "intel-xehpg-vm");
  return worker_ != nullptr;
}

void XeHpgVms::stop_worker() {
  if (!worker_) return;
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  wake_.set();
  (void)kernel::join(worker_, 0);
  worker_ = nullptr;
}

void XeHpgVms::worker_main(void* context) {
  XeHpgVms* self = static_cast<XeHpgVms*>(context);
  while (!__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) {
    (void)self->wake_.wait(kTickUs);
    if (__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) break;
    self->process();
  }
}

// ------------------------------------------------------------------------------------------------------------------------- VMs

XeHpgVms::Vm* XeHpgVms::find(uint32_t id) {
  SharedPointer<Vm>* found = vms_.find(id);
  return found ? found->get() : nullptr;
}

XeHpgStatus XeHpgVms::create_vm(bool fault_mode, uint32_t* id) {
  *id = 0;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return XeHpgStatus::NotReady;
  // 12.55 to 12.74 report no recoverable page faults to the driver (9.4 maps every unmapped address to the scratch page instead).
  if (fault_mode) [[unlikely]] return XeHpgStatus::Unsupported;
  const XeHpgIdentity& identity = device_.identity();
  SharedPointer<Vm> vm = SharedPointer<Vm>::make(allocator_, allocator_, identity.mem());
  if (!vm) [[unlikely]] return XeHpgStatus::OutOfMemory;
  XeHpgStatus st = from_mem_status(vm->ppgtt.initialize(ppgtt_options(identity)));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  uint32_t next = next_id_;
  do {
    next = next + 1 == 0 ? 1 : next + 1;
  } while (vms_.find(next) != nullptr);
  vm->id = next;
  if (!vms_.put(next, vm)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  next_id_ = next;
  *id = next;
  return XeHpgStatus::Ok;
}

void XeHpgVms::fail_pending(Vm& vm) {
  for (SharedPointer<Pending>& p : vm.pending) (void)p->fence->signal(true);
  vm.pending.clear();
}

void XeHpgVms::destroy_vm(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Vm>* found = vms_.find(id);
  if (!found) return;
  SharedPointer<Vm> vm = *found;
  (void)vms_.remove(id);
  fail_pending(*vm);
  bool flush = false;
  for (const Vma& v : vm->vmas) flush |= v.mapped;
  if (!flush) return;   // nothing a TLB could hold: the tables and the pins go now
  // The pins and the tables stay until no TLB can reach them.
  if (invalidate_all() == XeHpgStatus::Ok) return;
  if (!held_vms_.push_back(vm)) [[unlikely]] {
    // No room to hold it: try once more before the memory goes (an invalidation that times out twice leaves the GT to its reset).
    (void)invalidate_all();
  }
}

bool XeHpgVms::vm_root(uint32_t id, uint64_t* pml4) {
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find(id);
  if (!vm) return false;
  *pml4 = vm->ppgtt.root();
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------- binds

XeHpgStatus XeHpgVms::check_step(const XeBindStep& step) {
  if (step.start >= step.end || ((step.start | step.end) & (kUserPage - 1)) != 0 || step.end > kVmAddressLimit) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if ((step.flags & intel_mem::uapi_xe::kDrmXeVmBindFlagReadonly) != 0) [[unlikely]] return XeHpgStatus::Unsupported;
  if (step.kind == XeVmaKind::Mirror) [[unlikely]] return XeHpgStatus::Unsupported;   // CPU-address mirroring needs page faults
  const uint64_t bytes = step.end - step.start;
  switch (step.op) {
    case XeStepOp::Unmap:
      return XeHpgStatus::Ok;
    case XeStepOp::Prefetch: {
      if (step.region != kPrefetchSystem && step.region != kPrefetchLocal && step.region != kPrefetchPreferred) [[unlikely]]
        return XeHpgStatus::BadArgument;
      if (step.region == kPrefetchLocal && !objects_.has_local()) [[unlikely]] return XeHpgStatus::BadArgument;
      if (step.kind == XeVmaKind::Object) {
        XeHpgObjectInfo info;
        if (!objects_.info(step.object_token, &info)) [[unlikely]] return XeHpgStatus::BadArgument;
      }
      return XeHpgStatus::Ok;
    }
    case XeStepOp::Map:
      break;
  }
  if (step.pat_index >= pat_entries_) [[unlikely]] return XeHpgStatus::BadArgument;
  switch (step.kind) {
    case XeVmaKind::Object: {
      XeHpgObjectInfo info;
      if (!objects_.info(step.object_token, &info)) [[unlikely]] return XeHpgStatus::BadArgument;
      if ((step.offset & (kUserPage - 1)) != 0 || bytes > info.size || step.offset > info.size - bytes) [[unlikely]]
        return XeHpgStatus::BadArgument;
      if (info.purged) [[unlikely]] return XeHpgStatus::Invalid;
      if (info.may_be_local && ((step.start | step.end | step.offset) & (kLocalAlign - 1)) != 0) [[unlikely]]
        return XeHpgStatus::BadArgument;
      return XeHpgStatus::Ok;
    }
    case XeVmaKind::Userptr:
      if (!user_pages_) [[unlikely]] return XeHpgStatus::Unsupported;
      if ((step.offset & (kUserPage - 1)) != 0 || step.offset > ~uint64_t{0} - bytes) [[unlikely]] return XeHpgStatus::BadArgument;
      return XeHpgStatus::Ok;
    case XeVmaKind::Null:
      return XeHpgStatus::Ok;
    case XeVmaKind::Mirror:
      break;
  }
  return XeHpgStatus::Unsupported;
}

XeHpgStatus XeHpgVms::pin_range(uint64_t address, uint64_t bytes, SharedPointer<UserPin>* out) {
  *out = SharedPointer<UserPin>();
  if (!user_pages_) [[unlikely]] return XeHpgStatus::Unsupported;
  SharedPointer<UserPin> pin = SharedPointer<UserPin>::make(allocator_, allocator_);
  if (!pin || !pin->pages.resize(bytes / kUserPage)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  uint64_t handle = 0;
  const XeHpgStatus st = user_pages_->pin(address, pin->pages.view(), &handle);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  pin->source = user_pages_;
  pin->handle = handle;
  pin->address = address;
  *out = pin;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgVms::bind(uint32_t id, uint64_t queue, ArrayView<const XeBindStep> steps,
                           ArrayView<const SharedPointer<IntelMemDmaFence>> waits, SharedPointer<IntelMemDmaFence>* fence) {
  *fence = SharedPointer<IntelMemDmaFence>();
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return XeHpgStatus::NotReady;
  Vm* vm = find(id);
  if (!vm) [[unlikely]] return XeHpgStatus::BadArgument;
  for (const XeBindStep& step : steps) {
    const XeHpgStatus st = check_step(step);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  SharedPointer<Pending> p = SharedPointer<Pending>::make(allocator_, allocator_);
  if (!p || !p->steps.reserve(steps.size()) || !p->pins.reserve(steps.size())) [[unlikely]] return XeHpgStatus::OutOfMemory;
  // The user pages are pinned now, in the caller's process (a range that is not mapped fails the call).
  for (const XeBindStep& step : steps) {
    SharedPointer<UserPin> pin;
    if (step.op == XeStepOp::Map && step.kind == XeVmaKind::Userptr) {
      const XeHpgStatus st = pin_range(step.offset, step.end - step.start, &pin);
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    }
    (void)p->steps.push_back(step);   // reserved
    (void)p->pins.push_back(pin);
  }
  if (!waits.empty()) {
    p->wait = IntelMemDmaFence::merge(allocator_, waits);
    if (!p->wait) [[unlikely]] return XeHpgStatus::OutOfMemory;
  }
  p->fence = SharedPointer<IntelMemDmaFence>::make(allocator_, allocator_, false);
  if (!p->fence) [[unlikely]] return XeHpgStatus::OutOfMemory;
  p->queue = queue;
  if (!vm->pending.push_back(p)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  *fence = p->fence;
  run_ready();
  if (!p->fence->signaled()) wake_.set();
  return XeHpgStatus::Ok;
}

void XeHpgVms::process() {
  kernel::ScopedMutex guard(mutex_);
  if (started_) run_ready();
}

bool XeHpgVms::idle() {
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  for (bool more = vms_.first(&cursor); more; more = vms_.next(&cursor))
    if (vms_.element(cursor)->value->pending.count() != 0) return false;
  return true;
}

// The binds of each VM in order per bind queue: a bind whose waits have not signalled holds back the later binds of its queue only.
void XeHpgVms::run_ready() {
  ObjectCursor cursor;
  for (bool more = vms_.first(&cursor); more; more = vms_.next(&cursor)) {
    Vm& vm = *vms_.element(cursor)->value;
    blocked_queues_.clear();
    uint64_t i = 0;
    while (i < vm.pending.count()) {
      SharedPointer<Pending> p = vm.pending[i];
      bool blocked = false;
      for (uint64_t q : blocked_queues_) blocked |= q == p->queue;
      if (blocked) {
        ++i;
        continue;
      }
      if (p->wait && !p->wait->signaled()) {
        if (!blocked_queues_.push_back(p->queue)) [[unlikely]] break;   // later binds wait for the next pass
        ++i;
        continue;
      }
      const XeHpgStatus st = apply(vm, *p);
      (void)vm.pending.remove_at(i);
      (void)p->fence->signal(st != XeHpgStatus::Ok);
    }
  }
}

XeHpgStatus XeHpgVms::apply(Vm& vm, Pending& p) {
  // What a bind can retire at most: every mapping it finds and two more per step (a split and the new mapping), and the pins of its
  // own steps when it is undone.
  const uint64_t bound = vm.vmas.count() + 3 * p.steps.count() + 1;
  Retired retired(allocator_);
  List<Vma> saved(allocator_);
  // Everything that can be needed later is allocated first: nothing below fails for memory except the page tables of new mappings.
  if (!retired.pins.reserve(bound) || !retired.objects.reserve(bound) || !held_pins_.reserve(held_pins_.count() + bound) ||
      !held_objects_.reserve(held_objects_.count() + bound) || !saved.reserve(vm.vmas.count()) || !vm.vmas.reserve(vm.vmas.count() + 2 * p.steps.count() + 1))
    [[unlikely]] return XeHpgStatus::OutOfMemory;
  for (const Vma& v : vm.vmas) (void)saved.push_back(v);
  XeHpgStatus st = XeHpgStatus::Ok;
  for (uint64_t i = 0; i < p.steps.count() && st == XeHpgStatus::Ok; ++i) st = apply_step(vm, p.steps[i], p.pins[i], retired);
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    rollback(vm, saved);
    retired.flush = true;   // entries may have been present for a moment
    for (const SharedPointer<UserPin>& pin : p.pins)
      if (pin) (void)retired.pins.push_back(pin);
  }
  const XeHpgStatus flushed = finish(retired);
  return st != XeHpgStatus::Ok ? st : flushed;
}

XeHpgStatus XeHpgVms::apply_step(Vm& vm, const XeBindStep& step, const SharedPointer<UserPin>& pin, Retired& retired) {
  switch (step.op) {
    case XeStepOp::Unmap:
      return remove_range(vm, step.start, step.end, retired);
    case XeStepOp::Prefetch:
      return prefetch(vm, step, retired);
    case XeStepOp::Map:
      break;
  }
  XeHpgStatus st = remove_range(vm, step.start, step.end, retired);   // a map replaces what was there
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  Vma v;
  v.start = step.start;
  v.end = step.end;
  v.kind = step.kind;
  v.object = step.kind == XeVmaKind::Object ? step.object_token : 0;
  v.offset = step.kind == XeVmaKind::Null ? 0 : step.offset;
  v.pat_index = step.pat_index;
  v.pin = pin;
  st = map_vma(vm, v);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = insert_vma(vm, v);
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    (void)vm.ppgtt.unmap(v.start, v.end - v.start);
    retired.flush = true;
  }
  return st;
}

XeHpgStatus XeHpgVms::insert_vma(Vm& vm, const Vma& v) {
  uint64_t lo = 0, hi = vm.vmas.count();
  while (lo < hi) {
    const uint64_t mid = lo + (hi - lo) / 2;
    if (vm.vmas[mid].start < v.start) lo = mid + 1;
    else hi = mid;
  }
  return vm.vmas.insert(lo, v) ? XeHpgStatus::Ok : XeHpgStatus::OutOfMemory;
}

// Takes [start, end) out of every mapping it overlaps: only those entries leave the page table, the pieces outside stay as they are.
XeHpgStatus XeHpgVms::remove_range(Vm& vm, uint64_t start, uint64_t end, Retired& retired) {
  uint64_t i = 0;
  while (i < vm.vmas.count()) {
    if (vm.vmas[i].end <= start) {
      ++i;
      continue;
    }
    if (vm.vmas[i].start >= end) break;
    const bool left = vm.vmas[i].start < start, right = vm.vmas[i].end > end;
    if (left && right) {
      // The piece after the range first (the only step that allocates), so that a failure leaves the page table untouched.
      Vma tail = vm.vmas[i];
      tail.start = end;
      if (tail.kind != XeVmaKind::Null) tail.offset += end - vm.vmas[i].start;
      if (!vm.vmas.insert(i + 1, tail)) [[unlikely]] return XeHpgStatus::OutOfMemory;
    }
    Vma& v = vm.vmas[i];
    const uint64_t cut_start = max64(v.start, start), cut_end = min64(v.end, end);
    if (v.mapped) {
      const XeHpgStatus st = from_mem_status(vm.ppgtt.unmap(cut_start, cut_end - cut_start));
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
      retired.flush = true;
    }
    if (v.pin) (void)retired.pins.push_back(v.pin);
    if (v.kind == XeVmaKind::Object) (void)retired.objects.push_back(v.object);
    if (left) {
      v.end = start;
      i += right ? 2 : 1;
    } else if (right) {
      if (v.kind != XeVmaKind::Null) v.offset += end - v.start;
      v.start = end;
      ++i;
    } else {
      (void)vm.vmas.remove_at(i);
    }
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgVms::map_vma(Vm& vm, Vma& v) {
  v.mapped = false;
  const uint64_t bytes = v.end - v.start;
  const XeHpgIdentity& identity = device_.identity();
  intel_mem::PpgttMapping m;
  m.pat_index = static_cast<int16_t>(v.pat_index);
  XeHpgStatus st = XeHpgStatus::Ok;
  switch (v.kind) {
    case XeVmaKind::Null:
      st = from_mem_status(vm.ppgtt.map_null(v.start, bytes));
      break;
    case XeVmaKind::Object: {
      XeHpgBacking b;
      st = objects_.backing(v.object, &b);   // a deferred object gets its storage here
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
      if (v.offset > b.size || bytes > b.size - v.offset) [[unlikely]] return XeHpgStatus::Invalid;
      m.local = b.region == XeHpgRegion::Local;
      st = ppgtt_map(identity, vm.ppgtt, v.start, b.address + v.offset, bytes, m,
                     m.local ? intel_mem::PageSize::Size64K : intel_mem::PageSize::Size4K);
      break;
    }
    case XeVmaKind::Userptr: {
      if (!v.pin || v.offset < v.pin->address) [[unlikely]] return XeHpgStatus::Fault;
      const uint64_t first = (v.offset - v.pin->address) / kUserPage, count = bytes / kUserPage;
      const ArrayView<const uint64_t> pages = v.pin->pages.view();
      if (first > pages.size() || count > pages.size() - first) [[unlikely]] return XeHpgStatus::Invalid;
      // Runs of physically contiguous pages, one map call each.
      uint64_t at = 0;
      while (at < count) {
        const uint64_t run = at;
        while (at + 1 < count && pages[first + at + 1] == pages[first + at] + kUserPage) ++at;
        ++at;
        st = from_mem_status(vm.ppgtt.map(v.start + run * kUserPage, pages[first + run], (at - run) * kUserPage, m));
        if (st != XeHpgStatus::Ok) [[unlikely]] {
          if (run != 0) (void)vm.ppgtt.unmap(v.start, run * kUserPage);
          return st;
        }
      }
      break;
    }
    case XeVmaKind::Mirror:
      return XeHpgStatus::Unsupported;
  }
  if (st == XeHpgStatus::Ok) v.mapped = true;
  return st;
}

XeHpgStatus XeHpgVms::unmap_vma(Vm& vm, Vma& v, Retired& retired) {
  if (!v.mapped) return XeHpgStatus::Ok;
  const XeHpgStatus st = from_mem_status(vm.ppgtt.unmap(v.start, v.end - v.start));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  v.mapped = false;
  retired.flush = true;
  if (v.kind == XeVmaKind::Object) (void)retired.objects.push_back(v.object);
  return XeHpgStatus::Ok;
}

// Puts the VM back to `saved`: only the mappings that differ are touched (taken out first, so that what goes back in cannot collide),
// and every table they need exists already (tables are never freed while the VM lives), so this cannot fail for memory.
void XeHpgVms::rollback(Vm& vm, List<Vma>& saved) {
  auto same = [](const Vma& a, const Vma& b) {
    return a.start == b.start && a.end == b.end && a.kind == b.kind && a.object == b.object && a.offset == b.offset &&
           a.pat_index == b.pat_index && a.mapped == b.mapped && a.pin.get() == b.pin.get();
  };
  auto in = [&same](const List<Vma>& list, const Vma& v) {
    uint64_t lo = 0, hi = list.count();
    while (lo < hi) {
      const uint64_t mid = lo + (hi - lo) / 2;
      if (list[mid].start < v.start) lo = mid + 1;
      else hi = mid;
    }
    return lo < list.count() && same(list[lo], v);
  };
  for (const Vma& v : vm.vmas)
    if (v.mapped && !in(saved, v)) (void)vm.ppgtt.unmap(v.start, v.end - v.start);
  // What differs goes back in (looked up in the current list, which still holds the mappings left as they were).
  for (Vma& v : saved) {
    if (!v.mapped || in(vm.vmas, v)) continue;
    (void)map_vma(vm, v);   // (a purged object stays on the scratch page: mapped is then false)
  }
  vm.vmas.clear();
  for (const Vma& v : saved) (void)vm.vmas.push_back(v);   // the capacity is that of the list before the bind
}

// 17.2 prefetch: the object moved to the region asked for (its mappings in every VM off the GPU first, 9.7), then this VM's mappings
// of it mapped again. A userptr range is pinned again when the process's mapping changed.
XeHpgStatus XeHpgVms::prefetch(Vm& vm, const XeBindStep& step, Retired& retired) {
  if (step.kind == XeVmaKind::Userptr) {
    for (Vma& v : vm.vmas) {
      if (v.end <= step.start || v.start >= step.end || v.kind != XeVmaKind::Userptr) continue;
      if (v.pin && v.mapped && !v.pin->source->changed(v.pin->handle)) continue;
      SharedPointer<UserPin> pin;
      XeHpgStatus st = pin_range(v.offset, v.end - v.start, &pin);
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
      st = unmap_vma(vm, v, retired);
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
      if (v.pin) (void)retired.pins.push_back(v.pin);
      v.pin = pin;
      st = map_vma(vm, v);
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    }
    return XeHpgStatus::Ok;
  }
  if (step.kind != XeVmaKind::Object) return XeHpgStatus::Ok;   // null ranges have no storage
  XeHpgObjectInfo info;
  if (!objects_.info(step.object_token, &info)) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool want_local = objects_.has_local() && (step.region == kPrefetchLocal || (step.region == kPrefetchPreferred && info.prefer_local));
  XeHpgStatus st = XeHpgStatus::Ok;
  if (!info.resident) {
    XeHpgBacking b;
    st = objects_.backing(step.object_token, &b);
  } else if (want_local && info.evicted) {
    st = unbind_object_locked(step.object_token, retired);
    if (st == XeHpgStatus::Ok) st = objects_.restore(step.object_token);
  } else if (!want_local && info.backing.region == XeHpgRegion::Local) {
    st = unbind_object_locked(step.object_token, retired);
    if (st == XeHpgStatus::Ok) st = objects_.evict(step.object_token);
  }
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  for (Vma& v : vm.vmas) {
    if (v.kind != XeVmaKind::Object || v.object != step.object_token || v.mapped) continue;
    st = map_vma(vm, v);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  return XeHpgStatus::Ok;
}

// Every mapping of `object` in every VM onto the scratch page, then the TLBs clean (with `retired` of the caller carried along).
XeHpgStatus XeHpgVms::unbind_object_locked(uint64_t object, Retired& retired) {
  uint64_t count = 0;
  ObjectCursor cursor;
  for (bool more = vms_.first(&cursor); more; more = vms_.next(&cursor))
    for (const Vma& v : vms_.element(cursor)->value->vmas) count += v.kind == XeVmaKind::Object && v.object == object && v.mapped;
  if (!retired.objects.reserve(retired.objects.count() + count) ||
      !held_objects_.reserve(held_objects_.count() + retired.objects.count() + count)) [[unlikely]]
    return XeHpgStatus::OutOfMemory;
  for (bool more = vms_.first(&cursor); more; more = vms_.next(&cursor)) {
    Vm& vm = *vms_.element(cursor)->value;
    for (Vma& v : vm.vmas) {
      if (v.kind != XeVmaKind::Object || v.object != object) continue;
      const XeHpgStatus st = unmap_vma(vm, v, retired);
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    }
  }
  if (!retired.flush) return XeHpgStatus::Ok;
  // The storage moves next: the TLBs must be clean now, not at the end of the bind.
  const XeHpgStatus st = invalidate_all();
  if (st == XeHpgStatus::Ok) retired.flush = false;
  return st;
}

XeHpgStatus XeHpgVms::unbind_object_pages(uint64_t object) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return XeHpgStatus::NotReady;
  Retired retired(allocator_);
  const XeHpgStatus st = unbind_object_locked(object, retired);
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    retired.flush = true;
    (void)finish(retired);   // holds the object until an invalidation succeeds
  }
  return st;
}

XeHpgStatus XeHpgVms::revalidate(uint32_t id, uint32_t* mapped) {
  if (mapped) *mapped = 0;
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find(id);
  if (!vm) [[unlikely]] return XeHpgStatus::BadArgument;
  for (Vma& v : vm->vmas) {
    if (v.kind != XeVmaKind::Object || v.mapped) continue;
    XeHpgObjectInfo info;
    if (!objects_.info(v.object, &info) || info.purged) continue;   // stays on the scratch page
    const XeHpgStatus st = map_vma(*vm, v);   // no entry was present here: no invalidation (9.4)
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    if (mapped) ++*mapped;
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgVms::repin_userptrs(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find(id);
  if (!vm) [[unlikely]] return XeHpgStatus::BadArgument;
  Retired retired(allocator_);
  const uint64_t n = vm->vmas.count();
  if (!retired.pins.reserve(n) || !held_pins_.reserve(held_pins_.count() + n)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  XeHpgStatus result = XeHpgStatus::Ok;
  for (Vma& v : vm->vmas) {
    if (v.kind != XeVmaKind::Userptr) continue;
    if (v.pin && v.mapped && !v.pin->source->changed(v.pin->handle)) continue;
    SharedPointer<UserPin> pin;
    XeHpgStatus st = pin_range(v.offset, v.end - v.start, &pin);
    if (st == XeHpgStatus::Ok || st == XeHpgStatus::Fault) {
      // The old pages leave the table either way: they are no longer the process's.
      const XeHpgStatus un = unmap_vma(*vm, v, retired);
      if (un != XeHpgStatus::Ok) [[unlikely]] st = un;
      if (v.pin) (void)retired.pins.push_back(v.pin);
      v.pin = pin;
      if (st == XeHpgStatus::Ok) st = map_vma(*vm, v);
    }
    if (st != XeHpgStatus::Ok && result == XeHpgStatus::Ok) [[unlikely]] result = st;
  }
  const XeHpgStatus flushed = finish(retired);
  return result != XeHpgStatus::Ok ? result : flushed;
}

XeHpgStatus XeHpgVms::invalidate_range(uint32_t id, uint64_t start, uint64_t end) {
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find(id);
  if (!vm || start >= end) [[unlikely]] return XeHpgStatus::BadArgument;
  Retired retired(allocator_);
  uint64_t count = 0;
  for (const Vma& v : vm->vmas) count += v.kind == XeVmaKind::Object && v.mapped && v.start < end && v.end > start;
  if (!retired.objects.reserve(count) || !held_objects_.reserve(held_objects_.count() + count)) [[unlikely]]
    return XeHpgStatus::OutOfMemory;
  for (Vma& v : vm->vmas) {
    if (v.kind != XeVmaKind::Object || v.end <= start || v.start >= end) continue;
    const XeHpgStatus st = unmap_vma(*vm, v, retired);
    if (st != XeHpgStatus::Ok) [[unlikely]] {
      (void)finish(retired);
      return st;
    }
  }
  return finish(retired);
}

bool XeHpgVms::object_busy(uint64_t object) {
  kernel::ScopedMutex guard(mutex_);
  for (uint64_t held : held_objects_)
    if (held == object) return true;
  ObjectCursor cursor;
  for (bool more = vms_.first(&cursor); more; more = vms_.next(&cursor))
    for (const Vma& v : vms_.element(cursor)->value->vmas)
      if (v.kind == XeVmaKind::Object && v.object == object) return true;
  return false;
}

// ------------------------------------------------------------------------------------------------------------------------- 9.8

XeHpgStatus XeHpgVms::invalidate_all() {
  XeHpgStatus result = XeHpgStatus::Ok;
  for (uint32_t k = 0; k < 2; ++k) {
    const XeHpgGtState* g = device_.gt(kGts[k]);
    if (!g || !tlb_[k]) continue;
    // Every engine of the GT that has an invalidation register (9.8: all of them on this family; all domains are held, so all are awake).
    uint32_t awake = 0;
    for (uint32_t i = 0; i < g->engines.count && i < 32; ++i) {
      uint32_t offset = 0, bit = 0;
      bool masked = false;
      const intel_mem::EngineInstance e{g->engines.engines[i].engine_class, static_cast<uint8_t>(g->engines.engines[i].instance)};
      if (tlb_[k]->ppgtt_register(e, &offset, &bit, &masked)) awake |= 1u << i;
    }
    const XeHpgStatus st = invalidate_engine_tlbs(g->engines, awake, *tlb_[k]);
    if (st != XeHpgStatus::Ok && result == XeHpgStatus::Ok) [[unlikely]] result = st;
  }
  if (result == XeHpgStatus::Ok) {
    __atomic_add_fetch(&invalidations_, 1, __ATOMIC_RELAXED);
    // Whatever an earlier failure held back is unreachable now.
    held_pins_.clear();
    held_objects_.clear();
    held_vms_.clear();
  }
  return result;
}

XeHpgStatus XeHpgVms::finish(Retired& retired) {
  if (!retired.flush) return XeHpgStatus::Ok;   // nothing present changed: the pins can go now
  const XeHpgStatus st = invalidate_all();
  if (st == XeHpgStatus::Ok) return st;
  // A TLB may still hold these pages: keep them (the room was reserved by the caller where it could be; else as far as it goes).
  for (const SharedPointer<UserPin>& pin : retired.pins) (void)held_pins_.push_back(pin);
  for (uint64_t object : retired.objects) (void)held_objects_.push_back(object);
  return st;
}

// ------------------------------------------------------------------------------------------------------------------------- queries

bool XeHpgVms::vma(uint32_t id, uint64_t address, XeHpgVmaInfo* out) {
  *out = XeHpgVmaInfo{};
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find(id);
  if (!vm) return false;
  for (const Vma& v : vm->vmas) {
    if (address < v.start || address >= v.end) continue;
    out->start = v.start;
    out->end = v.end;
    out->kind = v.kind;
    out->object = v.object;
    out->offset = v.offset;
    out->pat_index = v.pat_index;
    out->mapped = v.mapped;
    return true;
  }
  return false;
}

uint32_t XeHpgVms::vma_count(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find(id);
  return vm ? static_cast<uint32_t>(vm->vmas.count()) : 0;
}

bool XeHpgVms::entry(uint32_t id, uint64_t address, uint64_t* pte) {
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = find(id);
  uint32_t level = 0;
  return vm && vm->ppgtt.entry_for(address, pte, &level);
}

uint32_t XeHpgVms::held_pins() {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(held_pins_.count());
}

}  // namespace hardware::intel_xehpg
