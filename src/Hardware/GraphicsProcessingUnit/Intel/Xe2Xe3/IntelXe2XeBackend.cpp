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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2XeBackend.hpp"

namespace hardware::intel_xe2 {

namespace err = intel_mem::err;
namespace ux = intel_mem::uapi_xe;
using intel_mem::IntelMemDmaFence;
using intel_mem::XeBindStep;
using intel_mem::XeStepOp;
using intel_mem::XeVmaKind;
using FenceRef = SharedPointer<IntelMemDmaFence>;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
constexpr uint64_t kUserFenceLane = 0;   // user_fence_after(): each item on its own

int32_t errno_of(Xe2SubmitStatus s) {
  switch (s) {
    case Xe2SubmitStatus::Ok: return 0;
    case Xe2SubmitStatus::BadArgument: return -err::kInval;
    case Xe2SubmitStatus::NoQueue: return -err::kNoEnt;
    case Xe2SubmitStatus::OutOfMemory: return -err::kNoMem;
    case Xe2SubmitStatus::NoSpace: return -err::kAgain;
    case Xe2SubmitStatus::Banned:
    case Xe2SubmitStatus::Killed:
    case Xe2SubmitStatus::Wedged: return -err::kCanceled;
    case Xe2SubmitStatus::NotReady:
    case Xe2SubmitStatus::Transport: return -err::kIo;
  }
  return -err::kIo;
}

int32_t errno_of(PtStatus s) {
  switch (s) {
    case PtStatus::Ok: return 0;
    case PtStatus::OutOfMemory: return -err::kNoMem;
    case PtStatus::NotReady: return -err::kIo;
    default: return -err::kInval;
  }
}

// The hardware class of a user-interface class (3.1); false for the bind pseudo-class and unknown numbers.
bool hardware_class(uint16_t user_class, EngineClass* out) {
  constexpr EngineClass kAll[] = {EngineClass::Render, EngineClass::Video, EngineClass::VideoEnhance, EngineClass::Copy,
                                  EngineClass::Compute};
  for (const EngineClass c : kAll) {
    uint8_t u = 0;
    if (uapi_class(c, &u) && u == user_class) {
      *out = c;
      return true;
    }
  }
  return false;
}

bool all_signaled(const List<FenceRef>& fences) {
  for (const FenceRef& f : fences) {
    if (f && !f->signaled()) return false;
  }
  return true;
}

}  // namespace

// --- Internal records

struct IntelXe2XeBackend::Object {
  explicit Object(allocators::IAllocator& a) : system(a), local(a), ccs(a) {}
  ~Object() { free_backing(); }
  Object(const Object&) = delete;
  Object& operator=(const Object&) = delete;

  struct Block {
    uint64_t address = 0, bytes = 0;
  };
  enum class Where : uint8_t { None, System, Local };

  uint64_t token = 0;
  uint64_t size = 0;
  uint32_t placement = 0, flags = 0;
  uint16_t cpu_caching = 0;
  IntelXe2Vram* vram = nullptr;    // the allocator of `local`
  Where where = Where::None;
  List<driver::DmaBuffer> system;
  List<Block> local;
  List<driver::DmaBuffer> ccs;     // flat CCS saved when the object left local memory: one buffer per copy chunk (9.8)
  bool purgeable = false, purged = false;
  bool evicted = false;            // moved to system memory for a suspend (15.3 step 4): goes back at resume
  uint32_t mappings = 0;           // mapping records (in every VM) that use it
  FenceRef ready;                  // the clear of its local memory (null: nothing to wait for)

  void free_backing() {
    for (const Block& b : local) (void)vram->free(b.address, b.bytes);
    local.clear();
    system.clear();
    ccs.clear();
    where = Where::None;
    ready = FenceRef();
  }
  bool backed() const { return where != Where::None; }
};

struct IntelXe2XeBackend::Pin {
  explicit Pin(allocators::IAllocator& a) : pages(a) {}
  ~Pin() {
    if (processes && process != 0) {
      if (pinned) processes->unpin_pages(process, pages.view());
      processes->release(process);
    }
  }
  Pin(const Pin&) = delete;
  Pin& operator=(const Pin&) = delete;
  IXe2UserProcesses* processes = nullptr;
  uint64_t process = 0;
  uint64_t address = 0;            // user address of pages[0]
  List<uint64_t> pages;
  uint64_t generation = 0;
  bool writable = true;
  bool pinned = false;
};

struct IntelXe2XeBackend::Mapping {
  uint64_t start = 0, end = 0;
  XeVmaKind kind = XeVmaKind::Object;
  SharedPointer<Object> object;
  SharedPointer<Pin> pin;
  uint64_t offset = 0;             // object offset (or user address) of `start`
  uint16_t pat_index = 0;
  uint32_t flags = 0;
  bool zapped = false;             // invalidate_range() took its entries out: rebound at the next exec
};

struct IntelXe2XeBackend::Vm {
  explicit Vm(allocators::IAllocator& a) : pt(a), mappings(a), unfinished(a), stale(a) {}
  uint64_t token = 0;
  uint32_t flags = 0;
  uint32_t asid = 0;
  IntelXe2PageTable pt;
  List<Mapping> mappings;          // sorted by start, never overlapping
  bool banned = false, tlb_dirty = false, destroyed = false;
  uint32_t users = 0;              // queues, lane work and jobs on the hardware that use it
  uint64_t exec_seq = 0;           // exec jobs submitted
  List<uint64_t> unfinished;       // exec jobs not finished
  List<Mapping> stale;             // records removed while a TLB invalidation failed: kept until the VM goes
  SharedPointer<intel_mem::IntelMemXeFaultLog> faults;
  bool long_running() const { return (flags & ux::kDrmXeVmCreateFlagLrMode) != 0; }
};

struct IntelXe2XeBackend::Queue {
  uint64_t token = 0;
  uint64_t hw = 0;                 // the submission backend's token (0: a bind queue)
  bool bind = false;
  bool killed = false;
  uint16_t user_class = 0;
  uint16_t width = 1;
  SharedPointer<Vm> vm;
};

struct IntelXe2XeBackend::Work {
  enum class Kind : uint8_t { Bind, Exec, UserFence };
  explicit Work(allocators::IAllocator& a) : waits(a), steps(a), objects(a), pins(a), batches(a) {}
  Kind kind = Kind::Bind;
  List<FenceRef> waits;
  FenceRef fence;                  // the job's own (null for UserFence)
  SharedPointer<Vm> vm;
  SharedPointer<Queue> queue;
  List<XeBindStep> steps;
  List<SharedPointer<Object>> objects;   // per step (null where none)
  List<SharedPointer<Pin>> pins;         // per step (userptr maps)
  List<uint64_t> batches;
  intel_mem::XeUserFence user_fence;
  uint64_t process = 0;            // held: where the user fence goes
  bool barrier = false;            // a bind that unmaps: waits for the exec jobs up to exec_seq
  uint64_t exec_seq = 0;
};

struct IntelXe2XeBackend::Lane {
  explicit Lane(allocators::IAllocator& a) : work(a) {}
  List<SharedPointer<Work>> work;
};

struct IntelXe2XeBackend::Retired {
  FenceRef fence;
  SharedPointer<Vm> vm;
  SharedPointer<Object> object;
  uint32_t slot = kNoSlot;
  uint64_t exec_seq = 0;
};

struct IntelXe2XeBackend::Inflight {
  struct Entry {
    uint64_t number = 0;
    Retired job;
    bool user_fence = false;
  };
  explicit Inflight(allocators::IAllocator& a) : entries(a) {}
  List<Entry> entries;             // in submission order
};

// --- TLB

bool Xe2GucVmTlb::invalidate_vm(uint32_t asid, uint64_t start, uint64_t end) {
  bool ok = true;
  constexpr Gt kGts[2] = {Gt::Primary, Gt::Media};
  for (const Gt gt : kGts) {
    if (!tlb_.running(gt)) continue;   // stopped: the GT's restart empties its TLBs
    const TlbTicket t = tlb_.invalidate_range(gt, asid, start, end);
    if (t.status == TlbStatus::NotRunning) continue;
    if (t.status != TlbStatus::Ok) [[unlikely]] {
      ok = false;
      continue;
    }
    ok = (tlb_.wait(gt, t.ticket) == TlbStatus::Ok) && ok;
  }
  return ok;
}

// --- Life

IntelXe2XeBackend::IntelXe2XeBackend(const Xe2XeBackendParts& parts, const Xe2XeBackendConfig& config)
    : parts_(parts), config_(config), allocator_(*parts.allocator), objects_(allocator_), vms_(allocator_), queues_(allocator_),
      lanes_(allocator_), asids_(allocator_), dying_vms_(allocator_), inflight_(allocator_), retired_(allocator_) {
  parts_.submission->set_listener(this);
}

IntelXe2XeBackend::~IntelXe2XeBackend() {
  stop_worker();
  parts_.submission->set_listener(nullptr);
  kernel::ScopedMutex guard(mutex_);
  // Whatever still waits fails; the hardware's jobs were the submission backend's to end.
  ObjectCursor cursor;
  for (bool more = lanes_.first(&cursor); more; more = lanes_.next(&cursor)) {
    for (SharedPointer<Work>& w : lanes_.element(cursor)->value->work) finish_work_locked(*w, true);
  }
  lanes_.clear();
  // Exec queues still alive lose their hardware contexts too (a preempting disable and deregistration in the submission backend),
  // so no context outlives the page tables this destructor frees. The owner destroys the backend with the GuCs stopped or idle.
  for (bool more = queues_.first(&cursor); more; more = queues_.next(&cursor)) {
    Queue& q = *queues_.element(cursor)->value;
    if (q.hw != 0 && !q.killed) parts_.submission->kill_queue(q.hw);
    q.killed = true;
  }
  queues_.clear();
  vms_.clear();
  dying_vms_.clear();
  objects_.clear();
  kernel::ScopedMutex hold(inflight_mutex_);
  inflight_.clear();
  retired_.clear();
}

bool IntelXe2XeBackend::start_worker() {
  if (worker_) return true;
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  worker_ = kernel::spawn(&worker_main, this, "intel-xe2-xe");
  return worker_ != nullptr;
}

void IntelXe2XeBackend::stop_worker() {
  if (!worker_) return;
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  wake_.set();
  (void)kernel::join(worker_, 0);
  worker_ = nullptr;
}

void IntelXe2XeBackend::worker_main(void* context) {
  IntelXe2XeBackend& self = *static_cast<IntelXe2XeBackend*>(context);
  while (!__atomic_load_n(&self.stopping_, __ATOMIC_ACQUIRE)) {
    (void)self.wake_.wait(kXeWorkerPeriodUs);   // foreign fences do not wake it: it looks again every period
    self.wake_.reset();
    self.poll();
  }
}

