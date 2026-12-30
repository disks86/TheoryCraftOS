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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgI915Backend.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgXeBackend.hpp"

namespace hardware::intel_xehpg {

using intel_mem::EngineClass;
using intel_mem::I915CacheLevel;
using intel_mem::I915ObjectKind;
using intel_mem::IntelMemDmaFence;
using intel_mem::IntelMemI915Context;
using intel_mem::IntelMemI915Object;
using intel_mem::XeBindStep;
using intel_mem::XeStepOp;
namespace err = intel_mem::err;
namespace u = intel_mem::uapi_i915;
using FenceRef = SharedPointer<IntelMemDmaFence>;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kLocalPage = 64 * 1024;
constexpr GtKind kGts[2] = {GtKind::Primary, GtKind::Media};
constexpr EngineClass kClassOrder[5] = {EngineClass::Render, EngineClass::Copy, EngineClass::Video, EngineClass::VideoEnhance,
                                        EngineClass::Compute};

// The user half of a process's address space (access_ok): 47 bits on x86-64 (4-level paging), 48 bits on AArch64 (TTBR0).
#if defined(__aarch64__)
constexpr uint64_t kUserSpaceEnd = 1ull << 48;
#else
constexpr uint64_t kUserSpaceEnd = (1ull << 47) - kPage;
#endif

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

// I915_CONTEXT_PARAM_PRIORITY (-1023 to 1023) on the three levels of the execlist scheduler.
XeHpgPriority priority_of(int32_t priority) {
  return priority < 0 ? XeHpgPriority::Low : priority > 0 ? XeHpgPriority::High : XeHpgPriority::Normal;
}

uint64_t context_key(const IntelMemI915Context& context) { return reinterpret_cast<uint64_t>(&context); }   // an identity, never dereferenced

}  // namespace

uint16_t i915_pat_index(const XeHpgIdentity& identity, I915CacheLevel level) {
  // 9.5's usage: DG2 index 0 write-back for normal buffers, 2 write-through, 3 uncached; Meteor Lake 3 for buffers the CPU reads
  // through a cached mapping (one-way coherent), 1 write-through, 2 uncached.
  constexpr uint16_t kDg2[4] = {3, 0, 0, 2};   // None, Llc, L3Llc, Wt
  constexpr uint16_t kMtl[4] = {2, 3, 3, 1};
  const uint32_t i = static_cast<uint32_t>(level) & 3u;
  return identity.dg2_class() ? kDg2[i] : kMtl[i];
}

intel_mem::I915GemConfig i915_gem_config(const XeHpgIdentity& identity) {
  intel_mem::I915GemConfig c;
  c.has_snoop = true;
  c.cpu_pat = true;
  c.has_aperture = false;
  c.pxp_available = false;
  c.swizzle = intel_mem::SwizzleModes{};
  c.lmem_min_page = identity.dg2_class() ? static_cast<uint32_t>(kLocalPage) : static_cast<uint32_t>(kPage);
  return c;
}

UniquePointer<XeHpgI915Device> XeHpgI915Device::create(IntelXeHpgDevice& device, XeHpgScheduler& scheduler, XeHpgObjects& objects,
                                                       XeHpgVms& vms, allocators::IAllocator& allocator, const XeHpgI915Config& config,
                                                       XeHpgStatus* status) {
  if (!config.sync_files || !config.waiter) [[unlikely]] {
    *status = XeHpgStatus::BadArgument;
    return UniquePointer<XeHpgI915Device>();
  }
  if (!device.running()) [[unlikely]] {
    *status = XeHpgStatus::NotReady;
    return UniquePointer<XeHpgI915Device>();
  }
  UniquePointer<XeHpgI915Device> d = UniquePointer<XeHpgI915Device>::make(allocator, device, scheduler, objects, vms, allocator, config);
  if (!d) [[unlikely]] {
    *status = XeHpgStatus::OutOfMemory;
    return d;
  }
  *status = d->init();
  if (*status != XeHpgStatus::Ok) [[unlikely]] d.reset();
  return d;
}

XeHpgI915Device::XeHpgI915Device(IntelXeHpgDevice& device, XeHpgScheduler& scheduler, XeHpgObjects& objects, XeHpgVms& vms,
                                 allocators::IAllocator& allocator, const XeHpgI915Config& config)
    : device_(device), scheduler_(scheduler), objects_(objects), vms_(vms), allocator_(allocator), config_(config), records_(allocator),
      record_order_(allocator), doomed_(allocator), vms_by_token_(allocator), entries_(allocator), requests_(allocator),
      in_flight_(allocator) {
  for (auto& row : uabi_)
    for (uint32_t& e : row) e = kNoEngine;
}

XeHpgStatus XeHpgI915Device::init() {
  const XeHpgIdentity& identity = device_.identity();
  XeHpgUapiInputs in;
  XeHpgStatus st = device_.uapi_inputs(config_.system_memory_bytes, config_.system_free_bytes, &in);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = make_i915_facts(identity, in, &facts_);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  gem_config_ = i915_gem_config(identity);
  reserved_page_ = identity.graphics_version >= 1255 && identity.graphics_version <= 1271;

  // 17.1: uabi instances count the engines of a class across both GTs, primary first, in engine-list order (make_i915_facts).
  for (uint32_t c = 0; c < 5; ++c) {
    uint32_t next = 0;
    for (const GtKind kind : kGts) {
      const XeHpgGtState* gt = device_.gt(kind);
      if (!gt) continue;
      for (const XeHpgEngine& e : gt->engines.view()) {
        if (e.engine_class != kClassOrder[c]) continue;
        uint32_t index = 0;
        if (next < 2 * kMaxEngines && scheduler_.engine_index(kind, e.engine_class, e.instance, &index)) uabi_[c][next] = index;
        ++next;
      }
    }
  }

  gem_ = UniquePointer<intel_mem::IntelMemI915Gem>::make(allocator_, facts_, gem_config_, *this, *config_.waiter, allocator_);
  bindings_ = UniquePointer<intel_mem::IntelMemI915Bindings>::make(allocator_, *gem_, *this, *config_.waiter, allocator_);
  sync_ = UniquePointer<intel_mem::IntelMemSyncObjects>::make(allocator_, *config_.waiter, *config_.sync_files, allocator_);
  if (!gem_ || !bindings_ || !sync_) [[unlikely]] return XeHpgStatus::OutOfMemory;
  gem_->set_observer(bindings_.get());
  return XeHpgStatus::Ok;
}

