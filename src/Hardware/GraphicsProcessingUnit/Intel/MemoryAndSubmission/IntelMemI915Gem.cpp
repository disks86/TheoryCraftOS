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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Gem.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_mem {

namespace u = uapi_i915;

namespace {

constexpr uint64_t kMaxLfsFileSize = 0x7fffffffffffffffull;   // a shmem file's largest size (MAX_LFS_FILESIZE)
constexpr uint64_t kMaxTtmPages = 0x7fffffff;                 // a TTM buffer's largest page count (INT_MAX)
constexpr uint64_t kCopyChunk = 4096;                         // PREAD / PWRITE bounce buffer

constexpr bool is_proxy(I915ObjectKind kind) { return kind == I915ObjectKind::Userptr || kind == I915ObjectKind::Imported; }
constexpr bool tiled(const IntelMemI915Object& o) { return o.tiling != Tiling::None; }

// GEM_BUSY's encoding (IoctlSemantics 1.6): bit 16 + class for a reader; class + 1 in bits 15:0 (and the reader bit) for a writer.
// An engine class the interface does not know reads as every reader bit, and as all ones for a writer.
constexpr uint32_t busy_read_flag(uint16_t engine_class) {
  return engine_class >= 16 ? 0xffff0000u : 0x10000u << engine_class;
}
constexpr uint32_t busy_write_id(uint16_t engine_class) {
  return engine_class >= 16 ? 0xffffffffu : (uint32_t{engine_class} + 1u) | busy_read_flag(engine_class);
}

uint32_t busy_bits(const IntelMemDmaFence& fence, bool write) {
  if (fence.kind() == IntelMemDmaFence::Kind::Array) {
    // Looked into only when every member is a composite request of this driver; otherwise the array counts as idle.
    uint32_t busy = 0;
    for (const SharedPointer<IntelMemDmaFence>& member : fence.members()) {
      if (!member || !member->is_i915() || !member->composite()) return 0;
      if (!member->signaled()) busy |= write ? busy_write_id(member->engine_class()) : busy_read_flag(member->engine_class());
    }
    return busy;
  }
  if (!fence.is_i915() || fence.signaled()) return 0;
  return write ? busy_write_id(fence.engine_class()) : busy_read_flag(fence.engine_class());
}

}  // namespace

uint32_t i915_max_pat_index(const IntelMemDevice& device) {
  if (device.graphics_version >= 1270 && device.graphics_version < 2000) return 4;
  if (device.graphics_version >= 800) return 7;
  return 0;
}

bool i915_swizzle_quirk(const SwizzleModes& s) {
  const auto bad = [](Swizzle m) { return m == Swizzle::Unknown || m == Swizzle::Bit9_17 || m == Swizzle::Bit9_10_17; };
  return bad(s.x) || bad(s.y);
}

// ---------------------------------------------------------------- objects

IntelMemI915Object::IntelMemI915Object(IntelMemI915Gem& gem, allocators::IAllocator& allocator)
    : gem_(gem), fences_(allocator), files_(allocator), mmap_allowed_(allocator) {}

IntelMemI915Object::~IntelMemI915Object() { gem_.object_destroyed(*this); }

// ---------------------------------------------------------------- the device

IntelMemI915Gem::IntelMemI915Gem(const I915DeviceFacts& facts, const I915GemConfig& config, IIntelMemI915GemBackend& backend,
                                 IIntelMemFenceWaiter& waiter, allocators::IAllocator& allocator)
    : facts_(facts), config_(config), backend_(backend), waiter_(waiter), allocator_(allocator), objects_(allocator), nodes_(allocator) {}

IntelMemI915Gem::~IntelMemI915Gem() = default;

bool IntelMemI915Gem::discrete() const { return platform_info(facts_.device.platform).discrete; }

uint64_t IntelMemI915Gem::object_count() {
  kernel::ScopedMutex lock(mutex_);
  return objects_.count();
}

void IntelMemI915Gem::object_destroyed(IntelMemI915Object& object) {
  if (observer_ && object.registered_) observer_->object_released(object);
  kernel::ScopedMutex lock(mutex_);
  remove_mmap_nodes_locked(object);
  if (object.has_pages) put_pages_locked(object, true);
  if (object.initialized_) backend_.release_object(object);
  if (object.registered_) (void)objects_.remove(object.id);
}

void IntelMemI915Gem::set_cache_coherency(IntelMemI915Object& object, I915CacheLevel level) {
  object.cache_level = level;
  if (level != I915CacheLevel::None) {
    object.cache_coherent = kI915CoherentForRead | kI915CoherentForWrite;
  } else {
    object.cache_coherent = facts_.has_llc ? kI915CoherentForRead : 0;
  }
  object.cache_dirty = !(object.cache_coherent & kI915CoherentForWrite) && !discrete();
}

void IntelMemI915Gem::prune_fences_locked(IntelMemI915Object& object) {
  for (uint64_t i = object.fences_.count(); i-- > 0;) {
    if (object.fences_[i].fence->signaled()) (void)object.fences_.remove_at(i);
  }
}

bool IntelMemI915Gem::add_fence(IntelMemI915Object& object, const SharedPointer<IntelMemDmaFence>& fence, bool write) {
  if (!fence) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  prune_fences_locked(object);
  IntelMemI915Object::Activity activity;
  activity.fence = fence;
  activity.write = write;
  return object.fences_.push_back(static_cast<IntelMemI915Object::Activity&&>(activity));
}

bool IntelMemI915Gem::pending_fences(IntelMemI915Object& object, bool all, List<SharedPointer<IntelMemDmaFence>>* out) {
  kernel::ScopedMutex lock(mutex_);
  prune_fences_locked(object);
  for (const IntelMemI915Object::Activity& a : object.fences_) {
    if (!(all || a.write)) continue;
    if (!out->push_back(a.fence)) [[unlikely]] return false;
  }
  return true;
}

bool IntelMemI915Gem::prepare_for_gpu(IntelMemI915Object& object) {
  kernel::ScopedMutex lock(mutex_);
  flush_write_domain_locked(object, ~kI915GpuDomains);
  // (cache_dirty & ~cache_coherent: dirty lines the GPU would not snoop on a read)
  if (!object.cache_dirty || (object.cache_coherent & kI915CoherentForRead)) return false;
  clflush_locked(object, true);
  return true;
}

bool IntelMemI915Gem::move_to_active(IntelMemI915Object& object, const SharedPointer<IntelMemDmaFence>& fence, bool write) {
  if (!fence) [[unlikely]] return false;
  if (!add_fence(object, fence, write)) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  if (write) {
    object.write_domain = u::kI915GemDomainRender;
    object.read_domains = 0;
    object.pages_dirty = true;
  }
  object.read_domains |= kI915GpuDomains;
  return true;
}

int32_t IntelMemI915Gem::read_kernel(IntelMemI915Object& object, uint64_t offset, ByteView out) {
  if (offset > object.size || out.size() > object.size - offset) [[unlikely]] return -err::kInval;
  {
    kernel::ScopedMutex lock(mutex_);
    if (!object.has_pages) [[unlikely]] return -err::kFault;
  }
  return backend_.read_object(object, offset, out);
}

int32_t IntelMemI915Gem::write_kernel(IntelMemI915Object& object, uint64_t offset, ConstByteView in) {
  if (offset > object.size || in.size() > object.size - offset) [[unlikely]] return -err::kInval;
  {
    kernel::ScopedMutex lock(mutex_);
    if (!object.has_pages) [[unlikely]] return -err::kFault;
  }
  const int32_t written = backend_.write_object(object, offset, in);
  if (written != 0) [[unlikely]] return written;
  kernel::ScopedMutex lock(mutex_);
  object.pages_dirty = true;
  if (!(object.cache_coherent & kI915CoherentForWrite) && !discrete()) object.cache_dirty = true;
  return 0;
}

bool IntelMemI915Gem::reserve_fences(IntelMemI915Object& object, uint32_t count) {
  kernel::ScopedMutex lock(mutex_);
  prune_fences_locked(object);
  return object.fences_.reserve(object.fences_.count() + count);
}

int32_t IntelMemI915Gem::wait_object(IntelMemI915Object& object, bool all, uint64_t timeout_ns) {
  List<SharedPointer<IntelMemDmaFence>> fences(allocator_);
  if (!pending_fences(object, all, &fences)) [[unlikely]] return -err::kNoMem;
  if (fences.count() == 0) return 0;
  const bool forever = timeout_ns == IIntelMemFenceWaiter::kForeverNs;
  const uint64_t start = waiter_.now_ns();
  for (const SharedPointer<IntelMemDmaFence>& fence : fences) {
    uint64_t left = IIntelMemFenceWaiter::kForeverNs;
    if (!forever) {
      const uint64_t spent = waiter_.now_ns() - start;
      left = spent >= timeout_ns ? 0 : timeout_ns - spent;
    }
    if (left == 0) {
      if (!fence->signaled()) return -err::kTime;   // (a poll that finds work pending: part of normal operation)
      continue;
    }
    switch (waiter_.wait(*fence, left)) {
      case IIntelMemFenceWaiter::Result::Signaled: break;
      case IIntelMemFenceWaiter::Result::TimedOut: return -err::kTime;
      case IIntelMemFenceWaiter::Result::Interrupted: return -err::kRestartSys;
    }
  }
  return 0;
}

int32_t IntelMemI915Gem::pin_pages_locked(IntelMemI915Object& object) {
  if (!object.has_pages) {
    // A purgeable object's pages are not brought back: they may be gone.
    if (object.madv != I915Madvise::WillNeed) [[unlikely]] return -err::kFault;
    const int32_t got = backend_.get_pages(object);
    if (got != 0) [[unlikely]] return got;
    object.has_pages = true;
    update_quirk_locked(object);
  }
  ++object.pages_pins;
  return 0;
}

int32_t IntelMemI915Gem::pin_pages(IntelMemI915Object& object) {
  kernel::ScopedMutex lock(mutex_);
  return pin_pages_locked(object);
}

void IntelMemI915Gem::unpin_pages(IntelMemI915Object& object) {
  kernel::ScopedMutex lock(mutex_);
  if (object.pages_pins != 0) --object.pages_pins;
}

void IntelMemI915Gem::unpin_pages_id(uint64_t id) {
  kernel::ScopedMutex lock(mutex_);
  IntelMemI915Object** found = objects_.find(id);
  if (found == nullptr) return;
  if ((*found)->pages_pins != 0) --(*found)->pages_pins;
}

void IntelMemI915Gem::put_pages_locked(IntelMemI915Object& object, bool discard) {
  if (!object.has_pages) return;
  backend_.put_pages(object, discard);
  object.has_pages = false;
  object.pages_dirty = false;
  if (object.quirk_pinned) {
    object.quirk_pinned = false;
    if (object.pages_pins != 0) --object.pages_pins;
  }
}

// Shmem and TTM objects lose their contents for good; proxies have nothing to truncate (their storage is not theirs).
void IntelMemI915Gem::truncate_locked(IntelMemI915Object& object) {
  if (is_proxy(object.kind)) return;
  put_pages_locked(object, true);
  object.madv = I915Madvise::Purged;
}

// The swizzle quirk (9.4): a tiled WILLNEED object with pages keeps them pinned where they are.
void IntelMemI915Gem::update_quirk_locked(IntelMemI915Object& object) {
  const bool want = object.has_pages && tiled(object) && object.madv == I915Madvise::WillNeed && i915_swizzle_quirk(config_.swizzle);
  if (want == object.quirk_pinned) return;
  object.quirk_pinned = want;
  if (want) {
    ++object.pages_pins;
  } else if (object.pages_pins != 0) {
    --object.pages_pins;
  }
}

void IntelMemI915Gem::set_framebuffer(IntelMemI915Object& object, bool used) {
  kernel::ScopedMutex lock(mutex_);
  if (used) {
    ++object.framebuffer_refs;
  } else if (object.framebuffer_refs != 0) {
    --object.framebuffer_refs;
  }
}

uint64_t IntelMemI915Gem::shrink() {
  kernel::ScopedMutex lock(mutex_);
  uint64_t freed = 0;
  for (auto& entry : objects_) {
    IntelMemI915Object& object = *entry.value;
    if (!object.has_pages || object.madv != I915Madvise::DontNeed) continue;
    prune_fences_locked(object);
    if (object.fences_.count() != 0) continue;   // still in use by the GPU
    // Bindings in the GPU's address spaces hold pins: idle ones are dropped (the reference unbinds idle VMAs before it purges).
    if (object.pages_pins != 0 && observer_ != nullptr) {
      const uint32_t released = observer_->release_idle_bindings(object);
      object.pages_pins -= released < object.pages_pins ? released : object.pages_pins;
    }
    if (object.pages_pins != 0) continue;
    truncate_locked(object);
    if (object.madv == I915Madvise::Purged) freed += object.size;
  }
  return freed;
}

void IntelMemI915Gem::clflush_locked(IntelMemI915Object& object, bool force) {
  // Imported objects have no CPU pages of ours; discrete parts keep CPU and GPU coherent.
  if (object.kind == I915ObjectKind::Imported || discrete()) {
    object.cache_dirty = false;
    return;
  }
  if (!force && (object.cache_coherent & kI915CoherentForRead)) return;
  if (object.has_pages) backend_.clflush(object);
  object.cache_dirty = false;
}

void IntelMemI915Gem::flush_write_domain_locked(IntelMemI915Object& object, uint32_t flush_domains) {
  if (!(object.write_domain & flush_domains)) return;
  switch (object.write_domain) {
    case u::kI915GemDomainGtt: backend_.flush_ggtt_writes(); break;
    case u::kI915GemDomainWc: __atomic_thread_fence(__ATOMIC_SEQ_CST); break;   // (wmb)
    case u::kI915GemDomainCpu: clflush_locked(object, false); break;
    case u::kI915GemDomainRender:
      // A GPU write left in a cached level needs the CPU cache invalidated before the CPU reads.
      if (!discrete() && object.cache_level != I915CacheLevel::None && object.cache_level != I915CacheLevel::Wt) object.cache_dirty = true;
      break;
    default: break;
  }
  object.write_domain = 0;
}

// ---------------------------------------------------------------- mmap offsets

uint64_t IntelMemI915Gem::find_node_locked(uint64_t page) const {
  uint64_t low = 0, high = nodes_.count();
  while (low < high) {
    const uint64_t mid = low + (high - low) / 2;
    const MmapNode& n = nodes_[mid];
    if (page < n.start_page) {
      high = mid;
    } else if (page - n.start_page >= n.pages) {
      low = mid + 1;
    } else {
      return mid;
    }
  }
  return nodes_.count();
}

int32_t IntelMemI915Gem::assign_mmap_locked(IntelMemI915Object& object, I915MmapType type, const void* file, uint64_t* offset) {
  const uint32_t t = static_cast<uint32_t>(type);
  if (object.mmap_page_[t] == 0) {
    const uint64_t pages = object.size / kI915PageSize;
    // First fit in the offset space, in address order.
    uint64_t start = kI915MmapOffsetStartPage;
    uint64_t index = 0;
    for (; index < nodes_.count(); ++index) {
      const MmapNode& n = nodes_[index];
      if (n.start_page - start >= pages) break;
      start = n.start_page + n.pages;
    }
    if (start - kI915MmapOffsetStartPage > kI915MmapOffsetPages - pages) [[unlikely]] return -err::kNoSpc;
    MmapNode node;
    node.start_page = start;
    node.pages = pages;
    node.object = &object;
    node.type = static_cast<uint8_t>(t);
    if (!nodes_.insert(index, node)) [[unlikely]] return -err::kNoMem;
    object.mmap_page_[t] = start;
  }
  if (type != I915MmapType::Fixed) {
    bool allowed = false;
    for (const IntelMemI915Object::MmapAllow& a : object.mmap_allowed_) allowed = allowed || (a.file == file && a.type == t);
    IntelMemI915Object::MmapAllow allow;
    allow.file = file;
    allow.type = static_cast<uint8_t>(t);
    if (!allowed && !object.mmap_allowed_.push_back(allow)) [[unlikely]] return -err::kNoMem;
  }
  *offset = object.mmap_page_[t] * kI915PageSize;
  return 0;
}

void IntelMemI915Gem::remove_mmap_nodes_locked(IntelMemI915Object& object) {
  for (uint32_t t = 0; t < kI915MmapTypes; ++t) {
    if (object.mmap_page_[t] == 0) continue;
    const uint64_t index = find_node_locked(object.mmap_page_[t]);
    if (index < nodes_.count()) (void)nodes_.remove_at(index);
    object.mmap_page_[t] = 0;
  }
  object.mmap_allowed_.clear();
}

void IntelMemI915Gem::file_handle_added_locked(IntelMemI915Object& object, const void* file, uint32_t handle) {
  for (IntelMemI915Object::FileRef& ref : object.files_) {
    if (ref.file == file) {
      ++ref.handles;
      return;
    }
  }
  IntelMemI915Object::FileRef ref;
  ref.file = file;
  ref.handles = 1;
  ref.handle = handle;
  (void)object.files_.push_back(ref);   // (room reserved by the caller before the handle was made)
}

bool IntelMemI915Gem::file_handle_removed_locked(IntelMemI915Object& object, const void* file, uint32_t handle) {
  // Closing any handle revokes the offsets this file was given (the reference's i915_gem_close_object).
  for (uint64_t i = object.mmap_allowed_.count(); i-- > 0;) {
    if (object.mmap_allowed_[i].file == file) (void)object.mmap_allowed_.remove_at(i);
  }
  for (uint64_t i = 0; i < object.files_.count(); ++i) {
    IntelMemI915Object::FileRef& ref = object.files_[i];
    if (ref.file != file) continue;
    if (--ref.handles == 0) {
      (void)object.files_.remove_at(i);
      return false;
    }
    return ref.handle == handle;
  }
  return false;
}

int32_t IntelMemI915Gem::make_imported(uint64_t size, uint64_t token, SharedPointer<IntelMemI915Object>* out) {
  if (size == 0 || size % kI915PageSize != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemI915Object> object = SharedPointer<IntelMemI915Object>::make(allocator_, *this, allocator_);
  if (!object) [[unlikely]] return -err::kNoMem;
  object->size = size;
  object->kind = I915ObjectKind::Imported;
  object->backend_token = token;
  object->placements[0] = kI915ImplicitSystem;
  object->placement_count = 1;
  object->read_domains = u::kI915GemDomainGtt;
  set_cache_coherency(*object, I915CacheLevel::None);
  object->cache_dirty = false;
  object->initialized_ = true;   // the attachment is released with the object
  {
    kernel::ScopedMutex lock(mutex_);
    object->id = next_id_++;
    if (!objects_.put(object->id, object.get())) [[unlikely]] return -err::kNoMem;
    object->registered_ = true;
  }
  *out = object;
  return 0;
}

int32_t IntelMemI915Gem::make_internal(uint64_t size, bool read_only, SharedPointer<IntelMemI915Object>* out) {
  if (size == 0 || size > ~uint64_t{0} - (kI915PageSize - 1)) [[unlikely]] return -err::kInval;
  size = (size + kI915PageSize - 1) & ~(kI915PageSize - 1);
  // System memory: the facts' system region, or the implicit one of a part that lists none.
  uint8_t system = kI915ImplicitSystem;
  for (uint32_t i = 0; i < facts_.region_count; ++i) {
    if (facts_.regions[i].memory_class == 0) {
      system = static_cast<uint8_t>(i);
      break;
    }
  }
  SharedPointer<IntelMemI915Object> object = SharedPointer<IntelMemI915Object>::make(allocator_, *this, allocator_);
  if (!object) [[unlikely]] return -err::kNoMem;
  object->size = size;
  object->kind = discrete() ? I915ObjectKind::Ttm : I915ObjectKind::Shmem;
  object->placements[0] = system;
  object->placement_count = 1;
  object->read_only = read_only;
  object->read_domains = u::kI915GemDomainCpu;
  object->write_domain = u::kI915GemDomainCpu;
  set_cache_coherency(*object, facts_.has_llc ? I915CacheLevel::Llc : I915CacheLevel::None);
  {
    kernel::ScopedMutex lock(mutex_);
    const int32_t made = backend_.init_object(*object);
    if (made != 0) [[unlikely]] return made;   // (the object is freed after the lock is let go)
    object->initialized_ = true;
    object->id = next_id_++;
    if (!objects_.put(object->id, object.get())) [[unlikely]] return -err::kNoMem;
    object->registered_ = true;
  }
  *out = object;
  return 0;
}

int32_t IntelMemI915Gem::invalidate_userptr(IntelMemI915Object& object) {
  if (object.kind != I915ObjectKind::Userptr) [[unlikely]] return 0;
  const int32_t waited = wait_object(object, true, IIntelMemFenceWaiter::kForeverNs);
  if (waited != 0) [[unlikely]] return waited;
  kernel::ScopedMutex lock(mutex_);
  if (object.pages_pins == 0) put_pages_locked(object, false);
  return 0;
}

// ---------------------------------------------------------------- files

IntelMemI915GemFile::IntelMemI915GemFile(IntelMemI915Gem& gem, allocators::IAllocator& allocator)
    : gem_(gem), allocator_(allocator), handles_(allocator) {}

IntelMemI915GemFile::~IntelMemI915GemFile() {
  List<SharedPointer<IntelMemI915Object>> dropped(allocator_);
  {
    kernel::ScopedMutex lock(mutex_);
    for (auto& entry : handles_) {
      {
        kernel::ScopedMutex glock(gem_.mutex_);
        (void)gem_.file_handle_removed_locked(*entry.value, this, entry.key);
      }
      if (!dropped.push_back(entry.value)) entry.value.reset();   // (out of memory: dropped right here, before the table goes)
    }
    handles_.clear();
  }
  // `dropped` frees the objects here, with no lock held.
}

uint32_t IntelMemI915GemFile::handle_count() {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(handles_.count());
}

int32_t IntelMemI915GemFile::lookup(uint32_t handle, SharedPointer<IntelMemI915Object>* out) {
  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemI915Object>* found = handles_.find(handle);
  if (!found) return -err::kNoEnt;
  *out = *found;
  return 0;
}

int32_t IntelMemI915GemFile::mmap_lookup(uint64_t offset, uint64_t size, bool writable, SharedPointer<IntelMemI915Object>* out,
                                         I915MmapType* type, uint64_t* object_offset) {
  if (offset % kI915PageSize != 0 || size == 0) [[unlikely]] return -err::kInval;
  const uint64_t page = offset / kI915PageSize;
  const uint64_t pages = size / kI915PageSize + (size % kI915PageSize != 0);
  SharedPointer<IntelMemI915Object> found;
  {
    kernel::ScopedMutex lock(mutex_);
    kernel::ScopedMutex glock(gem_.mutex_);
    const uint64_t index = gem_.find_node_locked(page);
    if (index == gem_.nodes_.count()) [[unlikely]] return -err::kInval;
    const IntelMemI915Gem::MmapNode& node = gem_.nodes_[index];
    if (pages > node.pages - (page - node.start_page)) [[unlikely]] return -err::kInval;
    IntelMemI915Object& object = *node.object;
    bool allowed = node.type == static_cast<uint8_t>(I915MmapType::Fixed);   // FIXED: any file holding a handle
    for (const IntelMemI915Object::MmapAllow& a : object.mmap_allowed_) allowed = allowed || (a.file == this && a.type == node.type);
    const IntelMemI915Object::FileRef* mine = nullptr;
    for (const IntelMemI915Object::FileRef& ref : object.files_) mine = ref.file == this ? &ref : mine;
    if (!allowed || !mine) [[unlikely]] return -err::kAccess;
    if (writable && object.read_only) [[unlikely]] return -err::kInval;
    const SharedPointer<IntelMemI915Object>* held = handles_.find(mine->handle);
    if (!held || held->get() != &object) [[unlikely]] return -err::kAccess;
    found = *held;
    *type = static_cast<I915MmapType>(node.type);
    *object_offset = (page - node.start_page) * kI915PageSize;
  }
  *out = found;   // (after the locks: the reference *out held before may be the last one)
  return 0;
}

int32_t IntelMemI915GemFile::add_handle(const SharedPointer<IntelMemI915Object>& object, uint32_t* handle) {
  if (!object) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex lock(mutex_);
  uint32_t id = lowest_free_;
  while (id != 0 && handles_.contains(id)) ++id;
  if (id == 0) [[unlikely]] return -err::kNoSpc;
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    if (!object->files_.reserve(object->files_.count() + 1)) [[unlikely]] return -err::kNoMem;
    if (!handles_.put(id, object)) [[unlikely]] return -err::kNoMem;
    gem_.file_handle_added_locked(*object, this, id);
  }
  lowest_free_ = id + 1;
  *handle = id;
  return 0;
}

int32_t IntelMemI915GemFile::close(uint32_t handle) {
  SharedPointer<IntelMemI915Object> object;
  {
    kernel::ScopedMutex lock(mutex_);
    SharedPointer<IntelMemI915Object>* found = handles_.find(handle);
    if (!found) [[unlikely]] return -err::kNoEnt;
    object = *found;
    (void)handles_.remove(handle);
    if (handle < lowest_free_) lowest_free_ = handle;
    kernel::ScopedMutex glock(gem_.mutex_);
    if (gem_.file_handle_removed_locked(*object, this, handle)) {
      // Another handle of this file names the object: record that one.
      for (auto& entry : handles_) {
        if (entry.value.get() != object.get()) continue;
        for (IntelMemI915Object::FileRef& ref : object->files_) ref.handle = ref.file == this ? entry.key : ref.handle;
        break;
      }
    }
  }
  return 0;   // the last reference may go here, with no lock held
}

// ---------------------------------------------------------------- GEM_CREATE

int32_t IntelMemI915GemFile::create_object(uint64_t size, const uint8_t* placements, uint32_t count, bool gpu_only, bool protected_content,
                                           bool pat_set, uint32_t pat_index, uint64_t* size_out, uint32_t* handle) {
  const I915DeviceFacts& facts = gem_.facts();
  // The size is rounded up to the largest minimum page among the placements.
  uint64_t page = kI915PageSize;
  bool system_first = true;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t p = placements[i];
    const bool local = p != kI915ImplicitSystem && facts.regions[p].memory_class == 1;
    const uint64_t min_page = local ? uint64_t{gem_.config().lmem_min_page} : kI915PageSize;
    page = min_page > page ? min_page : page;
    if (i == 0) system_first = !local;
  }
  if (size > ~uint64_t{0} - (page - 1)) [[unlikely]] return -err::kInval;   // (rounds to 0)
  size = (size + page - 1) & ~(page - 1);
  if (size == 0) [[unlikely]] return -err::kInval;
  const I915ObjectKind kind = gem_.discrete() ? I915ObjectKind::Ttm : I915ObjectKind::Shmem;
  if (kind == I915ObjectKind::Shmem && size > kMaxLfsFileSize) [[unlikely]] return -err::kTooBig;
  if (kind == I915ObjectKind::Ttm && size / kI915PageSize > kMaxTtmPages) [[unlikely]] return -err::kTooBig;

  SharedPointer<IntelMemI915Object> object = SharedPointer<IntelMemI915Object>::make(allocator_, gem_, allocator_);
  if (!object) [[unlikely]] return -err::kNoMem;
  object->size = size;
  object->kind = kind;
  for (uint32_t i = 0; i < count; ++i) object->placements[i] = placements[i];
  object->placement_count = static_cast<uint8_t>(count);
  object->gpu_only = gpu_only;
  object->protected_content = protected_content;
  object->pat_set_by_user = pat_set;
  object->pat_index = static_cast<uint8_t>(pat_index);
  if (kind == I915ObjectKind::Shmem) {
    object->read_domains = u::kI915GemDomainCpu;
    object->write_domain = u::kI915GemDomainCpu;
    gem_.set_cache_coherency(*object, facts.has_llc ? I915CacheLevel::Llc : I915CacheLevel::None);
  } else {
    object->read_domains = u::kI915GemDomainWc | u::kI915GemDomainGtt;
    gem_.set_cache_coherency(*object, system_first ? I915CacheLevel::Llc : I915CacheLevel::None);
  }
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    const int32_t made = gem_.backend_.init_object(*object);
    if (made != 0) [[unlikely]] return made;   // (the object is freed after the lock is let go)
    object->initialized_ = true;
    object->id = gem_.next_id_++;
    if (!gem_.objects_.put(object->id, object.get())) [[unlikely]] return -err::kNoMem;
    object->registered_ = true;
  }
  const int32_t added = add_handle(object, handle);
  if (added != 0) [[unlikely]] return added;
  *size_out = size;
  return 0;
}

