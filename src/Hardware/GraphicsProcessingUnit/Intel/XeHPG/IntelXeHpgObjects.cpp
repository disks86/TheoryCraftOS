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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGtt.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint32_t kMiBatchBufferEnd = 0x0Au << 23;   // XeHPG.Commands.md
constexpr uint64_t kSystemPage = 4096;
// One migrate job covers at most this much of an object (the batch then holds at most 32 CCS requests and a few blits).
constexpr uint64_t kSegmentBytes = 256ull << 20;
// The blits treat the memory as a linear 32 bpp surface of rows of kRowBytes (pitch and width fit their fields: 9.7).
constexpr uint64_t kRowBytes = 16 * 1024;
constexpr uint16_t kRowPixels = kRowBytes / 4;

constexpr uint64_t round_up(uint64_t value, uint64_t align) { return (value + align - 1) & ~(align - 1); }

}  // namespace

XeHpgObjects::XeHpgObjects(IntelXeHpgDevice& device, XeHpgScheduler& scheduler, allocators::IAllocator& allocator,
                           driver::ITimeSource& time)
    : device_(device), scheduler_(scheduler), allocator_(allocator), time_(time), objects_(allocator) {}

XeHpgObjects::~XeHpgObjects() { stop(); }

XeHpgStatus XeHpgObjects::start() {
  kernel::ScopedMutex guard(mutex_);
  if (started_) return XeHpgStatus::Ok;
  if (!device_.running()) [[unlikely]] return XeHpgStatus::NotReady;
  if (facts(device_.identity().family()).local_memory) {
    local_ = device_.local_allocator();
    local_bytes_ = device_.local_memory().usable_bytes;
    if (!local_ || local_bytes_ == 0) [[unlikely]] return XeHpgStatus::NotReady;
    const XeHpgStatus st = make_migrate_context();
    if (st != XeHpgStatus::Ok) [[unlikely]] {
      if (migrate_context_ != 0) scheduler_.destroy_context(migrate_context_);
      migrate_context_ = 0;
      migrate_vm_ = UniquePointer<intel_mem::IntelMemPpgtt>();
      migrate_batch_.release();
      migrate_zero_.release();
      migrate_scratch_.release();
      local_ = nullptr;
      return st;
    }
  }
  started_ = true;
  return XeHpgStatus::Ok;
}