void IntelXe2XeBackend::poll() {
  parts_.submission->poll();
  kernel::ScopedMutex guard(mutex_);
  retire_finished();
  run_lanes_locked();
  release_dead_vms_locked();
}

void IntelXe2XeBackend::count(uint64_t Xe2XeBackendCounters::*field, uint64_t n) {
  (void)__atomic_fetch_add(&(counters_.*field), n, __ATOMIC_RELAXED);
}

Xe2XeBackendCounters IntelXe2XeBackend::counters() {
  Xe2XeBackendCounters c;
  uint64_t* out = &c.objects;
  const uint64_t* in = &counters_.objects;
  constexpr uint32_t kFields = sizeof(Xe2XeBackendCounters) / sizeof(uint64_t);
  for (uint32_t i = 0; i < kFields; ++i) out[i] = __atomic_load_n(&in[i], __ATOMIC_RELAXED);
  return c;
}

// --- Objects

int32_t IntelXe2XeBackend::create_object(const intel_mem::XeObjectDesc& desc, uint64_t* token) {
  if (!token || desc.size == 0 || (desc.size % kPage) != 0) [[unlikely]] return -err::kInval;
  // No protected-content session exists in this unit (PXP is out of its scope): Linux answers ENODEV when PXP is not enabled.
  if (desc.pxp) [[unlikely]] return -err::kNoDev;
  const uint32_t known = (1u << config_.system_region) | (parts_.vram ? (1u << config_.local_region) : 0u);
  if (desc.placement == 0 || (desc.placement & ~known) != 0) [[unlikely]] return -err::kInval;
  SharedPointer<Object> object = SharedPointer<Object>::make(allocator_, allocator_);
  if (!object) [[unlikely]] return -err::kNoMem;
  object->size = desc.size;
  object->placement = desc.placement;
  object->flags = desc.flags;
  object->cpu_caching = desc.cpu_caching;
  kernel::ScopedMutex guard(mutex_);
  if (!(desc.flags & ux::kDrmXeGemCreateFlagDeferBacking)) {
    const int32_t r = back_object_locked(object, ~0u);
    if (r != 0) [[unlikely]] return r;
  }
  object->token = next_token_locked();
  if (!objects_.put(object->token, object)) [[unlikely]] return -err::kNoMem;
  *token = object->token;
  count(&Xe2XeBackendCounters::objects);
  return 0;
}

// Memory for an object: in `region` when it is a region instance, otherwise in the placement's order (local memory first).
int32_t IntelXe2XeBackend::back_object_locked(const SharedPointer<Object>& held, uint32_t region) {
  Object& object = *held;
  if (object.backed()) return 0;
  const bool local_ok = parts_.vram && (object.placement & (1u << config_.local_region)) && (region == ~0u || region == config_.local_region);
  const bool system_ok = (object.placement & (1u << config_.system_region)) && (region == ~0u || region == config_.system_region);
  if (!local_ok && !system_ok) [[unlikely]] return -err::kInval;
  int32_t r = -err::kNoSpc;
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    if (local_ok) {
      r = allocate_local_locked(held);
      if (r == 0 || r == -err::kNoMem || r == -err::kIo || r == -err::kTooBig) return r;
    }
    if (system_ok) {
      r = allocate_system_locked(object);
      if (r == 0 || r == -err::kTooBig) return r;
    }
    // Every allowed region was full: give back purgeable memory nobody maps and try once more; then move idle objects out of
    // local memory into system memory (9.8) to make room there.
    bool purged = false;
    if (local_ok) purged = purge_locked(true) || purged;
    if (system_ok) purged = purge_locked(false) || purged;
    if (!purged && local_ok && r == -err::kNoSpc) purged = evict_for_locked(object);
    if (!purged) break;
  }
  return r;
}

int32_t IntelXe2XeBackend::allocate_system_locked(Object& object) {
  const uint64_t chunks = (object.size + kXeSystemChunkBytes - 1) / kXeSystemChunkBytes;
  if (!object.system.reserve(chunks)) [[unlikely]] return -err::kNoMem;
  uint64_t left = object.size;
  while (left != 0) {
    const uint64_t bytes = left < kXeSystemChunkBytes ? left : kXeSystemChunkBytes;
    // A whole 2 MiB chunk is 2 MiB aligned (a 2 MiB page maps it); a smaller one 64 KiB aligned when it is that large (64 KiB groups).
    const uint64_t alignment = bytes == kXeSystemChunkBytes ? kXeSystemChunkBytes : bytes >= kPage64K ? kPage64K : kPage;
    driver::DmaBuffer chunk;
    if (!chunk.allocate(allocator_, bytes, alignment)) [[unlikely]] {
      object.system.clear();
      return -err::kNoSpc;
    }
    chunk.clean();   // zeroed by allocate(): the device sees the zeros
    (void)object.system.push_back(util::move(chunk));
    left -= bytes;
  }
  object.where = Object::Where::System;
  object.purged = false;
  return 0;
}

// Power-of-two blocks of local memory, largest first (no rounding waste, each block aligned to its size), for `object.size`; not
// cleared. -ENOSPC when the region is full, -ENOMEM for bookkeeping, -E2BIG for an object larger than the region, -EIO when nothing
// could clear or fill new local memory.
int32_t IntelXe2XeBackend::allocate_local_blocks_locked(Object& object) {
  const bool visible_needed = (object.flags & ux::kDrmXeGemCreateFlagNeedsVisibleVram) != 0;
  IntelXe2Vram* vram = parts_.vram;
  if (!vram) [[unlikely]] return -err::kInval;
  if (visible_needed && !config_.vram_all_visible) {
    // A small BAR: only the visible allocator's memory is reachable by the CPU.
    vram = parts_.visible_vram;
    if (!vram) [[unlikely]] return -err::kNoSpc;
  }
  const VramStats stats = vram->stats();
  if (object.size > stats.total) [[unlikely]] return -err::kTooBig;
  if (!parts_.migrate || parts_.migrate->batch_slots() == 0) [[unlikely]] return -err::kIo;   // new local memory cannot be cleared
  uint64_t left = object.size;
  uint32_t blocks = 0;
  for (uint64_t l = left; l != 0; l &= l - 1) ++blocks;
  if (!object.local.reserve(blocks + object.size / (kVramPageBytes << kVramMaxOrder))) [[unlikely]] return -err::kNoMem;
  object.vram = vram;
  while (left != 0) {
    const uint64_t bit = uint64_t{1} << (63 - __builtin_clzll(left));
    const uint64_t limit = kVramPageBytes << kVramMaxOrder;
    const uint64_t bytes = bit > limit ? limit : bit;
    uint64_t address = 0;
    const VramStatus st = vram->allocate(bytes, 0, &address);
    if (st != VramStatus::Ok) [[unlikely]] {
      for (const Object::Block& b : object.local) (void)vram->free(b.address, b.bytes);
      object.local.clear();
      return st == VramStatus::OutOfMemory ? -err::kNoMem : -err::kNoSpc;
    }
    if (!object.local.push_back(Object::Block{address, bytes})) [[unlikely]] {   // (reserved: cannot fail)
      (void)vram->free(address, bytes);
      for (const Object::Block& b : object.local) (void)vram->free(b.address, b.bytes);
      object.local.clear();
      return -err::kNoMem;
    }
    left -= bytes;
  }
  object.where = Object::Where::Local;
  return 0;
}

int32_t IntelXe2XeBackend::allocate_local_locked(const SharedPointer<Object>& held) {
  Object& object = *held;
  const int32_t blocks = allocate_local_blocks_locked(object);
  if (blocks != 0) [[unlikely]] return blocks;
  const int32_t r = clear_local_locked(held);
  if (r != 0) [[unlikely]] {
    object.free_backing();
    return r;
  }
  object.purged = false;
  return 0;
}

// Purgeable objects that no VM maps lose their memory in `local` or system memory. True when something was given back.
bool IntelXe2XeBackend::purge_locked(bool local) {
  bool any = false;
  ObjectCursor cursor;
  for (bool more = objects_.first(&cursor); more; more = objects_.next(&cursor)) {
    Object& o = *objects_.element(cursor)->value;
    const bool here = local ? o.where == Object::Where::Local : o.where == Object::Where::System;
    if (!o.purgeable || !here || o.mappings != 0) continue;
    if (o.ready && !o.ready->signaled()) continue;   // its clear still runs
    o.free_backing();
    o.purged = true;
    any = true;
    count(&Xe2XeBackendCounters::purged);
  }
  return any;
}

bool IntelXe2XeBackend::take_slot_locked(uint32_t* slot) {
  const uint32_t slots = parts_.migrate->batch_slots();
  const uint32_t free = ~slots_used_ & ((slots >= 32 ? 0u : (1u << slots)) - 1u);
  if (free == 0) return false;
  *slot = static_cast<uint32_t>(__builtin_ctz(free));
  slots_used_ |= 1u << *slot;
  return true;
}