int32_t IntelMemI915GemFile::create(u::I915GemCreate* arg) {
  // System memory: the facts' system region, or the implicit one of a part that lists none.
  uint8_t system = kI915ImplicitSystem;
  const I915DeviceFacts& facts = gem_.facts();
  for (uint32_t i = 0; i < facts.region_count; ++i) {
    if (facts.regions[i].memory_class == 0 && !facts.regions[i].kernel_private) {
      system = static_cast<uint8_t>(i);
      break;
    }
  }
  uint64_t size = 0;
  uint32_t handle = 0;
  const int32_t r = create_object(arg->size, &system, 1, false, false, false, 0, &size, &handle);
  if (r != 0) [[unlikely]] return r;
  arg->size = size;
  arg->handle = handle;
  return 0;
}

struct IntelMemI915GemFile::CreateExt {
  uint8_t placements[IntelMemI915Object::kMaxPlacements] = {};
  uint32_t count = 0;
  uint32_t mask = 0;          // bit per placement value (kI915ImplicitSystem as bit 31)
  bool has_system = false;
  bool protected_content = false;
  bool pat_set = false;
  uint32_t pat_index = 0;
};

int32_t IntelMemI915GemFile::create_extension(CreateExt& ext, uint32_t name, uint64_t address, IIntelMemUserMemory& user) {
  const I915DeviceFacts& facts = gem_.facts();
  switch (name) {
    case u::kI915GemCreateExtMemoryRegions: {
      u::I915GemCreateExtMemoryRegions in{};
      if (!user_read(user, address, &in)) [[unlikely]] return -err::kFault;
      // (all three are checked before failing, as the reference does)
      const bool bad = in.pad != 0 || in.num_regions == 0 || in.num_regions > kI915RegionIds;
      if (bad) [[unlikely]] return -err::kInval;
      uint8_t placements[IntelMemI915Object::kMaxPlacements] = {};
      uint32_t mask = 0;
      bool has_system = false;
      for (uint32_t i = 0; i < in.num_regions; ++i) {
        const uint64_t offset = uint64_t{i} * sizeof(u::I915GemMemoryClassInstance);
        if (in.regions > ~uint64_t{0} - offset) [[unlikely]] return -err::kFault;
        u::I915GemMemoryClassInstance region{};
        if (!user_read(user, in.regions + offset, &region)) [[unlikely]] return -err::kFault;
        uint8_t found = 0xfe;
        for (uint32_t r = 0; r < facts.region_count; ++r) {
          const I915RegionFacts& f = facts.regions[r];
          if (f.memory_class == region.memory_class && f.memory_instance == region.memory_instance && !f.kernel_private) {
            found = static_cast<uint8_t>(r);
            break;
          }
        }
        if (found == 0xfe && facts.region_count == 0 && region.memory_class == 0 && region.memory_instance == 0) found = kI915ImplicitSystem;
        if (found == 0xfe) [[unlikely]] return -err::kInval;
        const uint32_t bit = found == kI915ImplicitSystem ? 1u << 31 : 1u << found;
        if (mask & bit) [[unlikely]] return -err::kInval;   // the same region twice
        mask |= bit;
        placements[i] = found;
        has_system = has_system || found == kI915ImplicitSystem || facts.regions[found].memory_class == 0;
      }
      if (ext.count != 0) [[unlikely]] return -err::kInval;   // the extension given twice
      for (uint32_t i = 0; i < in.num_regions; ++i) ext.placements[i] = placements[i];
      ext.count = in.num_regions;
      ext.mask = mask;
      ext.has_system = has_system;
      return 0;
    }
    case u::kI915GemCreateExtProtectedContent: {
      u::I915GemCreateExtProtectedContent in{};
      if (!user_read(user, address, &in)) [[unlikely]] return -err::kFault;
      if (in.flags != 0) [[unlikely]] return -err::kInval;
      if (!gem_.config().pxp_available) [[unlikely]] return -err::kNoDev;
      ext.protected_content = true;
      return 0;
    }
    case u::kI915GemCreateExtSetPat: {
      if (facts.device.graphics_version < 1270) [[unlikely]] return -err::kNoDev;
      u::I915GemCreateExtSetPat in{};
      if (!user_read(user, address, &in)) [[unlikely]] return -err::kFault;
      if (in.pat_index > i915_max_pat_index(facts.device)) [[unlikely]] return -err::kInval;
      ext.pat_set = true;
      ext.pat_index = in.pat_index;
      return 0;
    }
    default: return -err::kInval;
  }
}