XeHpgI915Device::~XeHpgI915Device() {
  stop_worker();
  List<SharedPointer<intel_mem::I915RequestResources>> resources(allocator_);
  List<SharedPointer<IntelMemI915Context>> contexts(allocator_);
  {
    kernel::ScopedMutex guard(mutex_);
    ObjectCursor cursor;
    for (bool more = entries_.first(&cursor); more; more = entries_.next(&cursor)) {
      Entry& e = *entries_.element(cursor)->value;
      destroy_entry_locked(e);
      if (e.context) (void)contexts.push_back(static_cast<SharedPointer<IntelMemI915Context>&&>(e.context));
    }
    entries_.clear();
    for (bool more = requests_.first(&cursor); more; more = requests_.next(&cursor))
      (void)requests_.element(cursor)->value->fence->signal(true);
    requests_.clear();
    for (InFlight& f : in_flight_) (void)resources.push_back(static_cast<SharedPointer<intel_mem::I915RequestResources>&&>(f.resources));
    in_flight_.clear();
  }
  // Outside the lock: the last references to contexts, VMs and objects come back into the bindings, the VM backend and the GEM manager.
  resources.clear();
  contexts.clear();
  sync_.reset();
  bindings_.reset();
  gem_.reset();
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  for (bool more = vms_by_token_.first(&cursor); more; more = vms_by_token_.next(&cursor)) {
    Vm& vm = vms_by_token_.element(cursor)->value;
    vms_.destroy_vm(vm.id);
    if (vm.reserved_object != 0) (void)doomed_.push_back(vm.reserved_object);
  }
  vms_by_token_.clear();
  for (bool more = records_.first(&cursor); more; more = records_.next(&cursor)) {
    Record& r = *records_.element(cursor)->value;
    unpin_user_locked(r);
    if (r.storage != 0 && !vms_.object_busy(r.storage)) objects_.destroy(r.storage);
  }
  records_.clear();
  // What a TLB may still reach stays to XeHpgObjects::stop (the device is going: nothing runs).
  for (uint64_t token : doomed_)
    if (!vms_.object_busy(token)) objects_.destroy(token);
  doomed_.clear();
}

bool XeHpgI915Device::start_worker() {
  if (worker_) return true;
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  worker_ = kernel::spawn(&XeHpgI915Device::worker_main, this, "intel-xehpg-i915");
  return worker_ != nullptr;
}

void XeHpgI915Device::stop_worker() {
  if (!worker_) return;
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  wake_.set();
  (void)kernel::join(worker_, 0);
  worker_ = nullptr;
}

void XeHpgI915Device::worker_main(void* context) {
  XeHpgI915Device* self = static_cast<XeHpgI915Device*>(context);
  while (!__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) {
    (void)self->wake_.wait(kTickUs);
    if (__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) break;
    self->process();
  }
}

// ---------------------------------------------------------------- objects

XeHpgI915Device::Record* XeHpgI915Device::find_record(const IntelMemI915Object& object) {
  // An imported object's token is the DRM layer's attachment, not one of this backend's: it must never select a record of ours.
  if (object.kind == I915ObjectKind::Imported) [[unlikely]] return nullptr;
  SharedPointer<Record>* r = records_.find(object.backend_token);
  return r ? r->get() : nullptr;
}

XeHpgStatus XeHpgI915Device::make_room() {
  // The oldest local object that may also live in system memory and that no VM maps (nor any TLB reaches) goes to system memory with
  // its CCS (9.7). Bound objects stay: their bindings would have to wait for the requests that use them.
  for (uint64_t token : record_order_) {
    XeHpgObjectInfo info;
    if (!objects_.info(token, &info) || !info.resident || info.backing.region != XeHpgRegion::Local || vms_.object_busy(token)) continue;
    const SharedPointer<Record>* owner = nullptr;
    ObjectCursor cursor;
    for (bool more = records_.first(&cursor); more && !owner; more = records_.next(&cursor))
      if (records_.element(cursor)->value->storage == token) owner = &records_.element(cursor)->value;
    if (!owner || !(*owner)->may_system) continue;
    if (objects_.evict(token) != XeHpgStatus::Ok) [[unlikely]] continue;
    ++counters_.evictions;
    return XeHpgStatus::Ok;
  }
  return XeHpgStatus::NoSpace;
}