// One kernel job on the primary GT's migration queue (9.8): a free batch slot, `build(update, copy)` writing its two batches, the
// submission (waiting for ring room up to kXeMoverWaitUs), and the job followed until it ends, holding `keep` (whose memory the job
// uses) and its slot. Its fence in `*out`.
template <typename Build>
int32_t IntelXe2XeBackend::submit_mover_locked(const SharedPointer<Object>& keep, Build&& build, FenceRef* out) {
  IntelXe2Migrate& migrate = *parts_.migrate;
  IntelXe2Submission& sub = *parts_.submission;
  const uint64_t migration = sub.migration_token(Gt::Primary);
  if (migration == 0) [[unlikely]] return -err::kIo;
  uint32_t slot = kNoSlot;
  const uint64_t started = parts_.time->now_us();
  while (!take_slot_locked(&slot)) {
    // Every slot's job is still running: let completions come in (they go through the listener to retired_).
    sub.poll();
    retire_finished();
    if (parts_.time->now_us() - started > kXeMoverWaitUs) [[unlikely]] return -err::kIo;
    if (slots_used_ != 0) parts_.time->delay_us(kWaitStepUs);
  }
  ArrayView<uint32_t> words;
  if (!migrate.batch_slot(slot).try_cast<uint32_t>(&words)) [[unlikely]] {
    slots_used_ &= ~(1u << slot);
    return -err::kIo;
  }
  Xe2CommandWriter update(words.first(kMigrateUpdateBytes / 4));
  Xe2CommandWriter copy(words.subview(kMigrateUpdateBytes / 4, (kMigrateBatchSlotBytes - kMigrateUpdateBytes) / 4));
  if (build(update, copy) != MigrateStatus::Ok) [[unlikely]] {
    slots_used_ &= ~(1u << slot);
    return -err::kIo;
  }
  migrate.batch_written(slot);
  Xe2MigrationJob job;
  job.update_batch = migrate.batch_slot_address(slot);
  job.update_batch_ppgtt = true;
  job.copy_batch = migrate.batch_slot_address(slot) + kMigrateUpdateBytes;
  FenceRef fence = SharedPointer<IntelMemDmaFence>::make(allocator_, allocator_, true);
  if (!fence) [[unlikely]] {
    slots_used_ &= ~(1u << slot);
    return -err::kNoMem;
  }
  uint64_t number = 0;
  Xe2SubmitStatus st = sub.submit_migration(Gt::Primary, job, &number);
  const uint64_t tried = parts_.time->now_us();
  while (st == Xe2SubmitStatus::NoSpace && parts_.time->now_us() - tried <= kXeMoverWaitUs) {
    sub.poll();
    retire_finished();
    parts_.time->delay_us(kWaitStepUs);
    st = sub.submit_migration(Gt::Primary, job, &number);
  }
  if (st != Xe2SubmitStatus::Ok) [[unlikely]] {
    slots_used_ &= ~(1u << slot);
    return st == Xe2SubmitStatus::NoSpace ? -err::kIo : errno_of(st);
  }
  track_inflight(migration, number, fence, SharedPointer<Vm>(), keep, slot, 0, false);
  *out = fence;
  return 0;
}

// 9.8: the new local memory is set to zero (and its CCS cleared with flat CCS) by kernel clear jobs on the primary GT's migration queue,
// chunk by chunk; the last job's fence becomes the object's `ready`.
int32_t IntelXe2XeBackend::clear_local_locked(const SharedPointer<Object>& held) {
  Object& object = *held;
  IntelXe2Migrate& migrate = *parts_.migrate;
  FenceRef last;
  for (const Object::Block& block : object.local) {
    uint64_t done = 0;
    while (done < block.bytes) {
      const uint64_t bytes = migrate_chunk_bytes(block.bytes - done, config_.flat_ccs);
      const uint64_t at = block.address + done;
      FenceRef fence;
      const int32_t r = submit_mover_locked(held, [&](Xe2CommandWriter& update, Xe2CommandWriter& copy) {
        return migrate.build_clear(update, copy, Xe2MigrateMemory::in_local(at), bytes, config_.flat_ccs);
      }, &fence);
      if (r != 0) [[unlikely]] return r;
      count(&Xe2XeBackendCounters::clears);
      last = fence;
      done += bytes;
    }
  }
  object.ready = last;
  return 0;
}

// --- Moving memory between regions (9.8)

namespace {

constexpr uint64_t ccs_bytes_of(uint64_t bytes) { return (bytes + kMigrateCcsRatio - 1) / kMigrateCcsRatio; }
constexpr uint64_t page_count(uint64_t bytes) { return (bytes + kPage - 1) / kPage; }

// The pieces an object of `size` bytes is copied in: its local blocks (powers of two, largest first, at most 1 GiB: the layout
// allocate_local_blocks_locked gives every object of that size), each cut into chunks of migrate_chunk_bytes. The same plan in both
// directions, so the CCS saved for chunk k on the way out is the CCS of chunk k on the way back. `fn(index, offset, bytes)`; false
// from it stops the walk.
template <typename Fn>
bool for_each_chunk(uint64_t size, bool with_ccs, Fn&& fn) {
  uint64_t offset = 0, left = size;
  uint32_t index = 0;
  const uint64_t limit = kVramPageBytes << kVramMaxOrder;
  while (left != 0) {
    const uint64_t bit = uint64_t{1} << (63 - __builtin_clzll(left));
    const uint64_t block = bit > limit ? limit : bit;
    uint64_t done = 0;
    while (done < block) {
      const uint64_t bytes = migrate_chunk_bytes(block - done, with_ccs);
      if (!fn(index++, offset + done, bytes)) return false;
      done += bytes;
    }
    offset += block;
    left -= block;
  }
  return true;
}

}  // namespace

// 0 when the object may move now; -EAGAIN while an exec job of a VM that maps it is unfinished or its clear runs; -EBUSY when a VM
// keeps a stale record of it (its old memory may still be in a TLB until that VM goes).
int32_t IntelXe2XeBackend::object_busy_locked(const Object& object) const {
  if (object.ready && !object.ready->signaled()) return -err::kAgain;
  int32_t r = 0;
  const auto look = [&](const Vm& vm) {
    bool maps = false;
    for (const Mapping& m : vm.mappings) maps = maps || m.object.get() == &object;
    for (const Mapping& m : vm.stale) {
      if (m.object.get() == &object) r = -err::kBusy;
    }
    if (maps && vm.unfinished.count() != 0 && r == 0) r = -err::kAgain;
  };
  ObjectCursor cursor;
  for (bool more = vms_.first(&cursor); more; more = vms_.next(&cursor)) look(*vms_.element(cursor)->value);
  for (const SharedPointer<Vm>& vm : dying_vms_) look(*vm);
  return r;
}

// Waits for every fence (the jobs of one queue end in order): 0, or -EIO when one failed or they took longer than kXeMoverWaitUs.
int32_t IntelXe2XeBackend::wait_mover_locked(const List<FenceRef>& fences) {
  if (fences.count() == 0) return 0;
  const FenceRef& last = fences[fences.count() - 1];
  const uint64_t started = parts_.time->now_us();
  while (!last->signaled()) {
    parts_.submission->poll();
    retire_finished();
    if (last->signaled()) break;
    if (parts_.time->now_us() - started > kXeMoverWaitUs) [[unlikely]] return -err::kIo;
    parts_.time->delay_us(kWaitStepUs);
  }
  for (const FenceRef& f : fences) {
    if (!f->signaled() || f->failed()) [[unlikely]] return -err::kIo;
  }
  return 0;
}