int32_t IntelMemI915GemFile::create_ext(u::I915GemCreateExt* arg, IIntelMemUserMemory& user) {
  if (arg->flags & ~u::kI915GemCreateExtFlagNeedsCpuAccess) [[unlikely]] return -err::kInval;
  CreateExt ext;
  const int32_t walked = walk_i915_extensions(user, arg->extensions, [&](uint32_t name, uint64_t address, const u::I915UserExtension&) {
    return create_extension(ext, name, address, user);
  });
  if (walked != 0) [[unlikely]] return walked;
  if (ext.count == 0) {
    uint8_t system = kI915ImplicitSystem;
    const I915DeviceFacts& facts = gem_.facts();
    for (uint32_t i = 0; i < facts.region_count; ++i) {
      if (facts.regions[i].memory_class == 0 && !facts.regions[i].kernel_private) {
        system = static_cast<uint8_t>(i);
        break;
      }
    }
    ext.placements[0] = system;
    ext.count = 1;
    ext.has_system = true;
  }
  bool gpu_only = false;
  if (arg->flags & u::kI915GemCreateExtFlagNeedsCpuAccess) {
    // The object must be able to spill to system memory when it cannot be placed in the CPU-visible part of local memory.
    if (ext.count == 1) [[unlikely]] return -err::kInval;
    if (!ext.has_system) [[unlikely]] return -err::kInval;
  } else {
    const uint8_t first = ext.placements[0];
    const bool first_system = first == kI915ImplicitSystem || gem_.facts().regions[first].memory_class == 0;
    gpu_only = ext.count > 1 || !first_system;
  }
  uint64_t size = 0;
  uint32_t handle = 0;
  const int32_t r =
      create_object(arg->size, ext.placements, ext.count, gpu_only, ext.protected_content, ext.pat_set, ext.pat_index, &size, &handle);
  if (r != 0) [[unlikely]] return r;
  arg->size = size;
  arg->handle = handle;
  return 0;
}