int32_t XeHpgI915Device::init_object(IntelMemI915Object& object) {
  kernel::ScopedMutex guard(mutex_);
  // Room in every list the record may join, so that release cannot fail.
  const uint64_t n = records_.count() + 1;
  if (!records_.reserve(n) || !record_order_.reserve(record_order_.count() + 1) || !doomed_.reserve(doomed_.count() + 1)) [[unlikely]]
    return -err::kNoMem;
  SharedPointer<Record> r = SharedPointer<Record>::make(allocator_, allocator_);
  if (!r) [[unlikely]] return -err::kNoMem;
  r->kind = object.kind;
  r->size = object.size;
  if (object.kind == I915ObjectKind::Userptr) {
    if (!config_.user_pages) [[unlikely]] return -err::kNoDev;
    r->user_address = object.user_address;
  } else if (object.kind == I915ObjectKind::Imported) {
    return -err::kInval;   // imported objects are made by IntelMemI915Gem::make_imported, which does not ask the backend
  } else {
    // No PXP session exists (13.2, K2).
    if (object.protected_content) [[unlikely]] return -err::kNoDev;
    XeHpgObjectDesc d;
    d.size = object.size;
    d.allow_system = false;
    for (uint32_t i = 0; i < object.placement_count; ++i) {
      const uint8_t p = object.placements[i];
      const bool local = p != intel_mem::kI915ImplicitSystem && p < facts_.region_count && facts_.regions[p].memory_class == 1;
      d.allow_local |= local;
      d.allow_system |= !local;
      if (i == 0) d.prefer_local = local;
    }
    if (d.allow_local && !objects_.has_local()) [[unlikely]] return -err::kInval;
    d.cpu_visible = d.allow_local && !object.gpu_only;
    d.defer_backing = true;   // pages at first use (get_pages)
    r->may_local = d.allow_local;
    r->may_system = d.allow_system;
    const XeHpgStatus st = objects_.create(d, &r->storage);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st == XeHpgStatus::BadArgument ? -err::kTooBig : errno_of(st);
    (void)record_order_.push_back(r->storage);
  }
  const uint64_t token = ++next_token_;
  (void)records_.put(token, r);
  object.backend_token = token;
  return 0;
}

void XeHpgI915Device::release_object(IntelMemI915Object& object) {
  kernel::ScopedMutex guard(mutex_);
  Record* r = find_record(object);
  if (!r) return;
  unpin_user_locked(*r);
  if (r->storage != 0) {
    for (uint64_t i = 0; i < record_order_.count(); ++i)
      if (record_order_[i] == r->storage) {
        (void)record_order_.remove_at(i);
        break;
      }
    if (vms_.object_busy(r->storage)) (void)doomed_.push_back(r->storage);   // reserved by init_object
    else objects_.destroy(r->storage);
  }
  (void)records_.remove(object.backend_token);
}

int32_t XeHpgI915Device::pin_user_locked(Record& r) {
  if (r.pinned) return 0;
  if (!config_.user_pages) [[unlikely]] return -err::kNoDev;
  if (!r.pages.resize(r.size / kPage)) [[unlikely]] return -err::kNoMem;
  const XeHpgStatus st = config_.user_pages->pin(r.user_address, r.pages.view(), &r.pin);
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    r.pages.clear();
    return errno_of(st);
  }
  r.pinned = true;
  return 0;
}

void XeHpgI915Device::unpin_user_locked(Record& r) {
  if (!r.pinned) return;
  config_.user_pages->unpin(r.pin);
  r.pinned = false;
  r.pages.clear();
}

int32_t XeHpgI915Device::get_pages(IntelMemI915Object& object) {
  kernel::ScopedMutex guard(mutex_);
  Record* r = find_record(object);
  if (!r) [[unlikely]] return -err::kInval;
  if (r->kind == I915ObjectKind::Userptr) return pin_user_locked(*r);
  XeHpgBacking b;
  XeHpgStatus st = objects_.backing(r->storage, &b);
  while (st == XeHpgStatus::NoSpace && make_room() == XeHpgStatus::Ok) st = objects_.backing(r->storage, &b);
  if (st == XeHpgStatus::Invalid) [[unlikely]] return -err::kFault;   // purged
  return errno_of(st);
}

void XeHpgI915Device::put_pages(IntelMemI915Object& object, bool discard) {
  kernel::ScopedMutex guard(mutex_);
  Record* r = find_record(object);
  if (!r) return;
  if (r->kind == I915ObjectKind::Userptr) {
    unpin_user_locked(*r);
    return;
  }
  // Kept pages stay where they are: storage of this unit has no backing file to swap to, so "kept" is the storage itself. Discarded
  // pages go now, or once no TLB reaches them (free_doomed_locked purges then).
  if (!discard) return;
  objects_.set_purgeable(r->storage, true);
  if (!vms_.object_busy(r->storage)) (void)objects_.purge(r->storage);
}

int32_t XeHpgI915Device::storage_view(Record& r, uint64_t offset, uint64_t bytes, uint8_t** out) {
  if (offset > r.size || bytes > r.size - offset) [[unlikely]] return -err::kInval;
  XeHpgBacking b;
  const XeHpgStatus st = objects_.backing(r.storage, &b);
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  // Local memory has no CPU path here: nothing on this family reads or writes an object from the kernel (no relocations or command
  // parser from 12.55; pread / pwrite are EOPNOTSUPP), and BAR 2 covers only part of it (status file, open gaps).
  if (b.region != XeHpgRegion::System) [[unlikely]] return -err::kNoDev;
  *out = driver::dma_pointer(b.address) + offset;
  return 0;
}

int32_t XeHpgI915Device::read_object(IntelMemI915Object& object, uint64_t offset, ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  Record* r = find_record(object);
  if (!r) [[unlikely]] return -err::kInval;
  if (r->kind == I915ObjectKind::Userptr) {
    if (!r->pinned || offset > r->size || out.size() > r->size - offset) [[unlikely]] return -err::kInval;
    uint64_t done = 0;
    while (done < out.size()) {
      const uint64_t at = offset + done;
      const uint64_t chunk = kPage - at % kPage < out.size() - done ? kPage - at % kPage : out.size() - done;
      const ConstByteView src(driver::dma_pointer(r->pages[at / kPage]) + at % kPage, chunk);
      out.subview(done, chunk).copy_from(src);
      done += chunk;
    }
    return 0;
  }
  uint8_t* p = nullptr;
  const int32_t got = storage_view(*r, offset, out.size(), &p);
  if (got != 0) [[unlikely]] return got;
  out.copy_from(ConstByteView(p, out.size()));
  return 0;
}