int32_t IntelXe2XeBackend::move_object_locked(const SharedPointer<Object>& held, bool to_local, bool wait) {
  Object& o = *held;
  if (!o.backed()) [[unlikely]] return -err::kInval;
  if ((o.where == Object::Where::Local) == to_local) return 0;
  if (to_local && !parts_.vram) [[unlikely]] return -err::kInval;
  if (!parts_.migrate || parts_.migrate->batch_slots() == 0) [[unlikely]] return -err::kIo;
  // Idle first: nothing on the GPU may use the memory while it is copied.
  int32_t busy = object_busy_locked(o);
  const uint64_t started = parts_.time->now_us();
  while (busy == -err::kAgain && wait) {
    if (parts_.time->now_us() - started > kXeMoverWaitUs) [[unlikely]] break;
    parts_.submission->poll();
    retire_finished();
    busy = object_busy_locked(o);
    if (busy == -err::kAgain) parts_.time->delay_us(kWaitStepUs);
  }
  if (busy != 0) [[unlikely]] {
    count(&Xe2XeBackendCounters::move_failures);
    return -err::kBusy;
  }
  // The new memory, in a record of its own until the copy is done.
  SharedPointer<Object> fresh = SharedPointer<Object>::make(allocator_, allocator_);
  if (!fresh) [[unlikely]] return -err::kNoMem;
  fresh->size = o.size;
  fresh->placement = o.placement;
  fresh->flags = o.flags;
  fresh->cpu_caching = o.cpu_caching;
  int32_t r = to_local ? allocate_local_blocks_locked(*fresh) : allocate_system_locked(*fresh);
  if (r != 0) [[unlikely]] {
    count(&Xe2XeBackendCounters::move_failures);
    return r;
  }
  const bool with_ccs = config_.flat_ccs;
  const bool save_ccs = with_ccs && !to_local;
  const bool restore_ccs = with_ccs && to_local && o.ccs.count() != 0;
  const bool clear_ccs = with_ccs && to_local && o.ccs.count() == 0;
  // The CCS buffers of the way out: one per chunk.
  if (save_ccs) {
    uint32_t chunks = 0;
    (void)for_each_chunk(o.size, true, [&](uint32_t, uint64_t, uint64_t) { ++chunks; return true; });
    if (!fresh->ccs.reserve(chunks)) [[unlikely]] return -err::kNoMem;
    const bool made = for_each_chunk(o.size, true, [&](uint32_t, uint64_t, uint64_t bytes) {
      driver::DmaBuffer buffer;
      if (!buffer.allocate(allocator_, page_count(ccs_bytes_of(bytes)) * kPage, kPage)) [[unlikely]] return false;
      buffer.clean();
      return fresh->ccs.push_back(util::move(buffer));
    });
    if (!made) [[unlikely]] {
      count(&Xe2XeBackendCounters::move_failures);
      return -err::kNoMem;
    }
  }
  // Where a chunk lies on either side.
  const auto local_at = [](const Object& obj, uint64_t offset) {
    uint64_t base = 0;
    for (const Object::Block& b : obj.local) {
      if (offset < base + b.bytes) return b.address + (offset - base);
      base += b.bytes;
    }
    return ~uint64_t{0};
  };
  const auto system_pages = [](const Object& obj, uint64_t offset, uint64_t bytes, List<uint64_t>& out) {
    out.clear();
    if (!out.reserve(page_count(bytes))) [[unlikely]] return false;
    uint64_t base = 0;
    for (const driver::DmaBuffer& c : obj.system) {
      for (uint64_t at = 0; at < c.size(); at += kPage) {
        const uint64_t object_offset = base + at;
        if (object_offset >= offset && object_offset < offset + bytes) (void)out.push_back(c.bus() + at);
      }
      base += c.size();
    }
    return out.count() == page_count(bytes);
  };
  const Object& source = o;
  const Object& destination = *fresh;
  IntelXe2Migrate& migrate = *parts_.migrate;
  List<FenceRef> fences(allocator_);
  List<uint64_t> source_pages(allocator_), destination_pages(allocator_), ccs_pages(allocator_);
  r = 0;
  (void)for_each_chunk(o.size, with_ccs, [&](uint32_t index, uint64_t offset, uint64_t bytes) {
    Xe2MigrateMemory from, to;
    if (source.where == Object::Where::Local) {
      from = Xe2MigrateMemory::in_local(local_at(source, offset));
    } else if (system_pages(source, offset, bytes, source_pages)) {
      from = Xe2MigrateMemory::in_system(source_pages.view());
    } else {
      r = -err::kNoMem;
      return false;
    }
    if (destination.where == Object::Where::Local) {
      to = Xe2MigrateMemory::in_local(local_at(destination, offset));
    } else if (system_pages(destination, offset, bytes, destination_pages)) {
      to = Xe2MigrateMemory::in_system(destination_pages.view());
    } else {
      r = -err::kNoMem;
      return false;
    }
    MigrateCcs ccs = MigrateCcs::None;
    ccs_pages.clear();
    const List<driver::DmaBuffer>* ccs_list = save_ccs ? &destination.ccs : restore_ccs ? &source.ccs : nullptr;
    if (ccs_list) {
      const driver::DmaBuffer* buffer = ccs_list->get(index);
      if (!buffer || !ccs_pages.reserve(page_count(ccs_bytes_of(bytes)))) [[unlikely]] {
        r = -err::kNoMem;
        return false;
      }
      for (uint64_t at = 0; at < buffer->size(); at += kPage) (void)ccs_pages.push_back(buffer->bus() + at);
      ccs = save_ccs ? MigrateCcs::Save : MigrateCcs::Restore;
    }
    if (!fences.reserve(fences.count() + 2)) [[unlikely]] {
      r = -err::kNoMem;
      return false;
    }
    FenceRef fence;
    if (clear_ccs) {
      // Nothing was saved (the object never lived in local memory): the new CCS starts cleared, then the data is copied in.
      r = submit_mover_locked(fresh, [&](Xe2CommandWriter& update, Xe2CommandWriter& copy) {
        return migrate.build_clear(update, copy, to, bytes, true);
      }, &fence);
      if (r != 0) [[unlikely]] return false;
      (void)fences.push_back(fence);
    }
    r = submit_mover_locked(fresh, [&](Xe2CommandWriter& update, Xe2CommandWriter& copy) {
      return migrate.build_copy(update, copy, from, to, bytes, ccs, ccs_pages.view());
    }, &fence);
    if (r != 0) [[unlikely]] return false;
    (void)fences.push_back(fence);
    count(&Xe2XeBackendCounters::copies);
    return true;
  });
  if (r == 0) r = wait_mover_locked(fences);
  if (r != 0) [[unlikely]] {
    // The new memory goes once its jobs have ended (their records hold it); the object keeps its old memory.
    count(&Xe2XeBackendCounters::move_failures);
    return r;
  }
  // Room for the records that may have to keep the old memory (a TLB invalidation that fails), before anything changes.
  const auto maps = [&](const Vm& vm) {
    for (const Mapping& m : vm.mappings) {
      if (m.object.get() == &o) return true;
    }
    return false;
  };
  List<SharedPointer<Vm>> users(allocator_);
  ObjectCursor cursor;
  for (bool more = vms_.first(&cursor); more; more = vms_.next(&cursor)) {
    const SharedPointer<Vm>& vm = vms_.element(cursor)->value;
    if (maps(*vm) && !users.push_back(vm)) [[unlikely]] return -err::kNoMem;
  }
  for (const SharedPointer<Vm>& vm : dying_vms_) {
    if (maps(*vm) && !users.push_back(vm)) [[unlikely]] return -err::kNoMem;
  }
  for (const SharedPointer<Vm>& vm : users) {
    if (!vm->stale.reserve(vm->stale.count() + 1)) [[unlikely]] return -err::kNoMem;
  }
  // The object takes the new memory; `fresh` keeps the old until it is no longer reachable.
  const Object::Where old_where = o.where;
  IntelXe2Vram* old_vram = o.vram;
  if (!o.system.swap(fresh->system) || !o.local.swap(fresh->local) || !o.ccs.swap(fresh->ccs)) [[unlikely]] return -err::kNoMem;
  o.where = fresh->where;
  o.vram = fresh->vram;
  fresh->where = old_where;
  fresh->vram = old_vram;
  o.ready = FenceRef();
  if (o.where == Object::Where::Local) fresh->ccs.clear();   // the saved CCS is back in the CCS
  // Every mapping points at the new memory; the TLBs forget the old one before it goes.
  for (const SharedPointer<Vm>& held_vm : users) {
    Vm& vm = *held_vm;
    uint64_t low = ~uint64_t{0}, high = 0;
    for (Mapping& m : vm.mappings) {
      if (m.object.get() != &o || m.zapped) continue;
      (void)vm.pt.unmap(m.start, m.end - m.start);   // a whole record: never cuts a page
      if (map_locked(vm, m) != 0) [[unlikely]] m.zapped = true;   // bound again at the next exec
      low = m.start < low ? m.start : low;
      high = m.end > high ? m.end : high;
      count(&Xe2XeBackendCounters::remaps);
    }
    vm.tlb_dirty = true;
    if (high == 0) continue;   // every record was zapped already: nothing in its TLBs
    count(&Xe2XeBackendCounters::tlb_invalidations);
    if (!parts_.tlb->invalidate_vm(vm.asid, low, high)) [[unlikely]] {
      count(&Xe2XeBackendCounters::tlb_failures);
      Mapping keep;
      keep.object = fresh;   // the old memory stays until the VM goes
      ++fresh->mappings;
      (void)vm.stale.push_back(keep);   // (reserved)
    }
  }
  count(&Xe2XeBackendCounters::moves);
  return 0;
}

// Local memory is full: idle objects whose placement allows system memory are moved there (9.8), until `wanted` fits. True when
// something moved.
bool IntelXe2XeBackend::evict_for_locked(const Object& wanted) {
  List<SharedPointer<Object>> victims(allocator_);
  ObjectCursor cursor;
  for (bool more = objects_.first(&cursor); more; more = objects_.next(&cursor)) {
    const SharedPointer<Object>& o = objects_.element(cursor)->value;
    if (o.get() == &wanted || o->where != Object::Where::Local || o->vram != parts_.vram) continue;
    if (!(o->placement & (1u << config_.system_region)) || object_busy_locked(*o) != 0) continue;
    if (!victims.push_back(o)) [[unlikely]] break;
  }
  bool moved = false;
  for (const SharedPointer<Object>& o : victims) {
    if (move_object_locked(o, false, false) != 0) continue;
    count(&Xe2XeBackendCounters::evictions);
    moved = true;
    if (parts_.vram->stats().largest_free >= wanted.size) break;
  }
  return moved;
}

int32_t IntelXe2XeBackend::evict_local_memory() {
  kernel::ScopedMutex guard(mutex_);
  if (!parts_.vram) return 0;
  List<SharedPointer<Object>> all(allocator_);
  ObjectCursor cursor;
  for (bool more = objects_.first(&cursor); more; more = objects_.next(&cursor)) {
    const SharedPointer<Object>& o = objects_.element(cursor)->value;
    if (o->where == Object::Where::Local && !all.push_back(o)) [[unlikely]] return -err::kNoMem;
  }
  int32_t first = 0;
  for (const SharedPointer<Object>& o : all) {
    const int32_t r = move_object_locked(o, false, true);   // whatever its placement: it is a save (15.3 step 4)
    if (r == 0) {
      o->evicted = true;
      count(&Xe2XeBackendCounters::suspend_evictions);
    } else if (first == 0) {
      first = r;
    }
  }
  return first;
}

int32_t IntelXe2XeBackend::restore_local_memory() {
  kernel::ScopedMutex guard(mutex_);
  List<SharedPointer<Object>> all(allocator_);
  ObjectCursor cursor;
  for (bool more = objects_.first(&cursor); more; more = objects_.next(&cursor)) {
    const SharedPointer<Object>& o = objects_.element(cursor)->value;
    if (o->evicted && !all.push_back(o)) [[unlikely]] return -err::kNoMem;
  }
  int32_t first = 0;
  for (const SharedPointer<Object>& o : all) {
    o->evicted = false;   // tried once: an object that cannot go back stays valid in system memory
    if (o->where != Object::Where::System) continue;
    const int32_t r = move_object_locked(o, true, true);
    if (r == 0) count(&Xe2XeBackendCounters::suspend_restores);
    if (r != 0 && first == 0) first = r;
  }
  return first;
}

uint64_t IntelXe2XeBackend::local_memory_in_use() {
  kernel::ScopedMutex guard(mutex_);
  uint64_t bytes = 0;
  ObjectCursor cursor;
  for (bool more = objects_.first(&cursor); more; more = objects_.next(&cursor)) {
    const Object& o = *objects_.element(cursor)->value;
    if (o.where == Object::Where::Local) bytes += o.size;
  }
  return bytes;
}

void IntelXe2XeBackend::destroy_object(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  // Its memory goes with the last mapping record or job that still holds it.
  (void)objects_.remove(token);
}

bool IntelXe2XeBackend::object_purged(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object>* o = objects_.find(token);
  return o && (*o)->purged;
}

void IntelXe2XeBackend::set_purgeable(uint64_t token, bool purgeable) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object>* o = objects_.find(token);
  if (o) (*o)->purgeable = purgeable;
}

// No object is ever protected here (create_object refuses PXP), and a key check of an unprotected object passes, as in Linux.
bool IntelXe2XeBackend::pxp_key_valid(uint64_t) { return true; }

bool IntelXe2XeBackend::object_info(uint64_t token, ObjectInfo* out) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object>* o = objects_.find(token);
  if (!o || !out) return false;
  out->backed = (*o)->backed();
  out->local = (*o)->where == Object::Where::Local;
  out->purged = (*o)->purged;
  out->size = (*o)->size;
  out->mappings = (*o)->mappings;
  out->evicted = (*o)->evicted;
  out->ccs_buffers = static_cast<uint32_t>((*o)->ccs.count());
  return true;
}

bool IntelXe2XeBackend::kernel_chunks(uint64_t token, List<ByteView>& out) {
  out.clear();
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object>* o = objects_.find(token);
  if (!o) [[unlikely]] return false;
  const Object& object = **o;
  if (object.where != Object::Where::System || object.placement != (1u << config_.system_region) || object.purgeable) [[unlikely]]
    return false;
  if (!out.reserve(object.system.count())) [[unlikely]] return false;
  for (const driver::DmaBuffer& c : object.system) (void)out.push_back(c.view());
  return true;
}

// --- Address spaces