// ---------------------------------------------------------------- mapping

int32_t IntelMemI915GemFile::mmap(u::I915GemMmap* arg) {
  const I915DeviceFacts& facts = gem_.facts();
  if (gem_.discrete() || facts.device.graphics_version > 1200) [[unlikely]] return -err::kOpNotSupp;
  if (arg->flags & ~uint64_t{u::kI915MmapWc}) [[unlikely]] return -err::kInval;
  const bool wc = (arg->flags & u::kI915MmapWc) != 0;
  if (wc && !gem_.config().cpu_pat) [[unlikely]] return -err::kNoDev;
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg->handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  if (object->kind != I915ObjectKind::Shmem) [[unlikely]] return -err::kNxio;
  if (arg->offset > object->size || arg->size > object->size - arg->offset) [[unlikely]] return -err::kInval;
  uint64_t address = 0;
  const int32_t mapped = gem_.backend_.map_shmem(*object, arg->offset, arg->size, wc, &address);
  if (mapped != 0) [[unlikely]] return mapped;
  arg->addr_ptr = address;
  return 0;
}

int32_t IntelMemI915GemFile::assign_mmap_offset(uint32_t handle, I915MmapType type, uint64_t* offset) {
  SharedPointer<IntelMemI915Object> object;
  if (lookup(handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  kernel::ScopedMutex glock(gem_.mutex_);
  // Userptr objects may never be mapped; objects that bring their own offset (every object of a discrete part) accept only FIXED, and
  // others refuse it; a CPU mapping needs pages the CPU can address (imported dma-bufs have none of ours).
  if (object->kind == I915ObjectKind::Userptr) [[unlikely]] return -err::kNoDev;
  if (object->kind == I915ObjectKind::Ttm) {
    if (type != I915MmapType::Fixed) [[unlikely]] return -err::kNoDev;
  } else if (type == I915MmapType::Fixed) [[unlikely]] {
    return -err::kNoDev;
  }
  if (type != I915MmapType::Gtt && object->kind == I915ObjectKind::Imported) [[unlikely]] return -err::kNoDev;
  return gem_.assign_mmap_locked(*object, type, this, offset);
}

int32_t IntelMemI915GemFile::mmap_offset(u::I915GemMmapOffset* arg, IIntelMemUserMemory& user) {
  // `pad` and the input `offset` are ignored (ABI). No extension is defined: any link fails as an unknown name.
  const int32_t walked = walk_i915_extensions(user, arg->extensions, [](uint32_t, uint64_t, const u::I915UserExtension&) {
    return -err::kInval;
  });
  if (walked != 0) [[unlikely]] return walked;
  I915MmapType type;
  switch (arg->flags) {
    case u::kI915MmapOffsetGtt:
      if (!gem_.config().has_aperture) [[unlikely]] return -err::kNoDev;
      type = I915MmapType::Gtt;
      break;
    case u::kI915MmapOffsetWc:
      if (!gem_.config().cpu_pat) [[unlikely]] return -err::kNoDev;
      type = I915MmapType::Wc;
      break;
    case u::kI915MmapOffsetWb: type = I915MmapType::Wb; break;
    case u::kI915MmapOffsetUc:
      if (!gem_.config().cpu_pat) [[unlikely]] return -err::kNoDev;
      type = I915MmapType::Uc;
      break;
    case u::kI915MmapOffsetFixed: type = I915MmapType::Fixed; break;
    default: return -err::kInval;
  }
  uint64_t offset = 0;
  const int32_t r = assign_mmap_offset(arg->handle, type, &offset);
  if (r != 0) [[unlikely]] return r;
  arg->offset = offset;
  return 0;
}

int32_t IntelMemI915GemFile::mmap_gtt(u::I915GemMmapGtt* arg) {
  // The short form of GEM_MMAP_OFFSET (same ioctl number): flags 0 (GTT), no extensions.
  if (!gem_.config().has_aperture) [[unlikely]] return -err::kNoDev;
  uint64_t offset = 0;
  const int32_t r = assign_mmap_offset(arg->handle, I915MmapType::Gtt, &offset);
  if (r != 0) [[unlikely]] return r;
  arg->offset = offset;
  return 0;
}

// ---------------------------------------------------------------- PREAD / PWRITE

int32_t IntelMemI915GemFile::copy_user(IntelMemI915Object& object, uint64_t offset, uint64_t size, uint64_t user_address,
                                       IIntelMemUserMemory& user, bool to_user) {
  ByteBuffer bounce(allocator_);
  if (!bounce.append_unwritten(size < kCopyChunk ? size : kCopyChunk)) [[unlikely]] return -err::kNoMem;
  const ByteView buffer = bounce.writable_view();
  uint64_t done = 0;
  while (done < size) {
    const uint64_t left = size - done;
    const ByteView chunk = buffer.first(left < buffer.size() ? left : buffer.size());
    if (to_user) {
      const int32_t r = gem_.backend_.read_object(object, offset + done, chunk);
      if (r != 0) [[unlikely]] return r;
      if (!user.write(user_address + done, chunk)) [[unlikely]] return -err::kFault;
    } else {
      if (!user.read(user_address + done, chunk)) [[unlikely]] return -err::kFault;
      const int32_t r = gem_.backend_.write_object(object, offset + done, chunk);
      if (r != 0) [[unlikely]] return r;
    }
    done += chunk.size();
  }
  return 0;
}

int32_t IntelMemI915GemFile::pread(const u::I915GemPread& arg, IIntelMemUserMemory& user) {
  const IntelMemDevice& d = gem_.facts().device;
  if (d.graphics_version >= 1200 && d.platform != Platform::TigerLake) [[unlikely]] return -err::kOpNotSupp;
  if (arg.size == 0) return 0;
  if (!gem_.backend_.user_range_ok(arg.data_ptr, arg.size)) [[unlikely]] return -err::kFault;
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg.handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  if (arg.offset > object->size || arg.size > object->size - arg.offset) [[unlikely]] return -err::kInval;
  const int32_t waited = gem_.wait_object(*object, false, IIntelMemFenceWaiter::kForeverNs);
  if (waited != 0) [[unlikely]] return waited;
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    const int32_t pinned = gem_.pin_pages_locked(*object);
    if (pinned != 0) [[unlikely]] return pinned;
    gem_.flush_write_domain_locked(*object, ~uint32_t{u::kI915GemDomainCpu});
    // Stale CPU cache lines are invalidated first unless the level keeps them coherent or the CPU already owns the data.
    if (!(object->cache_coherent & kI915CoherentForRead) && !(object->read_domains & u::kI915GemDomainCpu)) gem_.clflush_locked(*object, true);
  }
  const int32_t copied = copy_user(*object, arg.offset, arg.size, arg.data_ptr, user, true);
  gem_.unpin_pages(*object);
  return copied;
}

int32_t IntelMemI915GemFile::pwrite(const u::I915GemPwrite& arg, IIntelMemUserMemory& user) {
  const IntelMemDevice& d = gem_.facts().device;
  if (d.graphics_version >= 1200 && d.platform != Platform::TigerLake) [[unlikely]] return -err::kOpNotSupp;
  if (arg.size == 0) return 0;
  if (!gem_.backend_.user_range_ok(arg.data_ptr, arg.size)) [[unlikely]] return -err::kFault;
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg.handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  if (arg.offset > object->size || arg.size > object->size - arg.offset) [[unlikely]] return -err::kInval;
  if (object->read_only) [[unlikely]] return -err::kInval;
  const int32_t waited = gem_.wait_object(*object, true, IIntelMemFenceWaiter::kForeverNs);
  if (waited != 0) [[unlikely]] return waited;
  bool flush_after = false;
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    const int32_t pinned = gem_.pin_pages_locked(*object);
    if (pinned != 0) [[unlikely]] return pinned;
    gem_.flush_write_domain_locked(*object, ~uint32_t{u::kI915GemDomainCpu});
    // Partial cache lines must not write stale data back over the new bytes: invalidate first unless the CPU owns the data.
    if (!object->cache_dirty && !(object->read_domains & u::kI915GemDomainCpu) && !(object->cache_coherent & kI915CoherentForRead)) {
      gem_.clflush_locked(*object, true);
    }
    flush_after = !(object->cache_coherent & kI915CoherentForWrite);
  }
  const int32_t copied = copy_user(*object, arg.offset, arg.size, arg.data_ptr, user, false);
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    object->pages_dirty = true;
    if (flush_after) gem_.clflush_locked(*object, true);
    if (object->pages_pins != 0) --object->pages_pins;
  }
  return copied;
}