int32_t XeHpgI915Device::write_object(IntelMemI915Object& object, uint64_t offset, ConstByteView in) {
  kernel::ScopedMutex guard(mutex_);
  Record* r = find_record(object);
  if (!r) [[unlikely]] return -err::kInval;
  if (r->kind == I915ObjectKind::Userptr) {
    if (!r->pinned || offset > r->size || in.size() > r->size - offset) [[unlikely]] return -err::kInval;
    uint64_t done = 0;
    while (done < in.size()) {
      const uint64_t at = offset + done;
      const uint64_t chunk = kPage - at % kPage < in.size() - done ? kPage - at % kPage : in.size() - done;
      ByteView(driver::dma_pointer(r->pages[at / kPage]) + at % kPage, chunk).copy_from(in.subview(done, chunk));
      done += chunk;
    }
    return 0;
  }
  uint8_t* p = nullptr;
  const int32_t got = storage_view(*r, offset, in.size(), &p);
  if (got != 0) [[unlikely]] return got;
  ByteView(p, in.size()).copy_from(in);
  return 0;
}

void XeHpgI915Device::clflush(IntelMemI915Object& object) {
  kernel::ScopedMutex guard(mutex_);
  Record* r = find_record(object);
  if (!r) return;
  if (r->kind == I915ObjectKind::Userptr) {
    for (uint64_t page : r->pages) driver::dma_clean(ConstByteView(driver::dma_pointer(page), kPage));
    return;
  }
  XeHpgObjectInfo info;
  // Local memory is reached through a write-combining BAR, never through the CPU caches: nothing to write back there.
  if (!objects_.info(r->storage, &info) || !info.resident || info.backing.region != XeHpgRegion::System) return;
  driver::dma_clean(ConstByteView(driver::dma_pointer(info.backing.address), info.backing.size));
}

void XeHpgI915Device::flush_ggtt_writes() {
  // The posting read of 9.2 of MemoryAndSubmission.md (the CPU has no GTT aperture here, so nothing writes through one; the read keeps
  // the rule for any write the GGTT window took).
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (intel_mem::IntelMemUncore* uncore = device_.uncore(GtKind::Primary)) {
    uint32_t value = 0;
    (void)uncore->read32(intel_mem::IntelMemGgtt::kPostingRead, &value);
  }
}

uint64_t XeHpgI915Device::ggtt_total() {
  intel_mem::IntelMemGgtt* ggtt = device_.ggtt();
  return ggtt ? ggtt->address_space() : 0;
}

void XeHpgI915Device::aperture(uint64_t* total, uint64_t* unavailable) {
  // The whole GGTT is the kernel's: user objects never get a GGTT binding on this family (full PPGTT, no secure batches, 9.3).
  *total = ggtt_total();
  *unavailable = *total;
}

// GEM_SET_TILING is refused before the backend is asked (no fence registers: EOPNOTSUPP), and so is GEM_SET_CACHING (ENODEV on a
// discrete part, EOPNOTSUPP from 12.70): if a caller came here anyway, the same answer.
int32_t XeHpgI915Device::tiling_changed(IntelMemI915Object&) { return -err::kOpNotSupp; }
int32_t XeHpgI915Device::cache_level_changed(IntelMemI915Object&) { return device_.identity().dg2_class() ? -err::kNoDev : -err::kOpNotSupp; }
// GEM_MMAP is refused on discrete parts and above 12.0 before the backend is asked: the same answer.
int32_t XeHpgI915Device::map_shmem(IntelMemI915Object&, uint64_t, uint64_t, bool, uint64_t*) { return -err::kOpNotSupp; }

bool XeHpgI915Device::user_range_ok(uint64_t address, uint64_t size) {
  return size != 0 && address <= kUserSpaceEnd && size <= kUserSpaceEnd - address;
}

int32_t XeHpgI915Device::userptr_probe(uint64_t address, uint64_t size) {
  if (!config_.user_pages) [[unlikely]] return -err::kNoDev;
  if ((address % kPage) != 0 || (size % kPage) != 0 || size == 0) [[unlikely]] return -err::kInval;
  List<uint64_t> pages(allocator_);
  if (!pages.resize(size / kPage)) [[unlikely]] return -err::kNoMem;
  uint64_t handle = 0;
  const XeHpgStatus st = config_.user_pages->pin(address, pages.view(), &handle);
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  config_.user_pages->unpin(handle);
  return 0;
}