// The migrate address space of 9.7: identity map of local memory, the batch, the zeroed CCS source, the scratch page; its context on
// the primary GT's first copy engine at high priority.
XeHpgStatus XeHpgObjects::make_migrate_context() {
  const XeHpgIdentity& identity = device_.identity();
  migrate_vm_ = UniquePointer<intel_mem::IntelMemPpgtt>::make(allocator_, identity.mem(), allocator_);
  if (!migrate_vm_) [[unlikely]] return XeHpgStatus::OutOfMemory;
  intel_mem::MemStatus ms = migrate_vm_->initialize(ppgtt_options(identity));
  if (ms != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(ms);
  XeHpgStatus st = map_identity(identity, *migrate_vm_, local_bytes_);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (!migrate_batch_.allocate(allocator_, kMigrateBatchBytes) || !migrate_zero_.allocate(allocator_, round_up(ccs_bytes(kCcsChunkBytes), kSystemPage)) ||
      !migrate_scratch_.allocate(allocator_, kSystemPage)) [[unlikely]]
    return XeHpgStatus::OutOfMemory;
  migrate_zero_.clean();
  migrate_scratch_.clean();
  intel_mem::PpgttMapping m;
  m.cache = intel_mem::CacheLevel::Uncached;   // the CPU writes the batch; the copy engine reads it without snooping assumptions
  const struct {
    uint64_t va;
    const driver::DmaBuffer* buffer;
  } maps[3] = {{kMigrateBatchVa, &migrate_batch_}, {kMigrateZeroVa, &migrate_zero_}, {kMigrateScratchVa, &migrate_scratch_}};
  for (const auto& map : maps) {
    ms = migrate_vm_->map(map.va, map.buffer->bus(), map.buffer->view().size(), m);
    if (ms != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(ms);
  }
  XeHpgContextDesc d;
  d.gt = GtKind::Primary;
  d.engine_class = intel_mem::EngineClass::Copy;
  d.instance = 0;
  d.pml4 = migrate_vm_->root();
  d.scratch_va = kMigrateScratchVa;
  d.priority = XeHpgPriority::High;
  return scheduler_.create_context(d, &migrate_context_);
}

void XeHpgObjects::stop() {
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  for (bool more = objects_.first(&cursor); more; more = objects_.next(&cursor)) {
    Object& o = *objects_.element(cursor)->value;
    if (o.local.bytes != 0 && local_) (void)local_->release(o.local.offset);
    o.local = LocalAllocation{};
    o.system.release();
    o.saved_ccs.release();
  }
  objects_.clear();
  if (migrate_context_ != 0) scheduler_.destroy_context(migrate_context_);
  migrate_context_ = 0;
  migrate_vm_ = UniquePointer<intel_mem::IntelMemPpgtt>();
  migrate_batch_.release();
  migrate_zero_.release();
  migrate_scratch_.release();
  local_ = nullptr;
  started_ = false;
}

SharedPointer<XeHpgObjects::Object> XeHpgObjects::find(uint64_t token) {
  SharedPointer<Object>* found = objects_.find(token);
  return found ? *found : SharedPointer<Object>();
}

XeHpgStatus XeHpgObjects::create(const XeHpgObjectDesc& desc, uint64_t* token) {
  *token = 0;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return XeHpgStatus::NotReady;
  if (desc.size == 0 || desc.size > (1ull << 47) || (!desc.allow_system && !desc.allow_local)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (desc.allow_local && !local_) {
    if (!desc.allow_system) [[unlikely]] return XeHpgStatus::BadArgument;   // no local memory on this part
  }
  SharedPointer<Object> o = SharedPointer<Object>::make(allocator_);
  if (!o) [[unlikely]] return XeHpgStatus::OutOfMemory;
  o->desc = desc;
  o->desc.allow_local = desc.allow_local && local_ != nullptr;
  o->size = o->desc.allow_local ? round_up(desc.size, XeHpgLocalMemory::kPage) : round_up(desc.size, kSystemPage);
  o->token = ++next_token_;
  if (!desc.defer_backing) {
    const XeHpgStatus st = allocate_storage(*o);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  if (!objects_.put(o->token, o)) [[unlikely]] {
    if (o->local.bytes != 0) (void)local_->release(o->local.offset);
    return XeHpgStatus::OutOfMemory;
  }
  *token = o->token;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgObjects::allocate_system(Object& o) {
  if (!o.system.allocate(allocator_, o.size, kSystemPage)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  o.system.clean();   // the zeros reach memory before the GPU reads it (17.3)
  o.resident = true;
  o.backing = XeHpgBacking{XeHpgRegion::System, o.system.bus(), o.system.view().size(), true};
  return XeHpgStatus::Ok;
}

// The first placement that has room: local memory cleared by the migrate context (main surface and CCS), or zeroed system memory.
XeHpgStatus XeHpgObjects::allocate_storage(Object& o) {
  const bool local_first = o.desc.allow_local && (o.desc.prefer_local || !o.desc.allow_system);
  if (local_first) {
    LocalAllocation a;
    XeHpgStatus st = local_->allocate(o.size, XeHpgLocalMemory::kPage, o.desc.cpu_visible, &a);
    if (st == XeHpgStatus::Ok) {
      st = run_copy(CopyKind::Clear, a.offset, o.size, nullptr, nullptr);
      if (st != XeHpgStatus::Ok) [[unlikely]] {
        (void)local_->release(a.offset);
        return st;
      }
      o.local = a;
      o.resident = true;
      o.backing = XeHpgBacking{XeHpgRegion::Local, a.offset, a.bytes, a.cpu_visible};
      return XeHpgStatus::Ok;
    }
    if (st != XeHpgStatus::NoSpace || !o.desc.allow_system) [[unlikely]] return st;
  }
  if (!o.desc.allow_system) [[unlikely]] return XeHpgStatus::BadArgument;
  return allocate_system(o);
}

void XeHpgObjects::destroy(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object> o = find(token);
  if (!o) return;
  if (o->local.bytes != 0 && local_) (void)local_->release(o->local.offset);
  o->local = LocalAllocation{};
  o->system.release();
  o->saved_ccs.release();
  (void)objects_.remove(token);
}

XeHpgStatus XeHpgObjects::backing(uint64_t token, XeHpgBacking* out) {
  *out = XeHpgBacking{};
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object> o = find(token);
  if (!o) [[unlikely]] return XeHpgStatus::BadArgument;
  if (o->purged) [[unlikely]] return XeHpgStatus::Invalid;
  if (!o->resident) {
    const XeHpgStatus st = allocate_storage(*o);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  *out = o->backing;
  return XeHpgStatus::Ok;
}

bool XeHpgObjects::info(uint64_t token, XeHpgObjectInfo* out) {
  *out = XeHpgObjectInfo{};
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object> o = find(token);
  if (!o) return false;
  out->size = o->size;
  out->resident = o->resident;
  out->backing = o->backing;
  out->evicted = o->evicted;
  out->purgeable = o->purgeable;
  out->purged = o->purged;
  out->may_be_local = o->desc.allow_local;
  out->prefer_local = o->desc.allow_local && (o->desc.prefer_local || !o->desc.allow_system);
  return true;
}

XeHpgStatus XeHpgObjects::evict(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object> o = find(token);
  if (!o) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!o->resident || o->local.bytes == 0 || !o->desc.allow_system) [[unlikely]] return XeHpgStatus::Unsupported;
  driver::DmaBuffer copy, ccs;
  if (!copy.allocate(allocator_, o->size, kSystemPage) || !ccs.allocate(allocator_, round_up(ccs_bytes(o->size), kSystemPage))) [[unlikely]]
    return XeHpgStatus::OutOfMemory;
  const XeHpgStatus st = run_copy(CopyKind::Evict, o->local.offset, o->size, &copy, &ccs);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  (void)local_->release(o->local.offset);
  o->local = LocalAllocation{};
  o->system = static_cast<driver::DmaBuffer&&>(copy);
  o->saved_ccs = static_cast<driver::DmaBuffer&&>(ccs);
  o->evicted = true;
  o->backing = XeHpgBacking{XeHpgRegion::System, o->system.bus(), o->system.view().size(), true};
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgObjects::restore(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object> o = find(token);
  if (!o) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!o->evicted) return XeHpgStatus::Ok;
  LocalAllocation a;
  XeHpgStatus st = local_->allocate(o->size, XeHpgLocalMemory::kPage, o->desc.cpu_visible, &a);
  if (st != XeHpgStatus::Ok) return st;   // NoSpace: an ordinary outcome, the object stays in system memory
  st = run_copy(CopyKind::Restore, a.offset, o->size, &o->system, &o->saved_ccs);
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    (void)local_->release(a.offset);
    return st;
  }
  o->system.release();
  o->saved_ccs.release();
  o->local = a;
  o->evicted = false;
  o->backing = XeHpgBacking{XeHpgRegion::Local, a.offset, a.bytes, a.cpu_visible};
  return XeHpgStatus::Ok;
}

void XeHpgObjects::set_purgeable(uint64_t token, bool purgeable) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object> o = find(token);
  if (o) o->purgeable = purgeable;
}

bool XeHpgObjects::purge(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object> o = find(token);
  if (!o || !o->purgeable || !o->resident) return false;
  if (o->local.bytes != 0) (void)local_->release(o->local.offset);
  o->local = LocalAllocation{};
  o->system.release();
  o->saved_ccs.release();
  o->resident = false;
  o->evicted = false;
  o->purged = true;
  o->backing = XeHpgBacking{};
  return true;
}

bool XeHpgObjects::purged(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Object> o = find(token);
  return o && o->purged;
}

uint64_t XeHpgObjects::local_free_bytes() const {
  kernel::ScopedMutex guard(mutex_);
  return local_ ? local_->free_bytes() : 0;
}

XeHpgStatus XeHpgObjects::wait(const SharedPointer<intel_mem::IntelMemDmaFence>& fence) {
  const uint64_t start = time_.now_us();
  while (!fence->signaled()) {
    scheduler_.process();
    if (fence->signaled()) break;
    if (time_.now_us() - start > kMigrateTimeoutUs) [[unlikely]] return XeHpgStatus::Timeout;
    time_.delay_us(10);
  }
  return fence->failed() ? XeHpgStatus::Invalid : XeHpgStatus::Ok;
}

// 9.7: one operation over [local_offset, local_offset + bytes) of local memory in segments of kSegmentBytes, one migrate job each.
//  Clear: XY_FAST_COLOR_BLT of zeros, then the CCS cleared from the zeroed CCS bytes;
//  Evict: XY_FAST_COPY_BLT to `system`, then the CCS saved into `ccs`;
//  Restore: XY_FAST_COPY_BLT from `system`, then the CCS restored from `ccs`.
// The system buffers of a segment are mapped into the window of the migrate address space for the job, and unmapped after it.
XeHpgStatus XeHpgObjects::run_copy(CopyKind kind, uint64_t local_offset, uint64_t bytes, const driver::DmaBuffer* system,
                                   const driver::DmaBuffer* ccs) {
  if (!migrate_vm_ || migrate_context_ == 0) [[unlikely]] return XeHpgStatus::NotReady;
  if (bytes == 0 || bytes % XeHpgLocalMemory::kPage != 0 || local_offset > local_bytes_ || bytes > local_bytes_ - local_offset) [[unlikely]]
    return XeHpgStatus::BadArgument;
  const XeHpgIdentity& identity = device_.identity();
  const uint8_t mocs = facts(identity.family()).uncached_mocs;
  const bool needs_system = kind != CopyKind::Clear;
  if (needs_system && (!system || !ccs || system->view().size() < bytes || ccs->view().size() < ccs_bytes(bytes))) [[unlikely]]
    return XeHpgStatus::BadArgument;
  ArrayView<uint32_t> words;
  if (!migrate_batch_.view().try_cast<uint32_t>(&words)) [[unlikely]] return XeHpgStatus::Invalid;

  for (uint64_t done = 0; done < bytes; done += kSegmentBytes) {
    const uint64_t segment = bytes - done < kSegmentBytes ? bytes - done : kSegmentBytes;
    const uint64_t main = kIdentityBase + local_offset + done;
    const uint64_t window_main = kMigrateWindowVa;
    const uint64_t window_ccs = kMigrateWindowVa + round_up(kSegmentBytes, XeHpgLocalMemory::kPage);
    intel_mem::PpgttMapping m;
    m.cache = intel_mem::CacheLevel::Uncached;
    const uint64_t ccs_window_bytes = round_up(ccs_bytes(segment), kSystemPage);
    bool main_mapped = false, ccs_mapped = false;
    auto unmap_window = [&] {
      if (main_mapped) (void)migrate_vm_->unmap(window_main, segment);
      if (ccs_mapped) (void)migrate_vm_->unmap(window_ccs, ccs_window_bytes);
    };
    if (needs_system) {
      intel_mem::MemStatus ms = migrate_vm_->map(window_main, system->bus() + done, segment, m);
      main_mapped = ms == intel_mem::MemStatus::Ok;
      if (main_mapped) {
        ms = migrate_vm_->map(window_ccs, ccs->bus() + done / kCcsBlockBytes, ccs_window_bytes, m);
        ccs_mapped = ms == intel_mem::MemStatus::Ok;
      }
      if (ms != intel_mem::MemStatus::Ok) [[unlikely]] {
        unmap_window();
        return from_mem_status(ms);
      }
    }
    intel_mem::IntelMemCommandWriter w(words);
    XeHpgStatus st = XeHpgStatus::Ok;
    // The main surface, as rows of kRowBytes.
    const uint64_t rows = segment / kRowBytes;
    if (kind == CopyKind::Clear) {
      FastColorFill fill;
      fill.address = main;
      fill.pitch = kRowBytes;
      fill.depth = FastColorDepth::Bpp32;
      fill.mocs = mocs;
      fill.x2 = static_cast<int16_t>(kRowPixels);
      fill.y2 = static_cast<int16_t>(rows);
      st = emit_fast_color(w, fill);
    } else {
      FastCopy copy;
      FastCopySurface local_surface, system_surface;
      local_surface.address = main;
      local_surface.pitch = kRowBytes;
      system_surface.address = window_main;
      system_surface.pitch = kRowBytes;
      system_surface.system_memory = true;
      copy.source = kind == CopyKind::Evict ? local_surface : system_surface;
      copy.destination = kind == CopyKind::Evict ? system_surface : local_surface;
      copy.width = kRowPixels;
      copy.height = static_cast<uint16_t>(rows);
      copy.depth = FastCopyDepth::Bpp32;
      st = emit_fast_copy(w, copy);
    }
    // The CCS, in requests of at most kCcsChunkBytes.
    const uint64_t requests = ccs_request_count(segment);
    for (uint64_t i = 0; st == XeHpgStatus::Ok && i < requests; ++i) {
      uint64_t offset = 0, chunk = 0;
      if (!ccs_request_range(segment, i, &offset, &chunk)) [[unlikely]] {
        st = XeHpgStatus::Invalid;
        break;
      }
      CcsRequest r;
      r.main_address = main + offset;
      r.main_bytes = chunk;
      r.mocs = mocs;
      if (kind == CopyKind::Clear) {
        r.operation = CcsOperation::Clear;
        r.other_address = kMigrateZeroVa;
      } else {
        r.operation = kind == CopyKind::Evict ? CcsOperation::Save : CcsOperation::Restore;
        r.other_address = window_ccs + offset / kCcsBlockBytes;
      }
      st = emit_ccs_request(identity, w, r);
    }
    if (st == XeHpgStatus::Ok && !w.emit(kMiBatchBufferEnd)) [[unlikely]] st = XeHpgStatus::NoSpace;
    SharedPointer<intel_mem::IntelMemDmaFence> fence;
    if (st == XeHpgStatus::Ok) {
      migrate_batch_.clean();
      XeHpgJobDesc job;
      job.batch = kMigrateBatchVa;
      job.tlb_invalidate = true;   // the window changed
      st = scheduler_.submit(migrate_context_, job, &fence);
      if (st == XeHpgStatus::Ok) {
        __atomic_fetch_add(&migrate_jobs_, 1u, __ATOMIC_RELAXED);
        st = wait(fence);
      }
    }
    unmap_window();
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