// ---------------------------------------------------------------- SET_DOMAIN

int32_t IntelMemI915GemFile::set_domain(const u::I915GemSetDomain& arg) {
  if (gem_.discrete()) [[unlikely]] return -err::kNoDev;
  const uint32_t read = arg.read_domains, write = arg.write_domain;
  if ((read | write) & kI915GpuDomains) [[unlikely]] return -err::kInval;
  // A write domain implies that read domain, and only it.
  if (write != 0 && read != write) [[unlikely]] return -err::kInval;
  if (read == 0) return 0;
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg.handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  int32_t r = gem_.wait_object(*object, write != 0, IIntelMemFenceWaiter::kForeverNs);
  if (r != 0) [[unlikely]] return r;
  if (object->kind == I915ObjectKind::Userptr) {
    // Revalidates the user pages (iris checks userptr objects this way) and waits again; no domain changes.
    r = gem_.pin_pages(*object);
    if (r != 0) [[unlikely]] return r;
    gem_.unpin_pages(*object);
    return gem_.wait_object(*object, write != 0, IIntelMemFenceWaiter::kForeverNs);
  }
  if (object->kind == I915ObjectKind::Imported) [[unlikely]] return -err::kNxio;   // a proxy is outside every cache domain
  for (;;) {
    {
      kernel::ScopedMutex glock(gem_.mutex_);
      // Work submitted since the wait above is waited for again, without the lock.
      gem_.prune_fences_locked(*object);
      bool pending = false;
      for (const IntelMemI915Object::Activity& a : object->fences_) pending = pending || write != 0 || a.write;
      if (!pending) return move_to_domain_locked(*object, read, write);
    }
    r = gem_.wait_object(*object, write != 0, IIntelMemFenceWaiter::kForeverNs);
    if (r != 0) [[unlikely]] return r;
  }
}