int32_t IntelXe2XeBackend::create_vm(uint32_t flags, uint64_t* token) {
  if (!token) [[unlikely]] return -err::kInval;
  constexpr uint32_t kKnown = ux::kDrmXeVmCreateFlagScratchPage | ux::kDrmXeVmCreateFlagLrMode | ux::kDrmXeVmCreateFlagFaultMode |
                              ux::kDrmXeVmCreateFlagNoVmOvercommit;
  if ((flags & ~kKnown) != 0) [[unlikely]] return -err::kInval;
  // Fault mode needs recoverable page faults, which this unit does not service (XeDeviceConfig::page_faults is false).
  if (flags & ux::kDrmXeVmCreateFlagFaultMode) [[unlikely]] return -err::kInval;
  SharedPointer<Vm> vm = SharedPointer<Vm>::make(allocator_, allocator_);
  if (!vm) [[unlikely]] return -err::kNoMem;
  vm->flags = flags;
  Xe2PtOptions o;
  o.va_bits = parts_.identity->properties().va_bits;
  o.scratch = (flags & ux::kDrmXeVmCreateFlagScratchPage) != 0;
  o.table_pat_index = config_.table_pat_index;
  o.null_pat_index = config_.null_pat_index;
  o.coherent_walker = config_.coherent_walker;
  const PtStatus s = vm->pt.initialize(o);
  if (s != PtStatus::Ok) [[unlikely]] return errno_of(s);
  kernel::ScopedMutex guard(mutex_);
  // The next free ASID (1 to 2^20 - 1).
  uint32_t asid = 0;
  for (uint32_t tries = 0; tries < kXeMaxAsid; ++tries) {
    const uint32_t a = next_asid_;
    next_asid_ = next_asid_ >= kXeMaxAsid ? 1 : next_asid_ + 1;
    if (!asids_.contains(a)) {
      asid = a;
      break;
    }
  }
  if (asid == 0) [[unlikely]] return -err::kNoSpc;
  // Room for it in the list of dying VMs, so that destroy_vm() cannot fail.
  if (!dying_vms_.reserve(vms_.count() + dying_vms_.count() + 1)) [[unlikely]] return -err::kNoMem;
  if (!asids_.put(asid, 1)) [[unlikely]] return -err::kNoMem;
  vm->asid = asid;
  vm->token = next_token_locked();
  if (!vms_.put(vm->token, vm)) [[unlikely]] {
    (void)asids_.remove(asid);
    return -err::kNoMem;
  }
  *token = vm->token;
  count(&Xe2XeBackendCounters::vms);
  return 0;
}

void IntelXe2XeBackend::destroy_vm(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Vm>* found = vms_.find(token);
  if (!found) return;
  SharedPointer<Vm> vm = *found;
  (void)vms_.remove(token);
  vm->destroyed = true;
  (void)dying_vms_.push_back(vm);   // (reserved at create_vm)
  release_dead_vms_locked();
}

void IntelXe2XeBackend::attach_fault_log(uint64_t token, const SharedPointer<intel_mem::IntelMemXeFaultLog>& log) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Vm>* vm = vms_.find(token);
  if (vm) (*vm)->faults = log;
}

// A dead VM goes once nothing uses it: its records are dropped (with their memory) after a full invalidation of its ASID, and the ASID
// is free again.
void IntelXe2XeBackend::release_dead_vms_locked() {
  uint64_t i = 0;
  while (i < dying_vms_.count()) {
    Vm& vm = *dying_vms_[i];
    if (vm.users != 0 || vm.unfinished.count() != 0) {
      ++i;
      continue;
    }
    for (const Mapping& m : vm.mappings) {
      if (m.object) --m.object->mappings;
    }
    for (const Mapping& m : vm.stale) {
      if (m.object) --m.object->mappings;
    }
    const uint64_t top = uint64_t{1} << parts_.identity->properties().va_bits;
    if (!parts_.tlb->invalidate_vm(vm.asid, 0, top)) [[unlikely]] count(&Xe2XeBackendCounters::tlb_failures);
    count(&Xe2XeBackendCounters::tlb_invalidations);
    vm.mappings.clear();
    vm.stale.clear();
    vm.pt.shutdown();
    (void)asids_.remove(vm.asid);
    if (vm.faults) vm.faults->close();
    (void)dying_vms_.remove_at(i);
  }
}

bool IntelXe2XeBackend::vm_info(uint64_t token, VmInfo* out) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Vm>* vm = vms_.find(token);
  if (!vm || !out) return false;
  out->asid = (*vm)->asid;
  out->root = (*vm)->pt.root();
  out->mappings = static_cast<uint32_t>((*vm)->mappings.count());
  out->banned = (*vm)->banned;
  out->tlb_dirty = (*vm)->tlb_dirty;
  return true;
}

uint32_t IntelXe2XeBackend::live_vms() {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(vms_.count() + dying_vms_.count());
}

// --- Page-table work

// Maps one record's range into the page tables (nothing when it is zapped). On failure what this call wrote is taken out again.
int32_t IntelXe2XeBackend::map_locked(Vm& vm, Mapping& m) {
  if (m.zapped) return 0;
  const uint64_t bytes = m.end - m.start;
  if (m.kind == XeVmaKind::Null) return errno_of(vm.pt.map_null(m.start, bytes));
  Xe2PteFlags f;
  f.pat_index = static_cast<uint8_t>(m.pat_index);
  f.writable = (m.flags & ux::kDrmXeVmBindFlagReadonly) == 0;
  uint64_t va = m.start;
  PtStatus s = PtStatus::Ok;
  if (m.kind == XeVmaKind::Userptr) {
    const Pin& pin = *m.pin;
    uint64_t index = (m.offset - pin.address) / kPage;
    while (va < m.end && s == PtStatus::Ok) {
      // A run of physically consecutive pages in one call.
      const uint64_t first = pin.pages[index];
      uint64_t run = 1;
      while (va + run * kPage < m.end && pin.pages[index + run] == first + run * kPage) ++run;
      s = vm.pt.map(va, first, run * kPage, f);
      if (s == PtStatus::Ok) {
        va += run * kPage;
        index += run;
      }
    }
  } else {
    const Object& o = *m.object;
    if (!o.backed()) [[unlikely]] return -err::kInval;
    f.device_memory = o.where == Object::Where::Local;
    uint64_t offset = m.offset;   // in the object
    uint64_t base = 0;            // object offset of the current piece
    auto map_piece = [&](uint64_t physical, uint64_t piece) {
      if (s != PtStatus::Ok || va >= m.end || offset >= base + piece) {
        base += piece;
        return;
      }
      const uint64_t skip = offset - base;
      uint64_t len = piece - skip;
      if (len > m.end - va) len = m.end - va;
      s = vm.pt.map(va, physical + skip, len, f);
      if (s == PtStatus::Ok) {
        va += len;
        offset += len;
      }
      base += piece;
    };
    if (o.where == Object::Where::Local) {
      for (const Object::Block& b : o.local) map_piece(b.address, b.bytes);
    } else {
      for (const driver::DmaBuffer& c : o.system) map_piece(c.bus(), c.size());
    }
    if (s == PtStatus::Ok && va != m.end) [[unlikely]] s = PtStatus::BadRange;   // the range runs past the object
  }
  if (s != PtStatus::Ok) [[unlikely]] {
    if (va > m.start) (void)vm.pt.unmap(m.start, va - m.start);   // whole calls: never cuts a page
    return errno_of(s);
  }
  return 0;
}

// Takes [start, end) out of the records and the page tables. Records cut by the range keep their outer parts; when the page tables
// refuse to cut a large page, every record touched is unmapped whole and its outer parts are mapped again. `touched` says whether
// anything was unmapped (a TLB invalidation is needed). The removed records go to the VM's stale list, which keeps their memory until
// the caller has invalidated the TLBs. Object counts: one per record in the mappings or the stale list.
int32_t IntelXe2XeBackend::unmap_locked(Vm& vm, uint64_t start, uint64_t end, bool* touched) {
  bool overlap = false;
  for (const Mapping& m : vm.mappings) overlap = overlap || (m.start < end && m.end > start);
  if (!overlap) return 0;
  List<Mapping> keep(allocator_), remap(allocator_);
  if (!keep.reserve(vm.mappings.count() + 2) || !remap.reserve(2) || !vm.stale.reserve(vm.stale.count() + vm.mappings.count()))
    [[unlikely]] return -err::kNoMem;
  const PtStatus s = vm.pt.unmap(start, end - start);
  const bool split = s == PtStatus::WouldSplit;
  if (s != PtStatus::Ok && !split) [[unlikely]] return errno_of(s);
  *touched = true;
  for (const Mapping& m : vm.mappings) {
    if (m.end <= start || m.start >= end) {
      (void)keep.push_back(m);
      continue;
    }
    if (split && !m.zapped) (void)vm.pt.unmap(m.start, m.end - m.start);   // a whole record: no cut
    if (m.start < start) {
      Mapping left = m;
      left.end = start;
      (void)keep.push_back(left);
      if (split) (void)remap.push_back(left);
      if (left.object) ++left.object->mappings;
    }
    if (m.end > end) {
      Mapping right = m;
      right.start = end;
      right.offset = m.offset + (end - m.start);
      (void)keep.push_back(right);
      if (split) (void)remap.push_back(right);
      if (right.object) ++right.object->mappings;
    }
    (void)vm.stale.push_back(m);   // (reserved; the record's count moves with it)
  }
  (void)vm.mappings.swap(keep);    // in address order: `keep` was filled in order
  int32_t r = 0;
  for (Mapping& m : remap) {
    if (r == 0) r = map_locked(vm, m);
    count(&Xe2XeBackendCounters::remaps);
  }
  return r;
}

// Drops the stale records from index `from` on (after a TLB invalidation).
void IntelXe2XeBackend::drop_stale_locked(Vm& vm, uint64_t from) {
  while (vm.stale.count() > from) {
    const SharedPointer<Object> object = vm.stale[vm.stale.count() - 1].object;
    if (object) --object->mappings;
    (void)vm.stale.remove_at(vm.stale.count() - 1);
  }
}

// --- Binds

SharedPointer<IntelXe2XeBackend::Lane> IntelXe2XeBackend::lane_locked(uint64_t key) {
  SharedPointer<Lane>* found = lanes_.find(key);
  if (found) return *found;
  SharedPointer<Lane> lane = SharedPointer<Lane>::make(allocator_, allocator_);
  if (!lane || !lanes_.put(key, lane)) [[unlikely]] return SharedPointer<Lane>();
  return lane;
}