XeHpgStatus XeHpgI915Device::object_backing(const IntelMemI915Object& object, XeHpgBacking* out) {
  kernel::ScopedMutex guard(mutex_);
  Record* r = find_record(object);
  if (!r || r->storage == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  return objects_.backing(r->storage, out);
}

void XeHpgI915Device::free_doomed_locked() {
  for (uint64_t i = 0; i < doomed_.count();) {
    if (vms_.object_busy(doomed_[i])) {
      ++i;
      continue;
    }
    objects_.destroy(doomed_[i]);
    (void)doomed_.remove_at(i);
  }
  // Discarded pages whose TLBs were not clean when they were given back.
  for (uint64_t token : record_order_) {
    XeHpgObjectInfo info;
    if (objects_.info(token, &info) && info.purgeable && info.resident && !vms_.object_busy(token)) (void)objects_.purge(token);
  }
}

// ---------------------------------------------------------------- bindings

int32_t XeHpgI915Device::bind(uint64_t space, IntelMemI915Object& object, uint64_t address, uint8_t tables) {
  // Every address space is a VM (no user range in the GGTT, see the top of the header).
  if (tables != intel_mem::kI915BindLocal) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = vms_by_token_.find(space);
  Record* r = find_record(object);
  if (!vm || !r) [[unlikely]] return -err::kInval;
  const uint64_t limit = reserved_page_ ? kReservedVa : kVmAddressLimit;
  if (address > limit || object.size > limit - address) [[unlikely]] return -err::kInval;
  XeBindStep step;
  step.op = XeStepOp::Map;
  step.start = address;
  step.end = address + object.size;
  step.pat_index = object.pat_set_by_user ? object.pat_index : i915_pat_index(device_.identity(), object.cache_level);
  if (r->kind == I915ObjectKind::Userptr) {
    step.kind = intel_mem::XeVmaKind::Userptr;
    step.offset = r->user_address;
  } else {
    step.kind = intel_mem::XeVmaKind::Object;
    step.object_token = r->storage;
  }
  FenceRef fence;
  const XeHpgStatus st = vms_.bind(vm->id, 0, ArrayView<const XeBindStep>(&step, 1), {}, &fence);
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  // No bind of this backend waits for anything, so XeHpgVms applies it at once.
  if (!fence->signaled()) [[unlikely]] return -err::kIo;
  if (fence->failed()) [[unlikely]] return -err::kNoMem;   // a page table could not be allocated: the VM is as it was
  ++vm->generation;
  return 0;
}

void XeHpgI915Device::unbind(uint64_t space, uint64_t address, uint64_t bytes, uint8_t tables) {
  if (tables != intel_mem::kI915BindLocal) [[unlikely]] return;
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = vms_by_token_.find(space);
  if (!vm) return;
  const uint64_t limit = reserved_page_ ? kReservedVa : kVmAddressLimit;
  const uint64_t end = address > limit || bytes > limit - address ? limit : address + bytes;
  if (end <= address) return;
  XeBindStep step;
  step.op = XeStepOp::Unmap;
  step.start = address;
  step.end = end;
  FenceRef fence;
  // The unmap removes entries and then invalidates the TLBs (9.8) before the fence signals; when that invalidation fails, XeHpgVms holds
  // what was mapped (object_busy) until one succeeds, so the storage is not reused meanwhile.
  (void)vms_.bind(vm->id, 0, ArrayView<const XeBindStep>(&step, 1), {}, &fence);
  ++vm->generation;
}

int32_t XeHpgI915Device::pin_fence(uint64_t, const intel_mem::FenceRegion&) { return -err::kNoDev; }
void XeHpgI915Device::unpin_fence(uint64_t) {}     // no fence registers (pin_fence never gives one)
void XeHpgI915Device::release_fence(uint64_t) {}   // likewise

// ---------------------------------------------------------------- address spaces

int32_t XeHpgI915Device::reserve_page(Vm& vm) {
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
  FenceRef fence;
  st = vms_.bind(vm.id, 0, ArrayView<const XeBindStep>(&step, 1), {}, &fence);
  if (st == XeHpgStatus::Ok && (!fence->signaled() || fence->failed())) [[unlikely]] st = XeHpgStatus::OutOfMemory;
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    objects_.destroy(object);   // never mapped (a failed bind leaves the VM as it was)
    return errno_of(st);
  }
  vm.reserved_object = object;
  return 0;
}

int32_t XeHpgI915Device::create_vm(uint64_t* token, uint64_t* total) {
  *token = 0;
  *total = 0;
  kernel::ScopedMutex guard(mutex_);
  if (!vms_by_token_.reserve(vms_by_token_.count() + 1) || !doomed_.reserve(doomed_.count() + 1)) [[unlikely]] return -err::kNoMem;
  Vm vm;
  const XeHpgStatus st = vms_.create_vm(false, &vm.id);
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  if (reserved_page_) {
    const int32_t r = reserve_page(vm);
    if (r != 0) [[unlikely]] {
      vms_.destroy_vm(vm.id);
      return r;
    }
  }
  const uint64_t t = ++next_token_;
  (void)vms_by_token_.put(t, vm);
  *token = t;
  *total = reserved_page_ ? kReservedVa : kVmAddressLimit;
  return 0;
}

void XeHpgI915Device::destroy_vm(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  Vm* vm = vms_by_token_.find(token);
  if (!vm) return;
  vms_.destroy_vm(vm->id);
  if (vm->reserved_object != 0) {
    if (vms_.object_busy(vm->reserved_object)) (void)doomed_.push_back(vm->reserved_object);   // reserved by create_vm
    else objects_.destroy(vm->reserved_object);
  }
  (void)vms_by_token_.remove(token);
}

bool XeHpgI915Device::vm_id(uint64_t token, uint32_t* vm) {
  kernel::ScopedMutex guard(mutex_);
  const Vm* v = vms_by_token_.find(token);
  if (!v) return false;
  *vm = v->id;
  return true;
}

// ---------------------------------------------------------------- submission

bool XeHpgI915Device::engine_of(uint16_t engine_class, uint16_t instance, uint32_t* index) const {
  if (engine_class >= 5 || instance >= 2 * kMaxEngines || uabi_[engine_class][instance] == kNoEngine) return false;
  *index = uabi_[engine_class][instance];
  return true;
}

bool XeHpgI915Device::candidates(const intel_mem::I915ExecEngines& engines, uint32_t batch, uint64_t* mask) const {
  // Physical: one engine. Balanced: the siblings. Parallel: batch b's siblings (one each without the GuC, as the engine map allows).
  const uint64_t first = uint64_t{batch} * engines.siblings;
  if (engines.siblings == 0 || first + engines.siblings > engines.engines.count()) [[unlikely]] return false;
  uint64_t m = 0;
  for (uint64_t i = first; i < first + engines.siblings; ++i) {
    const uint32_t packed = engines.engines[i];
    uint32_t index = 0;
    if (!engine_of(static_cast<uint16_t>(packed & 0xFFFF), static_cast<uint16_t>(packed >> 16), &index) || index >= 64) [[unlikely]]
      return false;
    m |= uint64_t{1} << index;
  }
  *mask = m;
  return m != 0;
}

void XeHpgI915Device::destroy_entry_locked(Entry& entry) {
  for (const Hw& h : entry.hw) {
    scheduler_.destroy_context(h.context);
    if (engine_contexts_[h.engine] != 0) --engine_contexts_[h.engine];
  }
  entry.hw.clear();
}