int32_t IntelMemI915GemFile::move_to_domain_locked(IntelMemI915Object& o, uint32_t read, uint32_t write) {
  const int32_t r = gem_.pin_pages_locked(o);
  if (r != 0) [[unlikely]] return r;
  // Already in the requested write domain: then it is in that read domain only, and there is nothing to do.
  if (o.write_domain != read) {
    if (read & u::kI915GemDomainWc) {
      gem_.flush_write_domain_locked(o, ~uint32_t{u::kI915GemDomainWc});
      if (!(o.read_domains & u::kI915GemDomainWc)) __atomic_thread_fence(__ATOMIC_SEQ_CST);   // (mb)
      o.read_domains |= u::kI915GemDomainWc;
      if (write) {
        o.read_domains = u::kI915GemDomainWc;
        o.write_domain = u::kI915GemDomainWc;
        o.pages_dirty = true;
      }
    } else if (read & u::kI915GemDomainGtt) {
      gem_.flush_write_domain_locked(o, ~uint32_t{u::kI915GemDomainGtt});
      if (!(o.read_domains & u::kI915GemDomainGtt)) __atomic_thread_fence(__ATOMIC_SEQ_CST);
      o.read_domains |= u::kI915GemDomainGtt;
      if (write) {
        o.read_domains = u::kI915GemDomainGtt;
        o.write_domain = u::kI915GemDomainGtt;
        o.pages_dirty = true;
      }
    } else {
      gem_.flush_write_domain_locked(o, ~uint32_t{u::kI915GemDomainCpu});
      if (!(o.read_domains & u::kI915GemDomainCpu)) {
        gem_.clflush_locked(o, false);
        o.read_domains |= u::kI915GemDomainCpu;
      }
      if (write) {
        // CPU writes: a level that is not write-coherent (or a scanned-out object) needs a flush before the GPU uses the data.
        const bool needs_clflush =
            !o.cache_dirty && !gem_.discrete() && (!(o.cache_coherent & kI915CoherentForWrite) || o.framebuffer_refs != 0);
        o.read_domains = u::kI915GemDomainCpu;
        o.write_domain = u::kI915GemDomainCpu;
        if (needs_clflush) o.cache_dirty = true;
      }
    }
  }
  if (o.pages_pins != 0) --o.pages_pins;
  return 0;
}