int32_t IntelXe2XeBackend::bind(const intel_mem::XeBindJob& job, FenceRef* fence) {
  if (!fence || job.steps.count() == 0) [[unlikely]] return -err::kInval;
  SharedPointer<Work> work = SharedPointer<Work>::make(allocator_, allocator_);
  if (!work || !work->steps.reserve(job.steps.count()) || !work->objects.reserve(job.steps.count()) ||
      !work->pins.reserve(job.steps.count()) || !work->waits.reserve(job.waits.count() + job.steps.count())) [[unlikely]]
    return -err::kNoMem;
  work->kind = Work::Kind::Bind;
  work->fence = SharedPointer<IntelMemDmaFence>::make(allocator_, allocator_, true);
  if (!work->fence) [[unlikely]] return -err::kNoMem;
  for (const FenceRef& f : job.waits) (void)work->waits.push_back(f);
  work->user_fence = job.user_fence;

  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Vm>* vmp = vms_.find(job.vm_token);
  if (!vmp) [[unlikely]] return -err::kInval;
  work->vm = *vmp;
  Vm& vm = *work->vm;
  if (vm.banned) [[unlikely]] return -err::kCanceled;
  uint64_t lane_key = vm.token;
  if (job.queue_token != 0) {
    SharedPointer<Queue>* q = queues_.find(job.queue_token);
    if (!q || !(*q)->bind || (*q)->killed) [[unlikely]] return -err::kInval;
    lane_key = job.queue_token;
  }
  // Everything that can fail is done before the page tables are touched: objects found and given memory, user pages pinned.
  for (const XeBindStep& step : job.steps) {
    SharedPointer<Object> object;
    SharedPointer<Pin> pin;
    if (step.end <= step.start || (step.start % kPage) != 0 || (step.end % kPage) != 0) [[unlikely]] return -err::kInval;
    if (step.op != XeStepOp::Unmap && step.kind == XeVmaKind::Mirror) [[unlikely]] return -err::kInval;   // fault mode only
    // Bind-time decompression needs an in-place resolve of the CCS, which the document does not give (see the status file).
    if (step.flags & ux::kDrmXeVmBindFlagDecompress) [[unlikely]] return -err::kOpNotSupp;
    if (step.op != XeStepOp::Unmap && step.kind == XeVmaKind::Object) {
      SharedPointer<Object>* o = objects_.find(step.object_token);
      if (!o) [[unlikely]] return -err::kInval;
      object = *o;
      if (step.op == XeStepOp::Map) {
        if (step.offset > object->size || step.end - step.start > object->size - step.offset) [[unlikely]] return -err::kInval;
        const int32_t r = back_object_locked(object, ~0u);
        if (r != 0) [[unlikely]] return r;
      } else {
        const uint32_t region = step.region;
        if (region != config_.system_region && region != config_.local_region) [[unlikely]] return -err::kInval;
        if (!object->backed()) {
          const int32_t r = back_object_locked(object, region);
          if (r != 0) [[unlikely]] return r;
        } else {
          const bool there = (object->where == Object::Where::Local) == (region == config_.local_region);
          if (!there) {
            // Moved when the bind runs (run_bind_locked), after the VM's exec jobs like an unmap: the region must be allowed.
            if (!(object->placement & (1u << region)) || (region == config_.local_region && !parts_.vram)) [[unlikely]] return -err::kInval;
            work->barrier = true;
          }
        }
      }
      if (object->ready) (void)work->waits.push_back(object->ready);
    }
    if (step.op == XeStepOp::Map && step.kind == XeVmaKind::Userptr) {
      if (!parts_.processes || (step.offset % kPage) != 0) [[unlikely]] return -err::kInval;
      pin = SharedPointer<Pin>::make(allocator_, allocator_);
      if (!pin) [[unlikely]] return -err::kNoMem;
      const uint64_t pages = (step.end - step.start) / kPage;
      if (!pin->pages.resize(pages)) [[unlikely]] return -err::kNoMem;
      pin->processes = parts_.processes;
      pin->process = parts_.processes->acquire_current();
      pin->address = step.offset;
      pin->writable = (step.flags & ux::kDrmXeVmBindFlagReadonly) == 0;
      if (pin->process == 0) [[unlikely]] return -err::kFault;
      pin->generation = parts_.processes->mapping_generation(pin->process);
      if (!parts_.processes->pin_pages(pin->process, pin->address, pin->writable, pin->pages.view())) [[unlikely]] return -err::kFault;
      pin->pinned = true;
    }
    if (step.op == XeStepOp::Unmap && !vm.long_running()) work->barrier = true;
    (void)work->steps.push_back(step);
    (void)work->objects.push_back(object);
    (void)work->pins.push_back(pin);
  }
  work->exec_seq = vm.exec_seq;
  if (work->user_fence.present) {
    work->process = parts_.processes ? parts_.processes->acquire_current() : 0;
    if (work->process == 0) [[unlikely]] return -err::kFault;
  }
  SharedPointer<Lane> lane = lane_locked(lane_key);
  if (!lane) [[unlikely]] {
    if (work->process) parts_.processes->release(work->process);
    return -err::kNoMem;
  }
  count(&Xe2XeBackendCounters::binds);
  if (lane->work.count() == 0 && ready_locked(*work)) {
    const int32_t r = run_bind_locked(*work);
    if (r != 0) [[unlikely]] {
      if (work->process) parts_.processes->release(work->process);
      work->process = 0;
      count(&Xe2XeBackendCounters::bind_failures);
      return r;
    }
    *fence = work->fence;
    finish_work_locked(*work, false);
    return 0;
  }
  if (!lane->work.push_back(work)) [[unlikely]] {
    if (work->process) parts_.processes->release(work->process);
    return -err::kNoMem;
  }
  ++vm.users;
  count(&Xe2XeBackendCounters::deferred);
  *fence = work->fence;
  wake_.set();
  return 0;
}

bool IntelXe2XeBackend::ready_locked(const Work& work) const {
  if (!all_signaled(work.waits)) return false;
  if (work.kind == Work::Kind::Bind && work.barrier) {
    for (const uint64_t seq : work.vm->unfinished) {
      if (seq <= work.exec_seq) return false;
    }
  }
  return true;
}

// Applies a bind's steps. On a failure every record of the touched range is put back as it was; if that fails too the VM is banned.
int32_t IntelXe2XeBackend::run_bind_locked(Work& work) {
  Vm& vm = *work.vm;
  if (vm.banned) [[unlikely]] return -err::kCanceled;
  List<Mapping> snapshot(allocator_);
  if (!snapshot.reserve(vm.mappings.count())) [[unlikely]] return -err::kNoMem;
  for (const Mapping& m : vm.mappings) (void)snapshot.push_back(m);
  const uint64_t stale_before = vm.stale.count();
  uint64_t low = ~uint64_t{0}, high = 0;
  bool touched = false, mapped = false, tried = false;   // `tried`: a map reached the page tables (even if it failed)
  int32_t r = 0;
  for (uint64_t i = 0; i < work.steps.count() && r == 0; ++i) {
    const XeBindStep& step = work.steps[i];
    // The range this job may change: the steps and every record they reach into (an unmap cut can unmap and remap a whole record).
    low = step.start < low ? step.start : low;
    high = step.end > high ? step.end : high;
    for (const Mapping& m : snapshot) {
      if (m.start >= step.end || m.end <= step.start) continue;
      low = m.start < low ? m.start : low;
      high = m.end > high ? m.end : high;
    }
    switch (step.op) {
      case XeStepOp::Unmap:
        r = unmap_locked(vm, step.start, step.end, &touched);
        break;
      case XeStepOp::Map: {
        Mapping m;
        m.start = step.start;
        m.end = step.end;
        m.kind = step.kind;
        m.object = work.objects[i];
        m.pin = work.pins[i];
        m.offset = step.offset;
        m.pat_index = step.pat_index;
        m.flags = step.flags;
        uint64_t at = 0;
        while (at < vm.mappings.count() && vm.mappings[at].start < m.start) ++at;
        const bool overlaps = (at < vm.mappings.count() && vm.mappings[at].start < m.end) ||
                              (at > 0 && vm.mappings[at - 1].end > m.start);
        if (overlaps) [[unlikely]] {
          r = -err::kInval;
          break;
        }
        tried = true;
        r = map_locked(vm, m);
        if (r != 0) [[unlikely]] break;
        if (!vm.mappings.insert(at, m)) [[unlikely]] {
          (void)vm.pt.unmap(m.start, m.end - m.start);
          r = -err::kNoMem;
          break;
        }
        if (m.object) ++m.object->mappings;
        mapped = true;
        break;
      }
      case XeStepOp::Prefetch: {
        // The memory is in the asked-for region (bind() gave it there), or moves there now (9.8) with its mappings.
        const SharedPointer<Object>& object = work.objects[i];
        const bool to_local = step.region == config_.local_region;
        if (object && object->backed() && (object->where == Object::Where::Local) != to_local) r = move_object_locked(object, to_local, true);
        break;
      }
    }
  }
  if (r != 0 && !touched && !tried) [[unlikely]] return r;   // refused before anything changed
  if (r != 0) [[unlikely]] {
    // Back to the snapshot. Only records that reach into [low, high) can differ from it: those of the current list come out of the
    // page tables, those of the snapshot go in again (whole records: never a cut page). The rest are the same in both lists and stay
    // as they are, so their page tables stay too and putting the old records back needs no new table where none was freed.
    const auto inside = [low, high](const Mapping& m) { return m.start < high && m.end > low; };
    for (const Mapping& m : vm.mappings) {
      if (!inside(m)) continue;
      if (!m.zapped) (void)vm.pt.unmap(m.start, m.end - m.start);
      if (m.object) --m.object->mappings;
    }
    bool restored = true;
    for (Mapping& m : snapshot) {
      if (!inside(m)) continue;
      if (!m.zapped) restored = map_locked(vm, m) == 0 && restored;
      if (m.object) ++m.object->mappings;
    }
    (void)vm.mappings.swap(snapshot);   // (the same allocator)
    count(&Xe2XeBackendCounters::tlb_invalidations);
    if (parts_.tlb->invalidate_vm(vm.asid, low, high)) {
      drop_stale_locked(vm, stale_before);   // the records this job removed are back in the list
    } else {
      count(&Xe2XeBackendCounters::tlb_failures);
    }
    vm.tlb_dirty = true;
    if (!restored) [[unlikely]] vm.banned = true;
    return r;
  }
  if (touched) {
    count(&Xe2XeBackendCounters::tlb_invalidations);
    if (parts_.tlb->invalidate_vm(vm.asid, low, high)) {
      drop_stale_locked(vm, stale_before);   // the removed records' memory may go now
    } else {
      count(&Xe2XeBackendCounters::tlb_failures);   // kept in `stale` until the VM goes
    }
  }
  if (mapped || touched) vm.tlb_dirty = true;   // null or scratch entries of the range may be in the TLBs
  return 0;
}

// --- Exec queues