int32_t XeHpgI915Device::hardware_for(Entry& entry, IntelMemI915Context& context, uint64_t mask, const intel_mem::I915RequestParams& params,
                                      uint32_t* index) {
  for (uint64_t i = 0; i < entry.hw.count(); ++i) {
    Hw& h = entry.hw[i];
    if (h.candidates != mask) continue;
    const XeHpgPriority p = priority_of(params.priority);
    if (p != h.priority && scheduler_.set_priority(h.context, p) == XeHpgStatus::Ok) h.priority = p;
    *index = static_cast<uint32_t>(i);
    return 0;
  }
  if (!entry.hw.reserve(entry.hw.count() + 1)) [[unlikely]] return -err::kNoMem;
  // A virtual engine goes to the sibling with the fewest contexts (the lowest index first).
  uint32_t engine = kNoEngine;
  for (uint64_t m = mask; m != 0; m &= m - 1) {
    const uint32_t e = static_cast<uint32_t>(__builtin_ctzll(m));
    if (engine == kNoEngine || engine_contexts_[e] < engine_contexts_[engine]) engine = e;
  }
  // The context's VM: fixed once the context is real (IntelMemI915File sets it on proto-contexts only, before this first request).
  if (!context.vm) [[unlikely]] return -err::kInval;
  const Vm* vm = vms_by_token_.find(context.vm->token());
  XeHpgContextDesc d;
  if (!vm || !vms_.vm_root(vm->id, &d.pml4)) [[unlikely]] return -err::kInval;
  bool found = false;
  for (const GtKind kind : kGts) {
    const XeHpgGtState* gt = device_.gt(kind);
    for (uint32_t i = 0; gt && i < gt->engines.count && !found; ++i) {
      const XeHpgEngine& e = gt->engines.engines[i];
      uint32_t at = 0;
      if (scheduler_.engine_index(kind, e.engine_class, e.instance, &at) && at == engine) {
        d.gt = kind;
        d.engine_class = e.engine_class;
        d.instance = e.instance;
        found = true;
      }
    }
  }
  if (!found) [[unlikely]] return -err::kInval;
  d.scratch_va = reserved_page_ ? kReservedVa : 0;
  d.priority = priority_of(params.priority);
  // 15.4 with IoctlSemantics 1.12: a context that is not recoverable is banned at its first hang; a bannable one when it hangs again
  // within kI915FastHangUs; a context made non-bannable is never banned.
  d.ban = !params.recoverable ? XeHpgBanPolicy::Always : params.bannable ? XeHpgBanPolicy::Repeated : XeHpgBanPolicy::Never;
  d.fast_hang_us = kI915FastHangUs;
  Hw h;
  h.candidates = mask;
  h.engine = engine;
  h.priority = d.priority;
  h.vm = context.vm->token();
  h.user_class = XeHpgScheduler::user_class(d.engine_class);
  const XeHpgStatus st = scheduler_.create_context(d, &h.context);
  if (st != XeHpgStatus::Ok) [[unlikely]] return errno_of(st);
  ++engine_contexts_[engine];
  ++counters_.hardware_contexts;
  (void)entry.hw.push_back(h);
  *index = static_cast<uint32_t>(entry.hw.count() - 1);
  return 0;
}

uint32_t XeHpgI915Device::ring_space(const void*, IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines, uint32_t batch,
                                     FenceRef* oldest) {
  scheduler_.process();
  uint64_t mask = 0;
  if (!candidates(engines, batch, &mask)) [[unlikely]] return kContextRingBytes;   // create_request refuses it
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Entry>* e = entries_.find(context_key(context));
  if (!e) return kContextRingBytes;
  for (const Hw& h : (*e)->hw) {
    if (h.candidates != mask) continue;
    uint32_t free = 0;
    if (!scheduler_.ring_state(h.context, &free, oldest)) [[unlikely]] return kContextRingBytes;
    return free;
  }
  return kContextRingBytes;
}

int32_t XeHpgI915Device::create_request(const void* file, IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines,
                                        uint32_t batch, const intel_mem::I915RequestParams& params, intel_mem::I915RequestSlot* slot) {
  if (state_.terminally_wedged()) [[unlikely]] return -err::kIo;
  // Protected content needs a PXP session (13.2, K2); IntelMemI915File refuses such contexts before (PXP not available).
  if (params.protected_content) [[unlikely]] return -err::kNoDev;
  uint64_t mask = 0;
  if (!candidates(engines, batch, &mask)) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex guard(mutex_);
  if (!entries_.reserve(entries_.count() + 1) || !requests_.reserve(requests_.count() + 1) ||
      !in_flight_.reserve(in_flight_.count() + requests_.count() + 1)) [[unlikely]]
    return -err::kNoMem;
  const uint64_t key = context_key(context);
  SharedPointer<Entry>* found = entries_.find(key);
  SharedPointer<Entry> entry;
  if (found) {
    entry = *found;
  } else {
    entry = SharedPointer<Entry>::make(allocator_, allocator_);
    if (!entry) [[unlikely]] return -err::kNoMem;
    entry->file = file;
    (void)entries_.put(key, entry);
  }
  if (entry->cancelled) [[unlikely]] return -err::kIo;
  uint32_t hw = 0;
  const int32_t made = hardware_for(*entry, context, mask, params, &hw);
  if (made != 0) [[unlikely]] {
    if (entry->hw.count() == 0 && !entry->context) (void)entries_.remove(key);
    return made;
  }
  const Hw& h = entry->hw[hw];
  XeHpgContextState state;
  if (!scheduler_.context_state(h.context, &state) || state.banned) [[unlikely]] return -err::kIo;   // banned after a hang
  SharedPointer<Request> r = SharedPointer<Request>::make(allocator_, allocator_);
  if (!r) [[unlikely]] return -err::kNoMem;
  r->entry = key;
  r->context = h.context;
  r->vm = h.vm;
  r->hw = hw;
  r->fence = FenceRef::make(allocator_, allocator_, true, h.user_class);
  if (!r->fence) [[unlikely]] return -err::kNoMem;
  const uint64_t token = ++next_token_;
  (void)requests_.put(token, r);
  slot->token = token;
  slot->fence = r->fence;
  return 0;
}