// ---------------------------------------------------------------- tiling

int32_t IntelMemI915GemFile::set_tiling(u::I915GemSetTiling* arg) {
  const I915DeviceFacts& facts = gem_.facts();
  const IntelMemDevice& d = facts.device;
  if (facts.fence_count == 0) [[unlikely]] return -err::kOpNotSupp;
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg->handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  if (is_proxy(object->kind)) [[unlikely]] return -err::kNxio;
  // The stride rules (linear always passes).
  if (arg->tiling_mode != u::kI915TilingNone) {
    if (arg->tiling_mode > u::kI915TilingLast) [[unlikely]] return -err::kInval;
    const uint32_t stride = arg->stride;
    if (d.gen() >= 4) {
      if (stride / 128 > max_pitch(d)) [[unlikely]] return -err::kInval;
    } else if (stride > 8192 || stride == 0 || (stride & (stride - 1)) != 0) [[unlikely]] {
      return -err::kInval;
    }
    const uint32_t width = tile_width(d, arg->tiling_mode == u::kI915TilingX ? Tiling::X : Tiling::Y);
    if (stride == 0 || stride % width != 0) [[unlikely]] return -err::kInval;
  }
  uint32_t mode = arg->tiling_mode;
  uint32_t stride = arg->stride;
  uint32_t swizzle = u::kI915Bit6SwizzleNone;
  if (mode == u::kI915TilingNone) {
    stride = 0;
  } else {
    swizzle = static_cast<uint32_t>(mode == u::kI915TilingX ? gem_.config().swizzle.x : gem_.config().swizzle.y);
    // Bit 17 is the kernel's to handle (the pages stay pinned): user space sees the rest.
    if (swizzle == u::kI915Bit6Swizzle917) swizzle = u::kI915Bit6Swizzle9;
    if (swizzle == u::kI915Bit6Swizzle91017) swizzle = u::kI915Bit6Swizzle910;
    if (swizzle == u::kI915Bit6SwizzleUnknown) {   // no software detiling possible: the object stays linear
      mode = u::kI915TilingNone;
      swizzle = u::kI915Bit6SwizzleNone;
      stride = 0;
    }
  }
  const Tiling tiling = mode == u::kI915TilingNone ? Tiling::None : mode == u::kI915TilingX ? Tiling::X : Tiling::Y;
  int32_t r = 0;
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    IntelMemI915Object& o = *object;
    if (o.tiling != tiling || o.stride != stride) {
      if (o.framebuffer_refs != 0) [[unlikely]] {
        r = -err::kBusy;
      } else {
        const Tiling old_tiling = o.tiling;
        const uint32_t old_stride = o.stride;
        o.tiling = tiling;
        o.stride = stride;
        r = gem_.backend_.tiling_changed(o);
        if (r != 0) [[unlikely]] {
          o.tiling = old_tiling;
          o.stride = old_stride;
        } else {
          gem_.update_quirk_locked(o);
        }
      }
    }
    // What the object has now, whatever happened (the reference's ABI).
    arg->tiling_mode = o.tiling == Tiling::None ? u::kI915TilingNone : o.tiling == Tiling::X ? u::kI915TilingX : u::kI915TilingY;
    arg->stride = o.stride;
  }
  arg->swizzle_mode = swizzle;
  return r;
}

int32_t IntelMemI915GemFile::get_tiling(u::I915GemGetTiling* arg) {
  if (gem_.facts().fence_count == 0) [[unlikely]] return -err::kOpNotSupp;
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg->handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  Tiling tiling;
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    tiling = object->tiling;
  }
  const SwizzleModes& s = gem_.config().swizzle;
  uint32_t swizzle = tiling == Tiling::X ? static_cast<uint32_t>(s.x) : tiling == Tiling::Y ? static_cast<uint32_t>(s.y) : 0u;
  arg->tiling_mode = tiling == Tiling::None ? u::kI915TilingNone : tiling == Tiling::X ? u::kI915TilingX : u::kI915TilingY;
  arg->phys_swizzle_mode = i915_swizzle_quirk(s) ? u::kI915Bit6SwizzleUnknown : swizzle;
  if (swizzle == u::kI915Bit6Swizzle917) swizzle = u::kI915Bit6Swizzle9;
  if (swizzle == u::kI915Bit6Swizzle91017) swizzle = u::kI915Bit6Swizzle910;
  arg->swizzle_mode = swizzle;
  return 0;
}

// ---------------------------------------------------------------- caching