int32_t IntelXe2XeBackend::create_queue(const intel_mem::XeQueueDesc& desc, uint64_t* token) {
  if (!token) [[unlikely]] return -err::kInval;
  SharedPointer<Queue> queue = SharedPointer<Queue>::make(allocator_);
  if (!queue) [[unlikely]] return -err::kNoMem;
  queue->user_class = desc.engine_class;
  queue->width = desc.width;
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Vm>* vm = vms_.find(desc.vm_token);
  if (vm) queue->vm = *vm;
  if (desc.bind_queue) {
    queue->bind = true;
  } else {
    if (!queue->vm) [[unlikely]] return -err::kInval;
    // No protected-content session (create_object): ENODEV, as Linux answers when PXP is not enabled.
    if (desc.pxp_type != 0) [[unlikely]] return -err::kNoDev;
    // Restoring a queue from user hang-replay state is not implemented yet (checklist F9).
    if (desc.hang_replay != 0) [[unlikely]] return -err::kOpNotSupp;
    Xe2QueueDesc d;
    if (!hardware_class(desc.engine_class, &d.engine_class)) [[unlikely]] return -err::kInval;
    if (desc.gt_id > 1) [[unlikely]] return -err::kInval;
    d.gt = desc.gt_id == 1 ? Gt::Media : Gt::Primary;
    d.logical_mask = desc.logical_mask;
    d.width = desc.width;
    d.has_vm = true;
    d.root_table_entry = pte_table(queue->vm->pt.root(), config_.table_pat_index, false);
    d.asid_valid = true;
    d.asid = queue->vm->asid;
    d.long_running = desc.long_running || queue->vm->long_running();
    d.disable_state_cache_perf_fix = desc.disable_state_cache_fix;
    constexpr intel_uc::UcPriority kPriority[3] = {intel_uc::UcPriority::Low, intel_uc::UcPriority::Normal, intel_uc::UcPriority::High};
    if (desc.priority > 2 || desc.group_priority > 2) [[unlikely]] return -err::kInval;
    d.policies.priority = kPriority[desc.priority];
    if (desc.timeslice_us != 0) d.policies.quantum_us = desc.timeslice_us > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(desc.timeslice_us);
    // The low-latency hint marks the context as compute for SLPC (GuCHuC.md 10.5).
    if (desc.flags & ux::kDrmXeExecQueueLowLatencyHint) d.policies.slpc_flags |= 1u << 28;
    if (desc.group_primary) {
      d.group = Xe2GroupRole::Primary;
    } else if (desc.group_token != 0) {
      SharedPointer<Queue>* p = queues_.find(desc.group_token);
      if (!p || (*p)->bind || (*p)->killed) [[unlikely]] return -err::kInval;
      d.group = Xe2GroupRole::Secondary;
      d.group_primary = (*p)->hw;
    }
    d.group_priority = static_cast<uint8_t>(desc.group_priority);
    uint64_t hw = 0;
    const Xe2SubmitStatus s = parts_.submission->create_queue(d, &hw);
    if (s != Xe2SubmitStatus::Ok) [[unlikely]] return s == Xe2SubmitStatus::NoSpace ? -err::kNoSpc : errno_of(s);
    queue->hw = hw;
  }
  queue->token = next_token_locked();
  if (!queues_.put(queue->token, queue)) [[unlikely]] {
    if (queue->hw) parts_.submission->kill_queue(queue->hw);
    return -err::kNoMem;
  }
  if (queue->vm) ++queue->vm->users;
  *token = queue->token;
  return 0;
}

void IntelXe2XeBackend::kill_queue(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Queue>* found = queues_.find(token);
  if (!found) return;
  SharedPointer<Queue> queue = *found;
  (void)queues_.remove(token);
  queue->killed = true;
  // Work still waiting in its lane fails; what is on the hardware fails through the listener once the GuC lets the context go.
  SharedPointer<Lane>* lane = lanes_.find(token);
  if (lane) {
    SharedPointer<Lane> l = *lane;
    (void)lanes_.remove(token);
    for (SharedPointer<Work>& w : l->work) {
      finish_work_locked(*w, true);
      if (w->vm) --w->vm->users;
    }
  }
  if (queue->hw) parts_.submission->kill_queue(queue->hw);
  if (queue->vm) {
    --queue->vm->users;
    queue->vm = SharedPointer<Vm>();
  }
  release_dead_vms_locked();
}

intel_mem::XeQueueStatus IntelXe2XeBackend::queue_status(uint64_t token) {
  intel_mem::XeQueueStatus out;
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Queue>* q = queues_.find(token);
  if (!q) return out;
  SharedPointer<Lane>* lane = lanes_.find(token);
  out.jobs_in_flight = lane ? static_cast<uint32_t>((*lane)->work.count()) : 0;
  if ((*q)->hw == 0) return out;
  Xe2QueueState st;
  if (!parts_.submission->queue_state((*q)->hw, &st)) return out;
  out.jobs_in_flight += st.pending;
  out.banned = st.banned;
  out.reset = st.reset;
  if (st.banned && st.cause != Xe2BanCause::Killed) out.ban_reasons = ux::kDrmXeExecQueueBanReasonGpuHang;
  return out;
}

int32_t IntelXe2XeBackend::set_group_priority(uint64_t token, uint64_t priority) {
  if (priority > 2) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Queue>* q = queues_.find(token);
  if (!q || (*q)->hw == 0) [[unlikely]] return -err::kInval;
  return errno_of(parts_.submission->set_group_priority((*q)->hw, static_cast<uint8_t>(priority)));
}

uint64_t IntelXe2XeBackend::hardware_queue(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Queue>* q = queues_.find(token);
  return q ? (*q)->hw : 0;
}

// --- Exec

int32_t IntelXe2XeBackend::submit(const intel_mem::XeExecJob& job, FenceRef* fence) {
  if (!fence || job.batches.count() == 0) [[unlikely]] return -err::kInval;
  SharedPointer<Work> work = SharedPointer<Work>::make(allocator_, allocator_);
  if (!work || !work->waits.reserve(job.waits.count()) || !work->batches.reserve(job.batches.count())) [[unlikely]] return -err::kNoMem;
  for (const FenceRef& f : job.waits) (void)work->waits.push_back(f);
  for (const uint64_t b : job.batches) (void)work->batches.push_back(b);
  work->kind = Work::Kind::Exec;
  work->user_fence = job.user_fence;
  if (work->user_fence.present && (work->user_fence.address % 8) != 0) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Queue>* q = queues_.find(job.queue_token);
  if (!q || (*q)->bind || (*q)->killed) [[unlikely]] return -err::kNoEnt;
  work->queue = *q;
  Queue& queue = **q;
  if (!queue.vm || queue.vm->token != job.vm_token) [[unlikely]] return -err::kInval;
  if (job.batches.count() != queue.width) [[unlikely]] return -err::kInval;
  work->vm = queue.vm;
  Vm& vm = *work->vm;
  if (vm.banned) [[unlikely]] return -err::kCanceled;
  Xe2QueueState st;
  if (!parts_.submission->queue_state(queue.hw, &st)) [[unlikely]] return -err::kNoEnt;
  if (st.banned) [[unlikely]] return -err::kCanceled;
  work->fence = SharedPointer<IntelMemDmaFence>::make(allocator_, allocator_, true, queue.user_class);
  if (!work->fence) [[unlikely]] return -err::kNoMem;
  // What madvise took out of the page tables is bound again before the job (the reference's rebind at exec).
  for (Mapping& m : vm.mappings) {
    if (!m.zapped) continue;
    m.zapped = false;
    const int32_t r = map_locked(vm, m);
    if (r != 0) [[unlikely]] {
      m.zapped = true;
      return r;
    }
    vm.tlb_dirty = true;
  }
  SharedPointer<Lane> lane = lane_locked(queue.token);
  if (!lane || !vm.unfinished.reserve(vm.unfinished.count() + 1) || !lane->work.reserve(lane->work.count() + 1)) [[unlikely]]
    return -err::kNoMem;
  work->exec_seq = ++vm.exec_seq;
  (void)vm.unfinished.push_back(work->exec_seq);
  count(&Xe2XeBackendCounters::execs);
  if (lane->work.count() == 0 && ready_locked(*work)) {
    const int32_t r = run_exec_locked(*work);
    if (r == 0) {
      *fence = work->fence;
      return 0;
    }
    if (r != -err::kAgain) [[unlikely]] {
      remove_unfinished(vm, work->exec_seq);   // not submitted: it was never started
      count(&Xe2XeBackendCounters::exec_failures);
      return r;
    }
    // The ring is full: it waits in the lane for room.
  }
  (void)lane->work.push_back(work);   // (reserved)
  ++vm.users;
  count(&Xe2XeBackendCounters::deferred);
  *fence = work->fence;
  wake_.set();
  return 0;
}

// Puts the job on the hardware: 0, -EAGAIN when its ring is full (try again later), or another negated errno.
int32_t IntelXe2XeBackend::run_exec_locked(Work& work) {
  Queue& queue = *work.queue;
  Vm& vm = *work.vm;
  if (queue.killed || vm.banned) [[unlikely]] return -err::kCanceled;
  Xe2SubmitJob j;
  if (queue.width > 1) {
    j.parallel_batches = work.batches.view();
  } else {
    j.batch_address = work.batches[0];
  }
  j.batch_ppgtt = true;
  j.invalidate_tlb = vm.tlb_dirty;
  j.user_fence = work.user_fence.present;
  j.fence_address = work.user_fence.address;
  j.fence_value = work.user_fence.value;
  uint64_t number = 0;
  const Xe2SubmitStatus s = parts_.submission->submit(queue.hw, j, &number);
  if (s != Xe2SubmitStatus::Ok) [[unlikely]] return errno_of(s);
  vm.tlb_dirty = false;
  track_inflight(queue.hw, number, work.fence, work.vm, SharedPointer<Object>(), kNoSlot, work.exec_seq, work.user_fence.present);
  return 0;
}

void IntelXe2XeBackend::user_fence_after(const FenceRef& fence, uint64_t address, uint64_t value) {
  if (!parts_.processes) [[unlikely]] {
    count(&Xe2XeBackendCounters::user_fence_failures);
    return;
  }
  const uint64_t process = parts_.processes->acquire_current();
  if (!fence || fence->signaled()) {
    write_user_fence(process, address, value);
    if (process) parts_.processes->release(process);
    return;
  }
  SharedPointer<Work> work = SharedPointer<Work>::make(allocator_, allocator_);
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Lane> lane = lane_locked(kUserFenceLane);
  if (!work || !lane || !work->waits.push_back(fence)) [[unlikely]] {
    count(&Xe2XeBackendCounters::user_fence_failures);
    if (process) parts_.processes->release(process);
    return;
  }
  work->kind = Work::Kind::UserFence;
  work->user_fence.present = true;
  work->user_fence.address = address;
  work->user_fence.value = value;
  work->process = process;
  if (!lane->work.push_back(work)) [[unlikely]] {
    count(&Xe2XeBackendCounters::user_fence_failures);
    if (process) parts_.processes->release(process);
    return;
  }
  wake_.set();
}

