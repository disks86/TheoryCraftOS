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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonGem.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUapi.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_radeon {

namespace {

// A little-endian field of the request structure (the layouts are the Uapi companion's; every caller checked the size first).
uint32_t get32(ConstByteView args, uint32_t offset) {
  ByteReader reader(args.subview(offset, 4));
  return reader.le32();
}
uint64_t get64(ConstByteView args, uint32_t offset) {
  ByteReader reader(args.subview(offset, 8));
  return reader.le64();
}
void put32(ByteView args, uint32_t offset, uint32_t value) {
  ByteWriter writer(args.subview(offset, 4));
  writer.le32(value);
}
void put64(ByteView args, uint32_t offset, uint64_t value) {
  ByteWriter writer(args.subview(offset, 8));
  writer.le64(value);
}

// roundup(value, page): false when it would wrap (the reference's unsigned long wraps to 0; such a size is larger than any limit).
bool page_round_up(uint64_t value, uint64_t* out) {
  if (value > UINT64_MAX - (gem::kPageBytes - 1)) [[unlikely]] return false;
  *out = (value + gem::kPageBytes - 1) & ~(gem::kPageBytes - 1);
  return true;
}

bool tiling_size_allowed(uint32_t value) { return value == 0 || value == 1 || value == 2 || value == 4 || value == 8; }

}  // namespace

uint32_t gem_effective_flags(const AmdRadeonChip& chip, const GemPlatform& platform, uint32_t flags) {
  constexpr uint32_t kCaching = gem::kFlagGttWc | gem::kFlagGttUc;
  // A PCI or AGP GART is always snooped.
  if (!chip.pcie()) flags &= ~kCaching;
  // Write-combined CPU mappings of GTT hang RV6xx (RV610 to RV635 in the family order).
  if (chip.at_least(Family::RV610) && !chip.at_least(Family::RS780)) flags &= ~kCaching;
  if (platform.x86_32 || platform.x86_without_pat) flags &= ~kCaching;
  else if (!platform.can_write_combine) flags &= ~gem::kFlagGttWc;
  return flags;
}

bool gem_tiling_valid(const AmdRadeonChip& chip, uint32_t tiling_flags) {
  if (chip.before(Family::Cedar)) return true;
  const uint32_t bank_width = (tiling_flags >> uapi::kRadeonTilingEgBankwShift) & uapi::kRadeonTilingEgBankwMask;
  const uint32_t bank_height = (tiling_flags >> uapi::kRadeonTilingEgBankhShift) & uapi::kRadeonTilingEgBankhMask;
  const uint32_t aspect = (tiling_flags >> uapi::kRadeonTilingEgMacroTileAspectShift) & uapi::kRadeonTilingEgMacroTileAspectMask;
  const uint32_t split = (tiling_flags >> uapi::kRadeonTilingEgTileSplitShift) & uapi::kRadeonTilingEgTileSplitMask;
  const uint32_t stencil_split = (tiling_flags >> uapi::kRadeonTilingEgStencilTileSplitShift) & uapi::kRadeonTilingEgStencilTileSplitMask;
  return tiling_size_allowed(bank_width) && tiling_size_allowed(bank_height) && tiling_size_allowed(aspect) && split <= 6 &&
         stencil_split <= 6;
}

AmdRadeonGem::~AmdRadeonGem() {
  for (Object& object : objects_) backend_.release(object.backing);
}

uint64_t AmdRadeonGem::live_objects() const {
  kernel::ScopedMutex guard(lock_);
  return objects_.count();
}

uint64_t AmdRadeonGem::live_handles() const {
  kernel::ScopedMutex guard(lock_);
  return handles_.count();
}

AmdRadeonGem::Object* AmdRadeonGem::new_object_locked(uint64_t backing, uint64_t size, uint32_t initial_domain, uint32_t flags,
                                                      bool userptr) {
  Object* object = objects_.emplace();
  if (!object) [[unlikely]] return nullptr;
  object->backing = backing;
  object->size = size;
  object->initial_domain = initial_domain;
  object->flags = flags;
  object->userptr = userptr;
  object->references = 1;
  return object;
}

AmdRadeonGem::Object* AmdRadeonGem::acquire(uint64_t client, uint32_t handle) {
  kernel::ScopedMutex guard(lock_);
  const Client* state = clients_.find(client);
  if (!state) return nullptr;
  Object** found = handles_.find(key(state->index, handle));
  if (!found) return nullptr;
  ++(*found)->references;
  return *found;
}

void AmdRadeonGem::release(Object* object) {
  uint64_t backing = 0;
  {
    kernel::ScopedMutex guard(lock_);
    if (--object->references != 0) return;
    backing = object->backing;
    (void)objects_.erase(object);
  }
  backend_.release(backing);
}

int32_t AmdRadeonGem::add_handle(uint64_t client, Object* object, uint32_t* handle) {
  kernel::ScopedMutex guard(lock_);
  Client* state = clients_.find(client);
  if (!state) {
    if (next_client_index_ > UINT32_MAX) [[unlikely]] return gem::kENOMEM;
    Client fresh;
    fresh.index = static_cast<uint32_t>(next_client_index_);
    if (!clients_.put(client, fresh)) [[unlikely]] return gem::kENOMEM;
    ++next_client_index_;
    state = clients_.find(client);
  }
  // The lowest free handle from 1 (idr_alloc(1, 0)).
  uint32_t candidate = state->lowest_free;
  while (candidate <= gem::kMaxHandle && handles_.contains(key(state->index, candidate))) ++candidate;
  if (candidate > gem::kMaxHandle) [[unlikely]] return gem::kENOSPC;
  if (!handles_.put(key(state->index, candidate), object)) [[unlikely]] return gem::kENOMEM;
  state->lowest_free = candidate + 1;
  ++state->count;
  *handle = candidate;
  return gem::kOk;
}

int32_t AmdRadeonGem::handle_lockup(int32_t result) {
  if (result != gem::kEDEADLK) return result;
  const int32_t reset = backend_.gpu_reset();
  return reset == 0 ? gem::kEAGAIN : reset;
}

int32_t AmdRadeonGem::create_object(uint64_t size, uint64_t alignment, uint32_t domain, uint32_t flags, bool userptr, Object** out) {
  // The largest object is the unpinned GTT, which carries VRAM-to-system migrations.
  const GemMemoryState memory = backend_.memory_state();
  const uint64_t max_size = memory.gtt_size > memory.gart_pin_size ? memory.gtt_size - memory.gart_pin_size : 0;
  if (size > max_size) [[unlikely]] return gem::kENOMEM;
  const uint32_t initial_domain = domain & gem::kDomainMask;
  const uint32_t kept_flags = gem_effective_flags(chip_, platform_, flags);
  uint32_t placement = domain;
  uint64_t backing = 0;
  int32_t result = backend_.create(size, alignment, placement & gem::kDomainMask, kept_flags, &backing);
  // A VRAM-only request that did not fit is retried with GTT as a second place (not after an interruption).
  if (result != gem::kOk && result != gem::kERESTARTSYS && placement == gem::kDomainVram) {
    placement |= gem::kDomainGtt;
    result = backend_.create(size, alignment, placement & gem::kDomainMask, kept_flags, &backing);
  }
  if (result != gem::kOk) [[unlikely]] return result;
  Object* object = nullptr;
  {
    kernel::ScopedMutex guard(lock_);
    object = new_object_locked(backing, size, initial_domain, kept_flags, userptr);
  }
  if (!object) [[unlikely]] {
    backend_.release(backing);
    return gem::kENOMEM;
  }
  *out = object;
  return gem::kOk;
}

int32_t AmdRadeonGem::request(uint32_t command, ByteView args, uint64_t client) {
  switch (command) {
    case uapi::kDrmRadeonGemInfo: return info(args);
    case uapi::kDrmRadeonGemCreate: return create(args, client);
    case uapi::kDrmRadeonGemMmap: return mmap(args, client);
    case uapi::kDrmRadeonGemSetDomain: return set_domain(args, client);
    case uapi::kDrmRadeonGemWaitIdle: return wait_idle(args, client);
    case uapi::kDrmRadeonGemSetTiling: return set_tiling(args, client);
    case uapi::kDrmRadeonGemGetTiling: return get_tiling(args, client);
    case uapi::kDrmRadeonGemBusy: return busy(args, client);
    case uapi::kDrmRadeonGemOp: return op(args, client);
    case uapi::kDrmRadeonGemUserptr: return userptr(args, client);
    // GEM_PREAD and GEM_PWRITE have no function in the driver's ioctl table: the DRM core answers -EINVAL ("no function"). So does
    // any number that is no GEM buffer request.
    default: return gem::kEINVAL;
  }
}

int32_t AmdRadeonGem::info(ByteView args) {
  using L = uapi::GemInfoLayout;
  if (args.size() < L::kStructBytes) [[unlikely]] return gem::kEINVAL;
  const GemMemoryState memory = backend_.memory_state();
  // The reference subtracts without a floor (unsigned); a pin size above the size cannot happen there and reads 0 here.
  const uint64_t visible = memory.visible_vram_size > memory.vram_pin_size ? memory.visible_vram_size - memory.vram_pin_size : 0;
  const uint64_t gart = memory.gtt_size > memory.gart_pin_size ? memory.gtt_size - memory.gart_pin_size : 0;
  put64(args, L::kVramSizeOffset, memory.vram_manager_size);
  put64(args, L::kVramVisibleOffset, visible);
  put64(args, L::kGartSizeOffset, gart);
  return gem::kOk;
}

int32_t AmdRadeonGem::create(ByteView args, uint64_t client) {
  using L = uapi::GemCreateLayout;
  if (args.size() < L::kStructBytes) [[unlikely]] return gem::kEINVAL;
  uint64_t size = 0;
  if (!page_round_up(get64(args, L::kSizeOffset), &size)) [[unlikely]] return gem::kENOMEM;
  put64(args, L::kSizeOffset, size);
  // The alignment reaches the allocator as an int: its low 32 bits, signed. Below a page (negative included) it is a page; the
  // placement then rounds it up to whole pages.
  const int32_t requested = static_cast<int32_t>(static_cast<uint32_t>(get64(args, L::kAlignmentOffset)));
  uint64_t alignment = gem::kPageBytes;
  if (requested >= static_cast<int32_t>(gem::kPageBytes)) {
    alignment = (static_cast<uint64_t>(requested) + gem::kPageBytes - 1) & ~(gem::kPageBytes - 1);
  }
  Object* object = nullptr;
  const int32_t made = create_object(size, alignment, get32(args, L::kInitialDomainOffset), get32(args, L::kFlagsOffset), false, &object);
  if (made != gem::kOk) [[unlikely]] return handle_lockup(made);
  uint32_t handle = 0;
  const int32_t added = add_handle(client, object, &handle);
  if (added != gem::kOk) [[unlikely]] {
    release(object);
    return handle_lockup(added);
  }
  put32(args, L::kHandleOffset, handle);
  return gem::kOk;
}

int32_t AmdRadeonGem::userptr(ByteView args, uint64_t client) {
  using L = uapi::GemUserptrLayout;
  if (args.size() < L::kStructBytes) [[unlikely]] return gem::kEINVAL;
  uint64_t address = get64(args, L::kAddrOffset);
  if (platform_.address_tag_bits != 0 && platform_.address_tag_bits < 64) {
    address &= ~uint64_t{0} >> platform_.address_tag_bits;
    put64(args, L::kAddrOffset, address);
  }
  const uint64_t size = get64(args, L::kSizeOffset);
  const uint32_t flags = get32(args, L::kFlagsOffset);
  if (((address | size) & (gem::kPageBytes - 1)) != 0) [[unlikely]] return gem::kEINVAL;
  if ((flags & ~gem::kUserptrKnown) != 0) [[unlikely]] return gem::kEINVAL;
  if ((flags & gem::kUserptrReadonly) != 0) {
    // Read-only pages were never tried on the older chips.
    if (chip_.before(Family::R600)) [[unlikely]] return gem::kEINVAL;
  } else if ((flags & gem::kUserptrAnononly) == 0 || (flags & gem::kUserptrRegister) == 0) [[unlikely]] {
    // Writable user memory must be anonymous and watched by an MMU notifier.
    return gem::kEACCES;
  }
  Object* object = nullptr;
  int32_t result = create_object(size, gem::kPageBytes, gem::kDomainCpu, 0, true, &object);
  if (result != gem::kOk) [[unlikely]] return handle_lockup(result);
  result = backend_.set_userptr(object->backing, address, flags);
  if (result == gem::kOk && (flags & gem::kUserptrRegister) != 0) result = backend_.register_notifier(object->backing, address);
  if (result == gem::kOk && (flags & gem::kUserptrValidate) != 0) result = backend_.validate(object->backing, gem::kDomainGtt);
  if (result != gem::kOk) [[unlikely]] {
    release(object);
    return handle_lockup(result);
  }
  uint32_t handle = 0;
  result = add_handle(client, object, &handle);
  if (result != gem::kOk) [[unlikely]] {
    release(object);
    return handle_lockup(result);
  }
  put32(args, L::kHandleOffset, handle);
  return gem::kOk;
}

int32_t AmdRadeonGem::mmap(ByteView args, uint64_t client) {
  using L = uapi::GemMmapLayout;
  if (args.size() < L::kStructBytes) [[unlikely]] return gem::kEINVAL;
  Object* object = acquire(client, get32(args, L::kHandleOffset));
  if (!object) [[unlikely]] return gem::kENOENT;
  int32_t result = gem::kEPERM;   // user memory is mapped by its owner, not through the device
  if (!object->userptr) {
    put64(args, L::kAddrPtrOffset, backend_.mmap_offset(object->backing));
    result = gem::kOk;
  }
  release(object);
  return result;
}

int32_t AmdRadeonGem::set_domain(ByteView args, uint64_t client) {
  using L = uapi::GemSetDomainLayout;
  if (args.size() < L::kStructBytes) [[unlikely]] return gem::kEINVAL;
  Object* object = acquire(client, get32(args, L::kHandleOffset));
  if (!object) [[unlikely]] return gem::kENOENT;
  const uint32_t write_domain = get32(args, L::kWriteDomainOffset);
  const uint32_t domain = write_domain != 0 ? write_domain : get32(args, L::kReadDomainsOffset);
  int32_t result = gem::kOk;
  // No domain at all does nothing (the reference warns and succeeds).
  if (domain == gem::kDomainCpu) {
    // CPU access waits for every fence, the bookkeeping ones too.
    const int64_t waited = backend_.wait(object->backing, GemFenceUsage::All, gem::kWaitTimeoutMs);
    // A wait cut short by -EINTR goes on as if idle, as the reference does; any other failure (-ERESTARTSYS included) is returned.
    if (waited == 0) result = gem::kEBUSY;
    else if (waited < 0 && waited != gem::kEINTR) result = static_cast<int32_t>(waited);
  }
  // A buffer shared through a dma-buf cannot move to VRAM.
  if (result == gem::kOk && domain == gem::kDomainVram && backend_.prime_shared(object->backing)) result = gem::kEINVAL;
  release(object);
  return handle_lockup(result);
}

int32_t AmdRadeonGem::wait_idle(ByteView args, uint64_t client) {
  using L = uapi::GemWaitIdleLayout;
  if (args.size() < L::kStructBytes) [[unlikely]] return gem::kEINVAL;
  Object* object = acquire(client, get32(args, L::kHandleOffset));
  if (!object) [[unlikely]] return gem::kENOENT;
  const int64_t waited = backend_.wait(object->backing, GemFenceUsage::Read, gem::kWaitTimeoutMs);
  int32_t result = gem::kOk;
  if (waited == 0) result = gem::kEBUSY;
  else if (waited < 0) result = static_cast<int32_t>(waited);
  // CPU reads of a VRAM buffer go through the HDP cache, which is flushed whatever the wait gave.
  if (backend_.placement(object->backing) == gem::kDomainVram) (void)backend_.hdp_flush();
  release(object);
  return handle_lockup(result);
}

int32_t AmdRadeonGem::busy(ByteView args, uint64_t client) {
  using L = uapi::GemBusyLayout;
  if (args.size() < L::kStructBytes) [[unlikely]] return gem::kEINVAL;
  Object* object = acquire(client, get32(args, L::kHandleOffset));
  if (!object) [[unlikely]] return gem::kENOENT;
  const int32_t result = backend_.signaled(object->backing, GemFenceUsage::Read) ? gem::kOk : gem::kEBUSY;
  put32(args, L::kDomainOffset, backend_.placement(object->backing));
  release(object);
  return result;
}

int32_t AmdRadeonGem::set_tiling(ByteView args, uint64_t client) {
  using L = uapi::GemSetTilingLayout;
  if (args.size() < L::kStructBytes) [[unlikely]] return gem::kEINVAL;
  Object* object = acquire(client, get32(args, L::kHandleOffset));
  if (!object) [[unlikely]] return gem::kENOENT;
  const uint32_t tiling = get32(args, L::kTilingFlagsOffset);
  int32_t result = gem::kEINVAL;
  if (gem_tiling_valid(chip_, tiling)) {
    kernel::ScopedMutex guard(lock_);
    object->tiling_flags = tiling;
    object->pitch = get32(args, L::kPitchOffset);
    result = gem::kOk;
  }
  release(object);
  return result;
}

int32_t AmdRadeonGem::get_tiling(ByteView args, uint64_t client) {
  using L = uapi::GemGetTilingLayout;
  if (args.size() < L::kStructBytes) [[unlikely]] return gem::kEINVAL;
  Object* object = acquire(client, get32(args, L::kHandleOffset));
  if (!object) [[unlikely]] return gem::kENOENT;
  uint32_t tiling = 0, pitch = 0;
  {
    kernel::ScopedMutex guard(lock_);
    tiling = object->tiling_flags;
    pitch = object->pitch;
  }
  put32(args, L::kTilingFlagsOffset, tiling);
  put32(args, L::kPitchOffset, pitch);
  release(object);
  return gem::kOk;
}

int32_t AmdRadeonGem::op(ByteView args, uint64_t client) {
  using L = uapi::GemOpLayout;
  if (args.size() < L::kStructBytes) [[unlikely]] return gem::kEINVAL;
  Object* object = acquire(client, get32(args, L::kHandleOffset));
  if (!object) [[unlikely]] return gem::kENOENT;
  int32_t result = gem::kEPERM;   // user memory stays in the CPU domain
  if (!object->userptr) {
    kernel::ScopedMutex guard(lock_);
    switch (get32(args, L::kOpOffset)) {
      case gem::kOpGetInitialDomain:
        put64(args, L::kValueOffset, object->initial_domain);
        result = gem::kOk;
        break;
      case gem::kOpSetInitialDomain:
        object->initial_domain = static_cast<uint32_t>(get64(args, L::kValueOffset)) & gem::kDomainMask;
        result = gem::kOk;
        break;
      default: result = gem::kEINVAL; break;
    }
  }
  release(object);
  return result;
}

int32_t AmdRadeonGem::close_handle(uint64_t client, uint32_t handle) {
  Object* object = nullptr;
  {
    kernel::ScopedMutex guard(lock_);
    Client* state = clients_.find(client);
    if (!state) [[unlikely]] return gem::kEINVAL;
    Object** found = handles_.find(key(state->index, handle));
    if (!found) [[unlikely]] return gem::kEINVAL;
    object = *found;
    (void)handles_.remove(key(state->index, handle));
    --state->count;
    state->lowest_free = handle < state->lowest_free ? handle : state->lowest_free;
  }
  release(object);   // the handle's reference
  return gem::kOk;
}

void AmdRadeonGem::forget_client(uint64_t client) {
  // Closed in rounds of a fixed size so that no list has to be allocated (a client may hold any number of handles).
  constexpr uint32_t kRound = 64;
  for (;;) {
    Object* closing[kRound];
    uint32_t count = 0;
    {
      kernel::ScopedMutex guard(lock_);
      Client* state = clients_.find(client);
      if (!state) return;
      const uint32_t index = state->index;
      uint64_t keys[kRound];
      for (const KeyValue<uint64_t, Object*>& entry : handles_) {
        if ((entry.key >> 32) != index) continue;
        keys[count] = entry.key;
        closing[count] = entry.value;
        if (++count == kRound) break;
      }
      for (uint32_t i = 0; i < count; ++i) (void)handles_.remove(keys[i]);
      state->count -= count;
      if (count < kRound) (void)clients_.remove(client);
    }
    for (uint32_t i = 0; i < count; ++i) release(closing[i]);
    if (count < kRound) return;
  }
}

bool AmdRadeonGem::describe(uint64_t client, uint32_t handle, GemObjectView* out) {
  kernel::ScopedMutex guard(lock_);
  const Client* state = clients_.find(client);
  if (!state) return false;
  Object* const* found = handles_.find(key(state->index, handle));
  if (!found) return false;
  const Object& object = **found;
  out->backing = object.backing;
  out->size = object.size;
  out->initial_domain = object.initial_domain;
  out->flags = object.flags;
  out->tiling_flags = object.tiling_flags;
  out->pitch = object.pitch;
  out->userptr = object.userptr;
  return true;
}

}  // namespace hardware::amd_radeon