int32_t IntelMemI915GemFile::set_caching(const u::I915GemCaching& arg) {
  const I915DeviceFacts& facts = gem_.facts();
  if (gem_.discrete()) [[unlikely]] return -err::kNoDev;
  if (facts.device.graphics_version >= 1270) [[unlikely]] return -err::kOpNotSupp;
  I915CacheLevel level;
  switch (arg.caching) {
    case u::kI915CachingNone: level = I915CacheLevel::None; break;
    case u::kI915CachingCached:
      if (!facts.has_llc && !gem_.config().has_snoop) [[unlikely]] return -err::kNoDev;
      level = I915CacheLevel::Llc;
      break;
    case u::kI915CachingDisplay: level = facts.has_wt ? I915CacheLevel::Wt : I915CacheLevel::None; break;
    default: return -err::kInval;
  }
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg.handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  if (object->pat_set_by_user) [[unlikely]] return -err::kOpNotSupp;
  if (is_proxy(object->kind)) {
    // A proxy's caching is its creator's: only CACHED on a userptr object is accepted (and changes nothing: it is snooped already).
    if (object->kind == I915ObjectKind::Userptr && arg.caching == u::kI915CachingCached) return 0;
    return -err::kNxio;
  }
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    if (object->cache_level == level) return 0;
  }
  const int32_t waited = gem_.wait_object(*object, true, IIntelMemFenceWaiter::kForeverNs);
  if (waited != 0) [[unlikely]] return waited;
  kernel::ScopedMutex glock(gem_.mutex_);
  if (object->cache_level == level) return 0;
  gem_.set_cache_coherency(*object, level);
  object->cache_dirty = true;   // stale lines are invalidated before the next use
  // The bindings take the new level when they are made again.
  return gem_.backend_.cache_level_changed(*object);
}

int32_t IntelMemI915GemFile::get_caching(u::I915GemCaching* arg) {
  if (gem_.discrete()) [[unlikely]] return -err::kNoDev;
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg->handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  if (object->pat_set_by_user) [[unlikely]] return -err::kOpNotSupp;
  I915CacheLevel level;
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    level = object->cache_level;
  }
  arg->caching = level == I915CacheLevel::Llc || level == I915CacheLevel::L3Llc ? u::kI915CachingCached
                 : level == I915CacheLevel::Wt                                  ? u::kI915CachingDisplay
                                                                                : u::kI915CachingNone;
  return 0;
}

// ---------------------------------------------------------------- MADVISE

int32_t IntelMemI915GemFile::madvise(u::I915GemMadvise* arg) {
  if (arg->madv != u::kI915MadvWillneed && arg->madv != u::kI915MadvDontneed) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg->handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  kernel::ScopedMutex glock(gem_.mutex_);
  IntelMemI915Object& o = *object;
  if (o.madv != I915Madvise::Purged) o.madv = arg->madv == u::kI915MadvWillneed ? I915Madvise::WillNeed : I915Madvise::DontNeed;
  gem_.update_quirk_locked(o);   // the swizzle quirk holds a tiled object's pages only while it is WILLNEED
  // An object with no pages has nothing to keep: marked DONTNEED, it is truncated at once.
  if (o.madv == I915Madvise::DontNeed && !o.has_pages) gem_.truncate_locked(o);
  arg->retained = o.madv != I915Madvise::Purged;
  return 0;
}

// ---------------------------------------------------------------- USERPTR

int32_t IntelMemI915GemFile::userptr(u::I915GemUserptr* arg) {
  const I915DeviceFacts& facts = gem_.facts();
  IIntelMemI915GemBackend& backend = gem_.backend_;
  if (!facts.has_llc && !gem_.config().has_snoop) [[unlikely]] return -err::kNoDev;
  if (arg->flags & ~(u::kI915UserptrReadOnly | u::kI915UserptrProbe | u::kI915UserptrUnsynchronized)) [[unlikely]] return -err::kInval;
  if (arg->user_size > kMaxLfsFileSize) [[unlikely]] return -err::kTooBig;
  if (arg->user_size == 0) [[unlikely]] return -err::kInval;
  if (((arg->user_ptr | arg->user_size) & (kI915PageSize - 1)) != 0) [[unlikely]] return -err::kInval;
  if (!backend.user_range_ok(arg->user_ptr, arg->user_size)) [[unlikely]] return -err::kFault;
  if (arg->flags & u::kI915UserptrUnsynchronized) [[unlikely]] return -err::kNoDev;
  if ((arg->flags & u::kI915UserptrReadOnly) && !backend.can_map_read_only()) [[unlikely]] return -err::kNoDev;
  if (arg->flags & u::kI915UserptrProbe) {
    const int32_t probed = backend.userptr_probe(arg->user_ptr, arg->user_size);
    if (probed != 0) [[unlikely]] return probed;
  }
  if (!backend.has_mmu_notifier()) [[unlikely]] return -err::kNoDev;

  SharedPointer<IntelMemI915Object> object = SharedPointer<IntelMemI915Object>::make(allocator_, gem_, allocator_);
  if (!object) [[unlikely]] return -err::kNoMem;
  object->size = arg->user_size;
  object->kind = I915ObjectKind::Userptr;
  object->user_address = arg->user_ptr;
  object->read_only = (arg->flags & u::kI915UserptrReadOnly) != 0;
  object->placements[0] = kI915ImplicitSystem;
  object->placement_count = 1;
  object->read_domains = u::kI915GemDomainCpu;
  object->write_domain = u::kI915GemDomainCpu;
  gem_.set_cache_coherency(*object, I915CacheLevel::Llc);   // snooped where there is no LLC
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    const int32_t made = backend.init_object(*object);
    if (made != 0) [[unlikely]] return made;
    object->initialized_ = true;
    object->id = gem_.next_id_++;
    if (!gem_.objects_.put(object->id, object.get())) [[unlikely]] return -err::kNoMem;
    object->registered_ = true;
  }
  uint32_t handle = 0;
  const int32_t added = add_handle(object, &handle);
  if (added != 0) [[unlikely]] return added;
  arg->handle = handle;
  return 0;
}

// ---------------------------------------------------------------- BUSY, WAIT, GET_APERTURE

int32_t IntelMemI915GemFile::busy(u::I915GemBusy* arg) {
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg->handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  uint32_t bits = 0;
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    for (const IntelMemI915Object::Activity& a : object->fences_) bits |= busy_bits(*a.fence, a.write);
  }
  arg->busy = bits;
  return 0;
}

int32_t IntelMemI915GemFile::wait(u::I915GemWait* arg) {
  if (arg->flags != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemI915Object> object;
  if (lookup(arg->bo_handle, &object) != 0) [[unlikely]] return -err::kNoEnt;
  IIntelMemFenceWaiter& waiter = gem_.waiter_;
  const uint64_t start = waiter.now_ns();
  const uint64_t timeout = arg->timeout_ns < 0 ? IIntelMemFenceWaiter::kForeverNs : static_cast<uint64_t>(arg->timeout_ns);
  int32_t r = gem_.wait_object(*object, true, timeout);
  if (arg->timeout_ns > 0) {
    const uint64_t spent = waiter.now_ns() - start;
    int64_t left = spent >= timeout ? 0 : static_cast<int64_t>(timeout - spent);
    // Less than one scheduler tick left of a wait that timed out counts as none; more means the sleep ended early: call again.
    if (r == -err::kTime && static_cast<uint64_t>(left) < waiter.tick_ns()) left = 0;
    if (r == -err::kTime && left != 0) r = -err::kAgain;
    arg->timeout_ns = left;
  }
  return r;
}

int32_t IntelMemI915GemFile::get_aperture(u::I915GemGetAperture* arg) {
  uint64_t total = 0, unavailable = 0;
  {
    kernel::ScopedMutex glock(gem_.mutex_);
    gem_.backend_.aperture(&total, &unavailable);
  }
  arg->aper_size = total;
  arg->aper_available_size = unavailable < total ? total - unavailable : 0;
  return 0;
}

}  // namespace hardware::intel_mem