int32_t XeHpgI915Device::await(intel_mem::I915RequestSlot& slot, const FenceRef& fence, bool) {
  // `submit_only` (I915_EXEC_FENCE_SUBMIT): the execlist scheduler cannot see when another engine's request starts, so the request waits
  // for that one to finish, which is never earlier than allowed (status file, open gaps).
  if (!fence || fence->signaled()) return 0;
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Request>* r = requests_.find(slot.token);
  if (!r) [[unlikely]] return -err::kInval;
  return (*r)->waits.push_back(fence) ? 0 : -err::kNoMem;
}

int32_t XeHpgI915Device::emit(intel_mem::I915RequestSlot& slot, ArrayView<const uint32_t> dwords) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Request>* found = requests_.find(slot.token);
  if (!found) [[unlikely]] return -err::kInval;
  Request& r = **found;
  if (dwords.size() > kMaxJobPayloadDwords - r.payload_count) [[unlikely]] return -err::kNoMem;
  // The last step that may fail (IntelMemI915Execbuffer calls queue() after it, which cannot): the waits merged into one fence and the
  // scheduler's job slot taken now, so that queue() allocates nothing.
  if (!r.reserved) {
    if (r.waits.count() == 1) {
      r.wait = r.waits[0];
    } else if (r.waits.count() > 1) {
      r.wait = IntelMemDmaFence::merge(allocator_, r.waits.view());
      if (!r.wait) [[unlikely]] return -err::kNoMem;
    }
    if (scheduler_.reserve_job(r.context) != XeHpgStatus::Ok) [[unlikely]] return -err::kNoMem;
    r.reserved = true;
  }
  ArrayView<uint32_t>(r.payload).subview(r.payload_count, dwords.size()).copy_from(dwords);
  r.payload_count += static_cast<uint32_t>(dwords.size());
  return 0;
}

void XeHpgI915Device::queue(intel_mem::I915RequestSlot& slot, bool skip, SharedPointer<intel_mem::I915RequestResources> resources) {
  {
    kernel::ScopedMutex guard(mutex_);
    SharedPointer<Request>* found = requests_.find(slot.token);
    if (!found) [[unlikely]] return;
    SharedPointer<Request> r = *found;
    (void)requests_.remove(slot.token);
    SharedPointer<Entry>* e = entries_.find(r->entry);
    if (e && !(*e)->context && resources) (*e)->context = resources->context;   // collected by process() once nobody else holds it
    bool run = !skip && r->payload_count != 0 && e && !(*e)->cancelled;
    if (run) {
      XeHpgJobDesc job;
      job.payload = ArrayView<const uint32_t>(r->payload, r->payload_count);
      job.wait = r->wait;
      job.reserved = r->reserved;
      job.fence = r->fence;
      Vm* vm = vms_by_token_.find(r->vm);
      Hw* h = r->hw < (*e)->hw.count() ? &(*e)->hw[r->hw] : nullptr;
      // 10.4: the TLBs of the context's engine are invalidated in the ring when its VM changed since its last job.
      job.tlb_invalidate = vm && h && vm->generation != h->seen_generation;
      FenceRef ignored;
      // Only a context the hardware banned in the meantime refuses it (the fence then fails, as i915's request does).
      run = scheduler_.submit(r->context, job, &ignored) == XeHpgStatus::Ok;
      if (run && vm && h) h->seen_generation = vm->generation;
    }
    if (!run && r->reserved) scheduler_.release_job(r->context);
    if (run) ++counters_.requests;
    else {
      ++counters_.skipped;
      (void)r->fence->signal(true);
    }
    // Reserved by create_request: the resources stay until the request retires (process()).
    (void)in_flight_.push_back(InFlight{r->fence, static_cast<SharedPointer<intel_mem::I915RequestResources>&&>(resources)});
  }
  wake_.set();
}