void IntelXe2XeBackend::write_user_fence(uint64_t process, uint64_t address, uint64_t value) {
  const bool ok = process != 0 && parts_.processes && parts_.processes->write_u64(process, address, value);
  count(ok ? &Xe2XeBackendCounters::user_fences : &Xe2XeBackendCounters::user_fence_failures);
  intel_mem::IntelMemXeUserFenceEvents* events = __atomic_load_n(&events_, __ATOMIC_ACQUIRE);
  if (events) events->notify();
}

// --- Lanes

void IntelXe2XeBackend::finish_work_locked(Work& work, bool failed) {
  if (work.kind == Work::Kind::Exec && failed && work.vm) {
    remove_unfinished(*work.vm, work.exec_seq);   // never started: it no longer holds back the VM's unmaps
    count(&Xe2XeBackendCounters::exec_failures);
  }
  if (work.kind == Work::Kind::Bind && failed) count(&Xe2XeBackendCounters::bind_failures);
  if (work.fence) (void)work.fence->signal(failed);
  if (work.kind != Work::Kind::Exec && work.user_fence.present) write_user_fence(work.process, work.user_fence.address, work.user_fence.value);
  if (work.process) parts_.processes->release(work.process);
  work.process = 0;
}

void IntelXe2XeBackend::run_lanes_locked() {
  List<uint64_t> empty(allocator_);
  ObjectCursor cursor;
  for (bool more = lanes_.first(&cursor); more; more = lanes_.next(&cursor)) {
    const uint64_t key = lanes_.element(cursor)->key;
    Lane& lane = *lanes_.element(cursor)->value;
    uint64_t i = 0;
    while (i < lane.work.count()) {
      SharedPointer<Work> w = lane.work[i];
      if (!ready_locked(*w)) {
        if (key == kUserFenceLane) {   // unordered
          ++i;
          continue;
        }
        break;
      }
      if (w->kind == Work::Kind::Exec) {
        const int32_t r = run_exec_locked(*w);
        if (r == -err::kAgain) break;   // the ring is full: later
        if (r != 0) [[unlikely]] finish_work_locked(*w, true);
      } else if (w->kind == Work::Kind::Bind) {
        const int32_t r = run_bind_locked(*w);
        if (r != 0) [[unlikely]] w->vm->banned = true;   // a bind that fails after the ioctl leaves the VM unusable
        finish_work_locked(*w, r != 0);
      } else {
        finish_work_locked(*w, false);
      }
      if (w->vm) --w->vm->users;
      (void)lane.work.remove_at(i);
    }
    if (lane.work.count() == 0) (void)empty.push_back(key);
  }
  for (const uint64_t key : empty) (void)lanes_.remove(key);
}

uint32_t IntelXe2XeBackend::pending_work() {
  kernel::ScopedMutex guard(mutex_);
  uint64_t n = 0;
  ObjectCursor cursor;
  for (bool more = lanes_.first(&cursor); more; more = lanes_.next(&cursor)) n += lanes_.element(cursor)->value->work.count();
  return static_cast<uint32_t>(n);
}

// --- Jobs on the hardware

void IntelXe2XeBackend::track_inflight(uint64_t hw_token, uint64_t number, const FenceRef& fence, const SharedPointer<Vm>& vm,
                                       const SharedPointer<Object>& object, uint32_t slot, uint64_t exec_seq, bool user_fence) {
  bool kept = false;
  {
    kernel::ScopedMutex hold(inflight_mutex_);
    SharedPointer<Inflight>* found = inflight_.find(hw_token);
    SharedPointer<Inflight> list = found ? *found : SharedPointer<Inflight>::make(allocator_, allocator_);
    // Room in the retired list for every job on the hardware, so that the listener never needs memory.
    if (list && retired_.reserve(retired_.count() + inflight_entries_ + 1) && list->entries.reserve(list->entries.count() + 1) &&
        (found || inflight_.put(hw_token, list))) {
      Inflight::Entry e;
      e.number = number;
      e.job.fence = fence;
      e.job.vm = vm;
      e.job.object = object;   // a clear's memory stays until the clear has finished
      e.job.slot = slot;
      e.job.exec_seq = exec_seq;
      e.user_fence = user_fence;
      (void)list->entries.push_back(e);   // (reserved)
      ++inflight_entries_;
      kept = true;
    }
  }
  if (!kept) [[unlikely]] {
    // No memory to follow it: it is waited for here (the submission backend's job timeout bounds the wait), then retired at once.
    const driver::FenceStatus st = parts_.submission->wait(hw_token, number, kXe2JobTimeoutUs + kWaitStepUs);
    if (fence) (void)fence->signal(st != driver::FenceStatus::Done);
    if (slot != kNoSlot) slots_used_ &= ~(1u << slot);
    if (vm && exec_seq != 0) remove_unfinished(*vm, exec_seq);
    return;
  }
  if (vm) ++vm->users;
  // It may have finished before it was in the table (the listener found nothing then).
  const driver::FenceStatus st = parts_.submission->wait(hw_token, number, 0);
  if (st != driver::FenceStatus::TimedOut) job_signalled(hw_token, number, st == driver::FenceStatus::Failed);
}

void IntelXe2XeBackend::remove_unfinished(Vm& vm, uint64_t exec_seq) {
  for (uint64_t i = 0; i < vm.unfinished.count(); ++i) {
    if (vm.unfinished[i] == exec_seq) {
      (void)vm.unfinished.remove_at(i);
      return;
    }
  }
}

void IntelXe2XeBackend::job_signalled(uint64_t token, uint64_t fence, bool failed) {
  bool notify = false;
  {
    kernel::ScopedMutex hold(inflight_mutex_);
    SharedPointer<Inflight>* found = inflight_.find(token);
    if (!found) return;
    Inflight& list = **found;
    while (list.entries.count() != 0 && list.entries[0].number <= fence) {
      Inflight::Entry& e = list.entries[0];
      const bool this_failed = failed && e.number == fence;
      if (e.job.fence) (void)e.job.fence->signal(this_failed);
      notify = notify || e.user_fence;
      (void)retired_.push_back(e.job);   // (room was reserved when it was tracked)
      --inflight_entries_;
      (void)list.entries.remove_at(0);
    }
    if (list.entries.count() == 0) (void)inflight_.remove(token);
  }
  if (notify) {
    intel_mem::IntelMemXeUserFenceEvents* events = __atomic_load_n(&events_, __ATOMIC_ACQUIRE);
    if (events) events->notify();
  }
  wake_.set();
}

// With the backend's mutex: the jobs the listener retired give back their slots and their hold on their VM.
void IntelXe2XeBackend::retire_finished() {
  kernel::ScopedMutex hold(inflight_mutex_);
  for (Retired& r : retired_) {
    if (r.slot != kNoSlot) slots_used_ &= ~(1u << r.slot);
    if (r.vm) {
      if (r.exec_seq != 0) remove_unfinished(*r.vm, r.exec_seq);
      --r.vm->users;
    }
  }
  retired_.clear();   // (keeps its room)
}

// --- madvise and userptr

void IntelXe2XeBackend::invalidate_range(uint64_t vm_token, uint64_t start, uint64_t end) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Vm>* found = vms_.find(vm_token);
  if (!found || end <= start) return;
  Vm& vm = **found;
  bool any = false;
  for (Mapping& m : vm.mappings) {
    if (m.end <= start || m.start >= end || m.zapped || m.kind == XeVmaKind::Null) continue;
    (void)vm.pt.unmap(m.start, m.end - m.start);   // a whole record: never cuts a page
    m.zapped = true;
    any = true;
  }
  if (!any) return;
  count(&Xe2XeBackendCounters::tlb_invalidations);
  if (!parts_.tlb->invalidate_vm(vm.asid, start, end)) [[unlikely]] count(&Xe2XeBackendCounters::tlb_failures);
}

// EXEC step 4: userptr records whose process's mappings changed since they were pinned are pinned again and mapped to the new pages.
// The old pins stay (as stale records) until the TLBs have forgotten them.
int32_t IntelXe2XeBackend::repin_userptrs(uint64_t vm_token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Vm>* found = vms_.find(vm_token);
  if (!found) [[unlikely]] return -err::kInval;
  Vm& vm = **found;
  const uint64_t stale_before = vm.stale.count();
  bool changed = false;
  int32_t r = 0;
  for (Mapping& m : vm.mappings) {
    if (m.kind != XeVmaKind::Userptr || !m.pin) continue;
    const Pin& old = *m.pin;
    if (parts_.processes->mapping_generation(old.process) == old.generation) continue;
    SharedPointer<Pin> pin = SharedPointer<Pin>::make(allocator_, allocator_);
    if (!pin || !pin->pages.resize((m.end - m.start) / kPage) || !vm.stale.reserve(vm.stale.count() + 1)) [[unlikely]] {
      r = -err::kNoMem;
      break;
    }
    pin->processes = parts_.processes;
    pin->process = parts_.processes->acquire_current();
    pin->address = m.offset;
    pin->writable = old.writable;
    if (pin->process != old.process) [[unlikely]] {   // another process's range (the pin gives the handle back)
      r = -err::kFault;
      break;
    }
    pin->generation = parts_.processes->mapping_generation(pin->process);
    if (!parts_.processes->pin_pages(pin->process, pin->address, pin->writable, pin->pages.view())) [[unlikely]] {
      r = -err::kFault;
      break;
    }
    pin->pinned = true;
    Mapping next = m;
    next.pin = pin;
    if (!m.zapped) (void)vm.pt.unmap(m.start, m.end - m.start);   // a whole record
    changed = true;
    const int32_t mr = map_locked(vm, next);
    (void)vm.stale.push_back(m);   // (reserved) the old pages, until the invalidation below
    if (mr != 0) [[unlikely]] {
      // The record has no entries now: it is bound again at the next exec (as after madvise).
      m.zapped = true;
      m.pin = pin;
      r = mr;
      break;
    }
    m.pin = pin;
    m.zapped = false;
  }
  if (changed) {
    count(&Xe2XeBackendCounters::tlb_invalidations);
    if (parts_.tlb->invalidate_vm(vm.asid, 0, uint64_t{1} << parts_.identity->properties().va_bits)) {
      drop_stale_locked(vm, stale_before);
    } else {
      count(&Xe2XeBackendCounters::tlb_failures);
    }
    vm.tlb_dirty = true;
  }
  return r;
}

}  // namespace hardware::intel_xe2
