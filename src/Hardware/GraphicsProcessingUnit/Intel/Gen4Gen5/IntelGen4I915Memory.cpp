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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4I915Memory.hpp"

namespace hardware::intel_gen4 {

using intel_mem::I915CacheLevel;
using intel_mem::I915ObjectKind;
using intel_mem::IntelMemI915Object;
namespace err = intel_mem::err;

int32_t gen4_errno(MemStatus status) {
  switch (status) {
    case MemStatus::Ok: return 0;
    case MemStatus::OutOfMemory: return -err::kNoMem;
    case MemStatus::NoSpace: return -err::kNoSpc;
    case MemStatus::BadArgument: return -err::kInval;
    case MemStatus::Busy: return -err::kBusy;
    case MemStatus::Unsupported: return -err::kNoDev;
    case MemStatus::Timeout: return -err::kIo;
    case MemStatus::Dead:
    case MemStatus::Invalid:
    case MemStatus::NotReady:
    case MemStatus::NoWake: return -err::kIo;
  }
  return -err::kIo;
}

IntelGen4I915Memory::IntelGen4I915Memory(IntelGen4Core& core, allocators::IAllocator& allocator, IIntelGen4UserMapper* mapper)
    : core_(core), allocator_(allocator), mapper_(mapper), storages_(allocator), by_token_(allocator), by_address_(allocator),
      by_object_(allocator) {}

IntelGen4I915Memory::~IntelGen4I915Memory() = default;

IntelGen4I915Memory::Storage* IntelGen4I915Memory::storage_locked(uint64_t token) {
  Storage** found = by_token_.find(token);
  return found ? *found : nullptr;
}

// ---------------------------------------------------------------- storage

int32_t IntelGen4I915Memory::init_object(IntelMemI915Object& object) {
  // Userptr objects need the user pages pinned and imported ones the exporter's dma-buf: neither exists in the driver services (R8). The
  // GEM layer refuses userptr earlier (has_mmu_notifier); an import reaches here only through a PRIME layer that does not exist yet.
  if (object.kind != I915ObjectKind::Shmem) [[unlikely]] return -err::kNoDev;
  if (object.size == 0 || (object.size & (kPage - 1)) != 0) [[unlikely]] return -err::kInval;
  if (object.size / kPage > kMaxObjectPages) [[unlikely]] return -err::kTooBig;
  kernel::ScopedMutex lock(mutex_);
  if (!by_token_.reserve(by_token_.count() + 1)) [[unlikely]] return -err::kNoMem;
  Storage* storage = storages_.emplace(allocator_);
  if (!storage) [[unlikely]] return -err::kNoMem;
  storage->token = next_token_++;
  storage->size = object.size;
  if (!by_token_.put(storage->token, storage)) [[unlikely]] {
    (void)storages_.erase(storage);
    return -err::kNoMem;
  }
  object.backend_token = storage->token;
  return 0;
}

void IntelGen4I915Memory::release_object(IntelMemI915Object& object) {
  kernel::ScopedMutex lock(mutex_);
  Storage* storage = storage_locked(object.backend_token);
  if (!storage) return;
  (void)by_token_.remove(storage->token);
  (void)storages_.erase(storage);   // its blocks go with it
}

// Blocks of up to 2 MiB, halved down to a page when memory is fragmented; all or nothing.
int32_t IntelGen4I915Memory::allocate_locked(Storage& storage) {
  uint64_t remaining = storage.size;
  uint64_t block = kBlockBytes;
  const uint64_t blocks_needed = (storage.size + kBlockBytes - 1) / kBlockBytes;
  if (!storage.blocks.reserve(blocks_needed)) [[unlikely]] return -err::kNoMem;
  while (remaining != 0) {
    const uint64_t want = remaining < block ? remaining : block;
    driver::DmaBuffer buffer;
    if (!buffer.allocate(allocator_, want, kPage, driver::DmaZone::Below4G)) {
      if (block > kPage) {
        block /= 2;   // try a smaller block
        continue;
      }
      storage.blocks.clear();
      return -err::kNoMem;
    }
    if (!storage.blocks.push_back(static_cast<driver::DmaBuffer&&>(buffer))) [[unlikely]] {
      storage.blocks.clear();
      return -err::kNoMem;
    }
    remaining -= want;
  }
  return 0;
}

int32_t IntelGen4I915Memory::get_pages(IntelMemI915Object& object) {
  kernel::ScopedMutex lock(mutex_);
  Storage* storage = storage_locked(object.backend_token);
  if (!storage) [[unlikely]] return -err::kInval;
  if (storage->blocks.count() != 0) return 0;   // kept from an earlier put_pages: the contents are still there
  return allocate_locked(*storage);
}

void IntelGen4I915Memory::put_pages(IntelMemI915Object& object, bool discard) {
  kernel::ScopedMutex lock(mutex_);
  Storage* storage = storage_locked(object.backend_token);
  if (!storage) return;
  // Without a swap device the kept contents stay in their pages; discarding frees them (the next get_pages hands out zeroed ones).
  if (discard) storage->blocks.clear();
}

// Calls `step(part, done)` for each piece of the storage that [offset, offset + size) covers, in order (`done`: the bytes before it).
template <class Step>
int32_t IntelGen4I915Memory::walk_locked(Storage& storage, uint64_t offset, uint64_t size, Step&& step) {
  if (offset > storage.size || size > storage.size - offset) [[unlikely]] return -err::kFault;
  if (storage.blocks.count() == 0) [[unlikely]] return -err::kFault;
  uint64_t done = 0;
  uint64_t block_start = 0;
  for (const driver::DmaBuffer& block : storage.blocks) {
    if (done == size) break;
    const uint64_t block_bytes = block.size();
    const uint64_t at = offset + done;
    if (at < block_start + block_bytes) {
      const uint64_t inside = at - block_start;
      const uint64_t left = size - done;
      const uint64_t count = left < block_bytes - inside ? left : block_bytes - inside;
      if (!step(block.view().subview(inside, count), done)) [[unlikely]] return -err::kFault;
      done += count;
    }
    block_start += block_bytes;
  }
  return done == size ? 0 : -err::kFault;
}

int32_t IntelGen4I915Memory::read_object(IntelMemI915Object& object, uint64_t offset, ByteView out) {
  kernel::ScopedMutex lock(mutex_);
  Storage* storage = storage_locked(object.backend_token);
  if (!storage) [[unlikely]] return -err::kFault;
  return walk_locked(*storage, offset, out.size(), [&](ByteView part, uint64_t done) {
    return out.subview(done, part.size()).copy_from(ConstByteView(part));
  });
}

int32_t IntelGen4I915Memory::write_object(IntelMemI915Object& object, uint64_t offset, ConstByteView in) {
  kernel::ScopedMutex lock(mutex_);
  Storage* storage = storage_locked(object.backend_token);
  if (!storage) [[unlikely]] return -err::kFault;
  return walk_locked(*storage, offset, in.size(), [&](ByteView part, uint64_t done) { return part.copy_from(in.subview(done, part.size())); });
}

void IntelGen4I915Memory::clflush(IntelMemI915Object& object) {
  kernel::ScopedMutex lock(mutex_);
  Storage* storage = storage_locked(object.backend_token);
  if (!storage) return;
  for (const driver::DmaBuffer& block : storage->blocks) block.clean();
}

// No CPU write goes through the aperture (R6: no GTT mappings are given out), so there is nothing to post.
void IntelGen4I915Memory::flush_ggtt_writes() {}

void IntelGen4I915Memory::aperture(uint64_t* total, uint64_t* unavailable) {
  // GET_APERTURE: the GGTT's size, and what user objects cannot have (the kernel's part outside the user range).
  const uint64_t ggtt = core_.ggtt_bytes();
  const uint64_t user = user_end_ - user_start_;
  *total = ggtt;
  *unavailable = ggtt > user ? ggtt - user : 0;
}

int32_t IntelGen4I915Memory::tiling_changed(IntelMemI915Object&) {
  // Gen 4 and later: a binding's size and alignment do not depend on tiling, and no fence is held for an object here (see the header).
  return 0;
}

bool IntelGen4I915Memory::snooped(const IntelMemI915Object& object) const {
  // 9.1: snooped entries for CPU-cached objects; the chip decides whether it has them (gtt_cache_level in the core).
  return object.cache_level != I915CacheLevel::None && object.cache_level != I915CacheLevel::Wt;
}

int32_t IntelGen4I915Memory::cache_level_changed(IntelMemI915Object& object) {
  kernel::ScopedMutex lock(mutex_);
  uint64_t* address = by_object_.find(object.id);
  if (!address) return 0;   // not bound: the next binding takes the new level
  Binding* binding = by_address_.find(*address);
  Storage* storage = storage_locked(object.backend_token);
  if (!binding || !storage) [[unlikely]] return -err::kInval;
  const bool snoop = snooped(object);
  if (binding->snooped == snoop) return 0;
  const int32_t result = write_entries_locked(*storage, binding->address, snoop);
  if (result == 0) binding->snooped = snoop;
  return result;
}

int32_t IntelGen4I915Memory::map_shmem(IntelMemI915Object& object, uint64_t offset, uint64_t size, bool wc, uint64_t* address) {
  *address = 0;
  if (!mapper_) [[unlikely]] return -err::kNoDev;   // R8: no way to map pages into the calling process
  if ((offset & (kPage - 1)) != 0 || size == 0) [[unlikely]] return -err::kInval;
  List<uint64_t> pages(allocator_);
  {
    kernel::ScopedMutex lock(mutex_);
    Storage* storage = storage_locked(object.backend_token);
    if (!storage || offset > storage->size || size > storage->size - offset) [[unlikely]] return -err::kInval;
    List<uint64_t> all(allocator_);
    if (!pages_locked(*storage, &all)) [[unlikely]] return -err::kNoMem;
    const uint64_t first = offset / kPage;
    const uint64_t count = (size + kPage - 1) / kPage;
    if (!pages.append(all.view().subview(first, count))) [[unlikely]] return -err::kNoMem;
  }
  return mapper_->map_pages(pages.view(), wc, address);
}

// access_ok on x86-64: the range ends at or below TASK_SIZE_MAX of 4-level paging, the user half less its top guard page (these GPUs
// sit only in x86 machines). The copies through IIntelMemUserMemory still fault on unmapped pages; this only keeps kernel addresses out.
bool IntelGen4I915Memory::user_range_ok(uint64_t address, uint64_t size) {
  return address <= kUserAddressLimit && size <= kUserAddressLimit - address;
}
// R8: whether each page of a range is an ordinary mapping needs the kernel's view of the caller's address space, which this unit does
// not have, and userptr objects need MMU notifiers besides (has_mmu_notifier is false, so GEM refuses them before probing).
int32_t IntelGen4I915Memory::userptr_probe(uint64_t, uint64_t) { return -err::kFault; }

bool IntelGen4I915Memory::pages_locked(const Storage& storage, List<uint64_t>* out) {
  if (!out->reserve(storage.size / kPage)) [[unlikely]] return false;
  for (const driver::DmaBuffer& block : storage.blocks) {
    for (uint64_t at = 0; at < block.size(); at += kPage) (void)out->push_back(block.bus() + at);
  }
  return out->count() == storage.size / kPage;
}

// ---------------------------------------------------------------- GGTT entries

int32_t IntelGen4I915Memory::write_entries_locked(const Storage& storage, uint64_t address, bool snoop) {
  List<uint64_t> pages(allocator_);
  if (!pages_locked(storage, &pages)) [[unlikely]] return -err::kNoMem;
  return gen4_errno(core_.bind_user(address, pages.view(), snoop));
}

int32_t IntelGen4I915Memory::bind(uint64_t space, IntelMemI915Object& object, uint64_t address, uint8_t tables) {
  // One address space: the GGTT (token 0); every binding lands in it.
  if (space != 0 || (tables & intel_mem::kI915BindGlobal) == 0 || (tables & intel_mem::kI915BindLocal) != 0) [[unlikely]] return -err::kInval;
  if (address < user_start_ || address >= user_end_ || object.size > user_end_ - address) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex lock(mutex_);
  Storage* storage = storage_locked(object.backend_token);
  if (!storage || storage->blocks.count() == 0) [[unlikely]] return -err::kFault;
  if (by_object_.contains(object.id) || by_address_.contains(address)) [[unlikely]] return -err::kInval;   // one binding per object
  if (!by_address_.reserve(by_address_.count() + 1) || !by_object_.reserve(by_object_.count() + 1)) [[unlikely]] return -err::kNoMem;
  const bool snoop = snooped(object);
  const int32_t result = write_entries_locked(*storage, address, snoop);
  if (result != 0) [[unlikely]] return result;
  Binding binding;
  binding.object_id = object.id;
  binding.token = storage->token;
  binding.address = address;
  binding.snooped = snoop;
  (void)by_address_.put(address, binding);   // reserved above
  (void)by_object_.put(object.id, address);
  return 0;
}

void IntelGen4I915Memory::unbind(uint64_t space, uint64_t address, uint64_t bytes, uint8_t) {
  if (space != 0) [[unlikely]] return;
  kernel::ScopedMutex lock(mutex_);
  (void)core_.unbind_user(address, bytes);
  Binding* binding = by_address_.find(address);
  if (!binding) return;
  (void)by_object_.remove(binding->object_id);
  (void)by_address_.remove(address);
}

// Gen 2/3 only: a Gen4 binding never asks for a fence register (I915BindRequest::fence), and none is ever held for one.
int32_t IntelGen4I915Memory::pin_fence(uint64_t, const intel_mem::FenceRegion&) { return -err::kInval; }
void IntelGen4I915Memory::unpin_fence(uint64_t) {}
void IntelGen4I915Memory::release_fence(uint64_t) {}

// 17: these chips have no PPGTT (HAS_ALIASING_PPGTT 0); the context layer never asks for one, and an explicit VM_CREATE is ENODEV.
int32_t IntelGen4I915Memory::create_vm(uint64_t* token, uint64_t* total) {
  *token = 0;
  *total = 0;
  return -err::kNoDev;
}
void IntelGen4I915Memory::destroy_vm(uint64_t) {}

// ---------------------------------------------------------------- diagnostics

uint64_t IntelGen4I915Memory::storage_count() {
  kernel::ScopedMutex lock(mutex_);
  return by_token_.count();
}

uint64_t IntelGen4I915Memory::resident_bytes() {
  kernel::ScopedMutex lock(mutex_);
  uint64_t bytes = 0;
  ObjectCursor cursor;
  for (bool more = storages_.first(&cursor); more; more = storages_.next(&cursor)) {
    for (const driver::DmaBuffer& block : storages_.element(cursor)->blocks) bytes += block.size();
  }
  return bytes;
}

uint64_t IntelGen4I915Memory::binding_count() {
  kernel::ScopedMutex lock(mutex_);
  return by_address_.count();
}

uint64_t IntelGen4I915Memory::bus_address(const IntelMemI915Object& object, uint64_t offset) {
  kernel::ScopedMutex lock(mutex_);
  Storage* storage = storage_locked(object.backend_token);
  if (!storage || offset >= storage->size) return 0;
  uint64_t start = 0;
  for (const driver::DmaBuffer& block : storage->blocks) {
    if (offset < start + block.size()) return block.bus() + (offset - start);
    start += block.size();
  }
  return 0;
}

}  // namespace hardware::intel_gen4