void XeHpgI915Device::chipset_flush() {
  // 6.6 of MemoryAndSubmission.md: the CPU's write buffers drained before the doorbell (the execlist submit is an uncached MMIO write,
  // which the fence orders after every store to the ring and the objects).
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

void XeHpgI915Device::process() {
  scheduler_.process();
  vms_.process();
  List<SharedPointer<intel_mem::I915RequestResources>> retired(allocator_);
  List<SharedPointer<IntelMemI915Context>> released(allocator_);
  {
    kernel::ScopedMutex guard(mutex_);
    (void)retired.reserve(in_flight_.count());
    for (uint64_t i = 0; i < in_flight_.count();) {
      if (!in_flight_[i].fence->signaled()) {
        ++i;
        continue;
      }
      if (in_flight_[i].resources) (void)retired.push_back(static_cast<SharedPointer<intel_mem::I915RequestResources>&&>(in_flight_[i].resources));
      (void)in_flight_.remove_at(i);
    }
    // 15.4: every reset the scheduler made counts for GET_RESET_STATS.
    const uint32_t hangs = scheduler_.hangs();
    for (; seen_hangs_ != hangs; ++seen_hangs_) state_.count_reset();
    ObjectCursor cursor;
    (void)released.reserve(entries_.count());
    for (bool more = entries_.first(&cursor); more;) {
      const uint64_t key = entries_.element(cursor)->key;
      Entry& e = *entries_.element(cursor)->value;
      bool busy = false;
      for (Hw& h : e.hw) {
        XeHpgContextState s;
        if (!scheduler_.context_state(h.context, &s)) continue;
        e.pending_guilty += s.guilty - h.seen_guilty;
        e.pending_innocent += s.innocent - h.seen_innocent;
        h.seen_guilty = s.guilty;
        h.seen_innocent = s.innocent;
        busy |= s.jobs_in_flight != 0;
      }
      more = entries_.next(&cursor);
      // Nobody but this table holds the context (the file closed it, no request uses it): its hardware contexts go.
      if (e.context && e.context.use_count() == 1 && !busy && e.pending_guilty == 0 && e.pending_innocent == 0) {
        destroy_entry_locked(e);
        (void)released.push_back(static_cast<SharedPointer<IntelMemI915Context>&&>(e.context));
        ++counters_.collected_contexts;
        (void)entries_.remove(key);
      } else if (!e.context && !busy && !requested_locked(key)) {
        // Made by a create_request whose execbuffer failed before any request was queued: nothing ran on it, so it holds no state the
        // context would miss, and the next request makes it again.
        destroy_entry_locked(e);
        (void)entries_.remove(key);
      }
    }
    free_doomed_locked();
  }
  // Outside the lock (see the top of the header).
  retired.clear();
  released.clear();
}

bool XeHpgI915Device::requested_locked(uint64_t key) {
  ObjectCursor cursor;
  for (bool more = requests_.first(&cursor); more; more = requests_.next(&cursor))
    if (requests_.element(cursor)->value->entry == key) return true;
  return false;
}

void XeHpgI915Device::sync_file(const void* file, intel_mem::IntelMemI915File& contexts, bool closing) {
  struct Note {
    SharedPointer<IntelMemI915Context> context;
    uint32_t guilty = 0, innocent = 0;
  };
  List<Note> notes(allocator_);
  {
    kernel::ScopedMutex guard(mutex_);
    (void)notes.reserve(entries_.count());
    ObjectCursor cursor;
    for (bool more = entries_.first(&cursor); more; more = entries_.next(&cursor)) {
      Entry& e = *entries_.element(cursor)->value;
      if (e.file != file || !e.context) continue;
      if (!notes.push_back(Note{e.context, e.pending_guilty, e.pending_innocent})) [[unlikely]] break;   // reported at the next call
      e.pending_guilty = e.pending_innocent = 0;
    }
  }
  for (Note& n : notes) {
    for (uint32_t i = 0; i < n.guilty; ++i) contexts.note_guilty(*n.context);
    for (uint32_t i = 0; i < n.innocent; ++i) contexts.note_victim(*n.context);
    intel_mem::I915ContextSnapshot snap;
    contexts.snapshot(*n.context, &snap);
    // IoctlSemantics 1.12 PERSISTENCE: closing a non-persistent context (or its file) cancels its outstanding work.
    if ((snap.closed || closing) && !snap.params.persistent) {
      kernel::ScopedMutex guard(mutex_);
      SharedPointer<Entry>* e = entries_.find(context_key(*n.context));
      if (e && !(*e)->cancelled) {
        destroy_entry_locked(**e);
        (*e)->cancelled = true;
        ++counters_.cancelled_contexts;
      }
    }
  }
  if (closing) {
    // The file goes: its address is no longer an identity (a new file may get it); what is left is reported to nobody.
    kernel::ScopedMutex guard(mutex_);
    ObjectCursor cursor;
    for (bool more = entries_.first(&cursor); more; more = entries_.next(&cursor)) {
      Entry& e = *entries_.element(cursor)->value;
      if (e.file != file) continue;
      e.file = nullptr;
      e.pending_guilty = e.pending_innocent = 0;
    }
  }
  notes.clear();   // without the lock: these may be the last references
}

bool XeHpgI915Device::hardware_context(const IntelMemI915Context& context, uint32_t engine, uint32_t* id) {
  kernel::ScopedMutex guard(mutex_);
  const SharedPointer<Entry>* e = entries_.find(context_key(context));
  if (!e) return false;
  for (const Hw& h : (*e)->hw)
    if (h.engine == engine) {
      *id = h.context;
      return true;
    }
  return false;
}

uint32_t XeHpgI915Device::hardware_context_count() {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  ObjectCursor cursor;
  for (bool more = entries_.first(&cursor); more; more = entries_.next(&cursor))
    n += static_cast<uint32_t>(entries_.element(cursor)->value->hw.count());
  return n;
}

uint32_t XeHpgI915Device::pending_requests() {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(in_flight_.count());
}

uint32_t XeHpgI915Device::doomed_objects() {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(doomed_.count());
}

XeHpgI915Counters XeHpgI915Device::counters() {
  kernel::ScopedMutex guard(mutex_);
  return counters_;
}

// ---------------------------------------------------------------- file

XeHpgI915File::XeHpgI915File(XeHpgI915Device& device)
    : device_(device),
      contexts_(device.facts(), device.state(), device, device.allocator(), device.ggtt_total()),
      objects_(device.gem(), device.allocator()), syncobjs_(device.sync(), device.allocator()),
      execbuffer_(device.facts(), device.state(), contexts_, device.gem(), objects_, device.sync(), syncobjs_, device.bindings(),
                  device.allocator()) {}

XeHpgI915File::~XeHpgI915File() { device_.sync_file(this, contexts_, true); }

int32_t XeHpgI915File::open() { return contexts_.open(); }

int32_t XeHpgI915File::execbuffer(intel_mem::uapi_i915::I915GemExecbuffer2* args, const intel_mem::IntelMemCaller& caller,
                                  intel_mem::IIntelMemUserMemory& user, bool nonblocking) {
  device_.sync_file(this, contexts_, false);
  return execbuffer_.execute(args, caller, user, *this, nonblocking);
}

int32_t XeHpgI915File::context_destroy(const intel_mem::uapi_i915::I915GemContextDestroy& arg) {
  const int32_t r = contexts_.context_destroy(arg);
  device_.sync_file(this, contexts_, false);
  return r;
}

int32_t XeHpgI915File::reset_stats(intel_mem::uapi_i915::I915ResetStats* arg, const intel_mem::IntelMemCaller& caller) {
  device_.sync_file(this, contexts_, false);
  return contexts_.reset_stats(arg, caller);
}

}  // namespace hardware::intel_xehpg
