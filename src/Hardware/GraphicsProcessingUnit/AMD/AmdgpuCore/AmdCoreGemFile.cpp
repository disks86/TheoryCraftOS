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

// AmdCoreGemFile: the GEM handles, the VM mapping tree and the GEM ioctls of one render-node file (see AmdCoreGem.hpp).
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreGem.hpp"

namespace hardware::amd_core {

namespace d = uapi::drm;
using namespace uapi_err;

namespace {

constexpr uint64_t kPageMask = gem::kPage - 1;
constexpr uint64_t kInt64Max = ~uint64_t{0} >> 1;
constexpr uint64_t kIntMax = 0x7FFFFFFF;

uint64_t get(ConstByteView args, const uapi::UapiField& field) { return uapi_get(args, field).value_or(0); }

Mtype mtype_of_va_flags(uint32_t flags) {
  switch (flags & d::kAmdgpuVmMtypeMask) {
    case d::kAmdgpuVmMtypeWc:
      return Mtype::kWc;
    case d::kAmdgpuVmMtypeCc:
      return Mtype::kCc;
    case d::kAmdgpuVmMtypeUc:
      return Mtype::kUc;
    case d::kAmdgpuVmMtypeRw:
      return Mtype::kRw;
    default:
      return Mtype::kNc;   // DEFAULT, NC and the values no generation defines
  }
}

int vm_errno(VmError e) { return e == VmError::kOutOfMemory ? kEnomem : kEinval; }

// The value get_bo() hands out for a buffer: its address as a number, an identity that put_bo()/held() compare and never turn back
// into a pointer (the buffer is reached through the Held entry's SharedPointer only).
uint64_t bo_id(const AmdCoreGemObject* object) { return reinterpret_cast<uint64_t>(object); }

}  // namespace

AmdCoreGemFile::AmdCoreGemFile(AmdCoreGemDevice& device, IAmdGemFilePlatform& platform, AmdCoreVm& vm)
    : device_(device),
      platform_(platform),
      vm_(vm),
      allocator_(device.allocator()),
      handles_(device.allocator()),
      mappings_(device.allocator()),
      freed_(device.allocator()),
      held_(device.allocator()) {
  device_.attach(*this);
}

AmdCoreGemFile::~AmdCoreGemFile() {
  // Out of the device's list first: an eviction that found this file under the device's lock holds its lock until it is done.
  device_.detach(*this);
  kernel::ScopedMutex hold(lock_);
  // The VM belongs to the file's owner, which tears its tables down; the references go here.
  mappings_.clear();
  freed_.clear();
  handles_.clear();
  for (;;) {
    Held* any = nullptr;
    for (Held& h : held_) {
      any = &h;
      break;
    }
    if (any == nullptr) break;
    (void)held_.erase(any);
  }
}

// --- handles ---------------------------------------------------------------------------------------------------------------------------

int AmdCoreGemFile::add_handle_locked(const AmdGemRef& object, uint32_t* handle) {
  const ArrayView<AmdGemRef> all = handles_.view();
  for (uint64_t i = free_hint_ - 1; i < all.size(); ++i) {
    if (!all[i]) {
      all[i] = object;
      *handle = static_cast<uint32_t>(i + 1);
      free_hint_ = *handle + 1;
      return 0;
    }
  }
  if (all.size() >= kIntMax) [[unlikely]] return kEnospc;
  if (!handles_.push_back(object)) [[unlikely]] return kEnomem;
  *handle = static_cast<uint32_t>(handles_.count());
  free_hint_ = *handle + 1;
  return 0;
}

AmdGemRef AmdCoreGemFile::lookup_locked(uint32_t handle) const {
  if (handle == 0) return AmdGemRef();
  const AmdGemRef* slot = handles_.get(handle - 1);
  return slot != nullptr ? *slot : AmdGemRef();
}

bool AmdCoreGemFile::has_handle_locked(const AmdCoreGemObject* object) const {
  for (const AmdGemRef& h : handles_.view()) {
    if (h.get() == object) return true;
  }
  return false;
}

AmdGemRef AmdCoreGemFile::find_ref_locked(const AmdCoreGemObject* object) const {
  for (const AmdGemRef& h : handles_.view()) {
    if (h.get() == object) return h;
  }
  for (const AmdGemMapping& m : mappings_.view()) {
    if (m.bo.get() == object) return m.bo;
  }
  for (const Held& h : held_) {
    if (h.object.get() == object) return h.object;
  }
  return AmdGemRef();
}

AmdGemRef AmdCoreGemFile::lookup(uint32_t handle) const {
  kernel::ScopedMutex hold(lock_);
  return lookup_locked(handle);
}

uint32_t AmdCoreGemFile::handle_count() const {
  kernel::ScopedMutex hold(lock_);
  uint32_t n = 0;
  for (const AmdGemRef& h : handles_.view()) n += h ? 1u : 0u;
  return n;
}

int AmdCoreGemFile::close_handle(uint32_t handle) {
  AmdGemRef object;
  {
    kernel::ScopedMutex hold(lock_);
    AmdGemRef* slot = handle != 0 ? handles_.get(handle - 1) : nullptr;
    if (slot == nullptr || !*slot) [[unlikely]] return kEinval;
    object = *slot;
    slot->reset();
    free_hint_ = handle < free_hint_ ? handle : free_hint_;
    // With the buffer's last handle in this file its mappings go (amdgpu_gem_object_close).
    if (!has_handle_locked(object.get())) drop_mappings_locked(object.get());
  }
  return 0;   // `object` is let go outside the lock
}

void AmdCoreGemFile::drop_mappings_locked(const AmdCoreGemObject* object) {
  const uint8_t va_bits = device_.config().profile.va_bits;
  bool changed = false;
  uint64_t i = 0;
  while (i < mappings_.count()) {
    AmdGemMapping& m = mappings_[i];
    if (!m.bo || m.bo.get() != object) {
      ++i;
      continue;
    }
    if (m.written != 0 && vm_.ready()) {
      (void)vm_.unmap(va_canonical(m.start << 12, va_bits), (m.last - m.start + 1) * gem::kPage);
      changed = true;
    }
    (void)mappings_.remove_at(i);
  }
  if (changed) platform_.flush_tlb();
}

// --- IAmdBoFile ------------------------------------------------------------------------------------------------------------------------

bool AmdCoreGemFile::copy_from_user(uint64_t address, ByteView out) { return platform_.copy_from_user(address, out); }

Optional<AmdBoRef> AmdCoreGemFile::get_bo(uint32_t handle) {
  kernel::ScopedMutex hold(lock_);
  const AmdGemRef object = lookup_locked(handle);
  if (!object) return {};
  Held* slot = nullptr;
  for (Held& h : held_) {
    if (h.object.get() == object.get()) {
      slot = &h;
      break;
    }
  }
  if (slot == nullptr) {
    slot = held_.emplace();
    if (slot == nullptr) [[unlikely]] return {};
    slot->object = object;
  }
  ++slot->count;
  AmdBoRef ref;
  ref.bo = bo_id(object.get());
  ref.preferred_domains = object->preferred_domains();
  ref.size = object->size();
  ref.userptr = object->userptr();
  ref.userptr_of_caller = object->owner() == this;
  return ref;
}

void AmdCoreGemFile::put_bo(uint64_t bo) {
  AmdGemRef last;
  kernel::ScopedMutex hold(lock_);
  for (Held& h : held_) {
    if (bo_id(h.object.get()) != bo) continue;
    if (--h.count == 0) {
      last = h.object;   // let go after the lock (declared before the guard)
      (void)held_.erase(&h);
    }
    return;
  }
}

AmdGemRef AmdCoreGemFile::held(uint64_t bo) const {
  kernel::ScopedMutex hold(lock_);
  for (const Held& h : held_) {
    if (bo_id(h.object.get()) == bo) return h.object;
  }
  return AmdGemRef();
}

// --- the mapping tree ----------------------------------------------------------------------------------------------------------------

int AmdCoreGemFile::verify_locked(const AmdCoreGemObject* object, uint64_t va, uint64_t offset, uint64_t size) const {
  // amdgpu_vm_verify_parameters: page-aligned, no wrap, not empty, inside the buffer, below max_pfn.
  if (((va | offset | size) & kPageMask) != 0) [[unlikely]] return kEinval;
  if (size == 0 || va > ~uint64_t{0} - size || offset > ~uint64_t{0} - size) [[unlikely]] return kEinval;
  if (object != nullptr && offset + size > object->size()) [[unlikely]] return kEinval;
  if (((va + size - 1) >> 12) >= device_.config().max_pfn) [[unlikely]] return kEinval;
  return 0;
}

uint64_t AmdCoreGemFile::find_index_locked(uint64_t page) const {
  // The first mapping whose last page is at or after `page` (they are sorted by start and do not overlap, so also by last).
  const ArrayView<const AmdGemMapping> all = mappings_.view();
  uint64_t lo = 0, hi = all.size();
  while (lo < hi) {
    const uint64_t mid = lo + (hi - lo) / 2;
    if (all[mid].last < page) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo;
}

int AmdCoreGemFile::clear_range_locked(uint64_t start, uint64_t last) {
  const uint64_t first = find_index_locked(start);
  uint64_t end = first;
  while (end < mappings_.count() && mappings_[end].start <= last) ++end;
  if (first == end) return 0;
  const uint64_t count = end - first;
  // Everything this needs before anything changes: one more mapping when one range is split in two, a freed record per mapping.
  if (!mappings_.reserve(mappings_.count() + 1) || !freed_.reserve(freed_.count() + count)) [[unlikely]] return kEnomem;
  AmdGemMapping before = mappings_[first];
  AmdGemMapping after = mappings_[end - 1];
  const bool keep_before = before.start < start;
  const bool keep_after = after.last > last;
  for (uint64_t i = first; i < end; ++i) {
    const AmdGemMapping& m = mappings_[i];
    if (m.written == 0) continue;
    Freed f;
    f.start = m.start > start ? m.start : start;
    f.last = m.last < last ? m.last : last;
    (void)freed_.push_back(f);
  }
  for (uint64_t i = 0; i < count; ++i) (void)mappings_.remove_at(first);
  uint64_t at = first;
  if (keep_before) {
    before.last = start - 1;
    (void)mappings_.insert(at++, before);
  }
  if (keep_after) {
    after.offset += (last + 1 - after.start) << 12;
    after.start = last + 1;
    (void)mappings_.insert(at, after);
  }
  return 0;
}

int AmdCoreGemFile::pte_flags_locked(const AmdGemMapping& m, uint64_t* flags) {
  const AmdGemDeviceConfig& c = device_.config();
  const AmdCoreGemObject& o = *m.bo;
  const GemPlace place = o.place();
  MappingFlags request;
  request.readable = (m.flags & d::kAmdgpuVmPageReadable) != 0;
  request.writeable = (m.flags & d::kAmdgpuVmPageWriteable) != 0 && !o.readonly();
  request.executable = (m.flags & d::kAmdgpuVmPageExecutable) != 0;
  request.system = place == GemPlace::kGtt || place == GemPlace::kUserptr || place == GemPlace::kDoorbell;
  // System memory is snooped unless its CPU mapping is write-combined; doorbells are uncached.
  request.snooped = (place == GemPlace::kGtt || place == GemPlace::kUserptr) && (o.flags() & d::kAmdgpuGemCreateCpuGttUswc) == 0;
  request.tmz = (o.flags() & d::kAmdgpuGemCreateEncrypted) != 0;
  request.noalloc = (m.flags & d::kAmdgpuVmPageNoalloc) != 0;
  request.mtype = mtype_of_va_flags(m.flags);
  BufferKind kind;
  kind.coherent = (o.flags() & d::kAmdgpuGemCreateCoherent) != 0;
  kind.ext_coherent = (o.flags() & d::kAmdgpuGemCreateExtCoherent) != 0;
  kind.uncached = (o.flags() & d::kAmdgpuGemCreateUncached) != 0;
  kind.gfx12_dcc = (o.flags() & d::kAmdgpuGemCreateGfx12Dcc) != 0;
  kind.local_vram = place == GemPlace::kVram;
  bool resolved = false;
  for (uint32_t attempt = 0; attempt < 4; ++attempt) {
    const PteError e = user_pte_flags(c.generation, c.gc, request, kind, c.gc12_1, flags, resolved);
    switch (e) {
      case PteError::kNone:
        return 0;
      case PteError::kGc9_4Locality: {
        const Optional<Mtype> mtype = platform_.resolve_gc9_4_mtype(&o, request.mtype);
        if (!mtype.has_value()) [[unlikely]] return kEinval;
        request.mtype = mtype.value();
        resolved = true;
        break;
      }
      case PteError::kBadMtype:
        request.mtype = Mtype::kNc;   // a type the generation has not: the default, as the PTE code of each generation reads it
        break;
      case PteError::kNoallocRefused:
        request.noalloc = false;      // the generation has no NOALLOC bit: the request is dropped
        break;
      default:
        return kEinval;
    }
  }
  return kEinval;
}

int AmdCoreGemFile::write_mapping_locked(AmdGemMapping& m, bool* changed) {
  if (!vm_.ready()) return 0;   // no tables yet: written at the next update after the VM is up
  const AmdGemDeviceConfig& c = device_.config();
  const uint8_t va_bits = c.profile.va_bits;
  const uint64_t bytes = (m.last - m.start + 1) * gem::kPage;
  const uint64_t va = va_canonical(m.start << 12, va_bits);
  if (m.written != 0) {
    (void)vm_.unmap(va, bytes);
    m.written = 0;
    *changed = true;
  }
  if (!m.bo) {
    // A PRT range: every page reads as zero and drops writes (9.5).
    const Optional<uint64_t> entry = prt_entry(c.generation);
    if (!entry.has_value()) [[unlikely]] return kEinval;
    for (uint64_t at = 0; at < bytes; at += gem::kPage) {
      const VmError e = vm_.map(va + at, 0, gem::kPage, entry.value());
      if (e != VmError::kNone) [[unlikely]] {
        if (at != 0) (void)vm_.unmap(va, at);
        return vm_errno(e);
      }
    }
    *changed = true;
    m.written = 1;
    return 0;
  }
  AmdCoreGemObject& o = *m.bo;
  switch (o.place()) {
    case GemPlace::kNone:
      return 0;   // no memory yet (an unpinned user buffer, GDS before a submission): written once it has some
    case GemPlace::kCpu:
    case GemPlace::kGds:
    case GemPlace::kGws:
    case GemPlace::kOa:
      // Memory the GPU does not reach through its page tables: the range stays without entries, so an access faults.
      m.written = o.generation();
      return 0;
    default:
      break;
  }
  uint64_t flags = 0;
  int r = pte_flags_locked(m, &flags);
  if (r != 0) [[unlikely]] return r;
  List<GemSegment> segments(allocator_);
  if (!o.segments(m.offset, bytes, segments)) [[unlikely]] return kEnomem;
  uint64_t done = 0;
  for (const GemSegment& s : segments.view()) {
    uint64_t physical = s.address;
    if (s.place == GemPlace::kVram) physical = c.vram_base_offset + s.address;
    if (s.place == GemPlace::kDoorbell) physical = c.doorbell_bus + s.address;
    const VmError e = vm_.map(va + done, physical, s.bytes, flags);
    if (e != VmError::kNone) [[unlikely]] {
      if (done != 0) (void)vm_.unmap(va, done);
      return vm_errno(e);
    }
    done += s.bytes;
  }
  *changed = true;
  m.written = o.generation();
  return 0;
}

int AmdCoreGemFile::update_locked(bool write, bool all, const AmdCoreGemObject* only) {
  const uint8_t va_bits = device_.config().profile.va_bits;
  bool changed = false;
  if (vm_.ready()) {
    for (const Freed& f : freed_.view()) {
      (void)vm_.unmap(va_canonical(f.start << 12, va_bits), (f.last - f.start + 1) * gem::kPage);
      changed = true;
    }
  }
  freed_.clear();
  int first = 0;
  if (write) {
    for (AmdGemMapping& m : mappings_.view()) {
      if (!all && m.bo.get() != only) continue;
      const uint32_t generation = m.bo ? m.bo->generation() : 1;
      if (m.written == generation) continue;
      const int r = write_mapping_locked(m, &changed);
      if (r != 0 && first == 0) first = r;
    }
  }
  if (changed) {
    __atomic_add_fetch(&tlb_seq_, 1u, __ATOMIC_ACQ_REL);
    platform_.flush_tlb();
  }
  return first;
}

int AmdCoreGemFile::validate_locked(AmdCoreGemObject& o) {
  if (o.userptr()) {
    if (o.place() != GemPlace::kNone) return 0;
    List<uint64_t> pages(allocator_);
    const bool anon_only = (o.userptr_flags_ & d::kAmdgpuGemUserptrAnononly) != 0;
    const int r = platform_.pin_user_pages(o.userptr_address(), o.size(), !o.readonly(), anon_only, pages);
    if (r != 0) [[unlikely]] return r;
    if (pages.count() != o.size() / gem::kPage) [[unlikely]] {
      platform_.unpin_user_pages(pages.view(), false);
      return kEfault;
    }
    (void)o.placement_.pages.swap(pages);
    o.placement_.place = GemPlace::kUserptr;
    o.pinner_ = &platform_;
    ++o.generation_;
    if (o.generation_ == 0) o.generation_ = 1;
    return 0;
  }
  const GemPlace place = o.place();
  const uint32_t allowed = o.allowed_domains();
  const uint32_t preferred = o.preferred_domains();
  if (o.pinned()) return 0;   // a pinned buffer stays where its pin put it
  const bool in_allowed =
      place != GemPlace::kNone && ((gem_place_domain(place) & allowed) != 0 || (place == GemPlace::kCpu && allowed == 0));
  if (in_allowed) {
    // A buffer an eviction moved away goes back where it prefers to be when there is room, without evicting anything for it.
    const bool in_preferred = (gem_place_domain(place) & preferred) != 0 || (place == GemPlace::kCpu && preferred == 0);
    if (!o.evicted() || in_preferred) return 0;
    if (device_.move(o, preferred, false, this, false) == 0) {
      kernel::ScopedMutex hold(device_.lock_);
      o.evicted_ = false;
    }
    return 0;
  }
  int r = device_.move(o, preferred, false, this);
  if (r != 0 && preferred != allowed) r = device_.move(o, allowed, false, this);
  if (r == 0 && o.evicted()) {
    kernel::ScopedMutex hold(device_.lock_);
    o.evicted_ = (gem_place_domain(o.placement_.place) & preferred) == 0;
  }
  return r;
}

int AmdCoreGemFile::validate(AmdCoreGemObject& object, bool hold) {
  kernel::ScopedMutex locked(lock_);
  const int r = validate_locked(object);
  if (r != 0) [[unlikely]] return r;
  {
    kernel::ScopedMutex device(device_.lock_);
    device_.touch_locked(object);
    if (hold) ++object.holds_;
  }
  const int written = update_locked(true, false, &object);
  if (written != 0 && hold) [[unlikely]] device_.unhold(object);
  return written;
}

int AmdCoreGemFile::pin(AmdCoreGemObject& o, uint32_t domains) {
  kernel::ScopedMutex locked(lock_);
  if (o.userptr()) [[unlikely]] return kEperm;
  if (o.owner() != this || (domains & (d::kAmdgpuGemDomainCpu | d::kAmdgpuGemDomainGtt | d::kAmdgpuGemDomainVram)) == 0) [[unlikely]] {
    return kEinval;
  }
  if (o.pinned()) {
    // Nested pins must agree with where the first one put it.
    if ((gem_place_domain(o.place()) & domains) == 0) [[unlikely]] return kEinval;
  } else {
    const int r = device_.move(o, domains, false, this);
    if (r != 0) [[unlikely]] return r;
  }
  {
    kernel::ScopedMutex device(device_.lock_);
    ++o.pins_;
    o.evicted_ = false;
    device_.touch_locked(o);
  }
  return update_locked(true, false, &o);
}

int AmdCoreGemFile::unpin(AmdCoreGemObject& o) {
  kernel::ScopedMutex locked(lock_);
  kernel::ScopedMutex device(device_.lock_);
  if (o.pins_ == 0) [[unlikely]] return kEinval;
  --o.pins_;
  return 0;
}

int AmdCoreGemFile::commit() {
  kernel::ScopedMutex hold(lock_);
  int first = 0;
  for (AmdGemMapping& m : mappings_.view()) {
    if (!m.bo || m.bo->place() != GemPlace::kNone) continue;
    const int r = validate_locked(*m.bo);
    if (r != 0 && first == 0) first = r;
  }
  const int r = update_locked(true, true, nullptr);
  return first != 0 ? first : r;
}

bool AmdCoreGemFile::range_mapped(uint64_t va, uint64_t bytes) const {
  const Optional<uint64_t> folded = va_fold(va, device_.config().profile.va_bits);
  if (!folded) [[unlikely]] return false;
  const uint64_t page = *folded >> 12;
  kernel::ScopedMutex hold(lock_);
  const ArrayView<const AmdGemMapping> all = mappings_.view();
  const uint64_t at = find_index_locked(page);
  if (at >= all.size()) return false;
  const AmdGemMapping& m = all[at];
  if (m.start > page || !m.bo) return false;
  // The end against the mapping's last byte, without forming an address that could wrap.
  const uint64_t room = (m.last + 1) * gem::kPage - *folded;
  return bytes <= room;
}

bool AmdCoreGemFile::mappings(List<AmdGemMapping>& out) const {
  kernel::ScopedMutex hold(lock_);
  for (const AmdGemMapping& m : mappings_.view()) {
    if (!out.push_back(m)) [[unlikely]] return false;
  }
  return true;
}

uint32_t AmdCoreGemFile::pending_frees() const {
  kernel::ScopedMutex hold(lock_);
  return static_cast<uint32_t>(freed_.count());
}

// --- CPU access ------------------------------------------------------------------------------------------------------------------------

int AmdCoreGemFile::mmap(uint64_t offset, uint64_t bytes, AmdGemRef* out, uint64_t* object_offset) {
  kernel::ScopedMutex hold(lock_);
  uint64_t start = 0;
  const void* object = bytes != 0 ? device_.find_mmap(offset, bytes, &start) : nullptr;
  if (object == nullptr) [[unlikely]] return kEinval;
  AmdGemRef found;
  for (const AmdGemRef& h : handles_.view()) {
    if (h.get() == object) {
      found = h;
      break;
    }
  }
  if (!found) [[unlikely]] return kEacces;
  if (found->userptr() || (found->flags() & d::kAmdgpuGemCreateNoCpuAccess) != 0) [[unlikely]] return kEperm;
  *out = found;
  *object_offset = offset - start;
  return 0;
}

int AmdCoreGemFile::cpu_fault(AmdCoreGemObject& o, uint64_t page_offset, CpuPage* out) {
  kernel::ScopedMutex hold(lock_);
  if (o.owner() != this) [[unlikely]] return kEacces;
  if (o.userptr() || (o.flags() & d::kAmdgpuGemCreateNoCpuAccess) != 0) [[unlikely]] return kEperm;
  if (page_offset >= o.size()) [[unlikely]] return kEinval;
  const uint32_t generation = o.generation();
  int r = 0;
  if (o.place() == GemPlace::kVram && !o.placement().visible) {
    // A pinned buffer cannot follow the CPU out of invisible VRAM: the access fails (SIGBUS for the process).
    if (o.pinned()) [[unlikely]] return kEfault;
    // The CPU reaches VRAM only through the BAR: into its visible part, else into system memory.
    r = device_.move(o, d::kAmdgpuGemDomainVram, true, this);
    if (r != 0) r = device_.move(o, d::kAmdgpuGemDomainGtt, false, this);
    if (r == 0) {
      kernel::ScopedMutex device(device_.lock_);
      ++device_.vram_cpu_page_faults_;
    }
  } else if (o.place() == GemPlace::kNone) {
    r = validate_locked(o);
  }
  if (r != 0) [[unlikely]] return r;
  if (o.generation() != generation) (void)update_locked(true, false, &o);
  const AmdGemDeviceConfig& c = device_.config();
  const uint64_t page = page_offset & ~kPageMask;
  CpuPage result;
  switch (o.place()) {
    case GemPlace::kVram:
      result.bus = c.fb_bar_bus + o.placement().offset + page;
      result.write_combined = true;
      break;
    case GemPlace::kDoorbell:
      result.bus = c.doorbell_bus + o.placement().offset + page;
      result.uncached = true;
      break;
    case GemPlace::kGtt:
    case GemPlace::kCpu: {
      List<GemSegment> s(allocator_);
      if (!o.segments(page, gem::kPage, s) || s.count() != 1) [[unlikely]] return kEnomem;
      result.bus = s[0].address;
      result.write_combined = (o.flags() & d::kAmdgpuGemCreateCpuGttUswc) != 0;
      break;
    }
    default:
      return kEinval;
  }
  *out = result;
  return 0;
}

// --- the ioctls ------------------------------------------------------------------------------------------------------------------------

int AmdCoreGemFile::gem_create(ByteView args) {
  namespace f = d::drm_amdgpu_gem_create;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  uint64_t flags = get(args, f::in_domain_flags);
  const uint64_t domains = get(args, f::in_domains);
  if ((flags & ~gem::kSettableMask) != 0) [[unlikely]] return kEinval;
  if ((domains & ~uint64_t{d::kAmdgpuGemDomainMask}) != 0) [[unlikely]] return kEinval;
  if (!gem_domains_valid(static_cast<uint32_t>(domains))) [[unlikely]] return kEinval;
  if (!device_.config().tmz && (flags & d::kAmdgpuGemCreateEncrypted) != 0) [[unlikely]] return kEinval;
  flags |= d::kAmdgpuGemCreateVramCleared;   // VRAM is always cleared
  if ((domains & (d::kAmdgpuGemDomainGds | d::kAmdgpuGemDomainGws | d::kAmdgpuGemDomainOa)) != 0) {
    if ((flags & d::kAmdgpuGemCreateVmAlwaysValid) != 0) [[unlikely]] return kEinval;   // these go through the BO list
    flags |= d::kAmdgpuGemCreateNoCpuAccess;
  }
  AmdCoreGemDevice::CreateRequest request;
  request.bytes = get(args, f::in_bo_size);
  request.alignment = get(args, f::in_alignment);
  request.domains = static_cast<uint32_t>(domains);
  request.owner = this;
  AmdGemRef object;
  for (;;) {
    request.flags = flags;
    const int r = device_.create(request, &object);
    if (r == 0) break;
    if ((flags & d::kAmdgpuGemCreateCpuAccessRequired) != 0) {
      flags &= ~uint64_t{d::kAmdgpuGemCreateCpuAccessRequired};
      continue;
    }
    if (request.domains == d::kAmdgpuGemDomainVram) {
      request.domains |= d::kAmdgpuGemDomainGtt;
      continue;
    }
    return r;
  }
  uint32_t handle = 0;
  {
    kernel::ScopedMutex hold(lock_);
    const int r = add_handle_locked(object, &handle);
    if (r != 0) [[unlikely]] return r;
  }
  args.first(f::kSize).fill(0);
  (void)uapi_put(args, f::out_handle, handle);
  return 0;
}

int AmdCoreGemFile::gem_mmap(ByteView args) {
  namespace f = d::drm_amdgpu_gem_mmap;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t handle = static_cast<uint32_t>(get(args, f::in_handle));
  args.first(f::kSize).fill(0);
  const AmdGemRef object = lookup(handle);
  if (!object) [[unlikely]] return kEnoent;
  if (object->userptr() || (object->flags() & d::kAmdgpuGemCreateNoCpuAccess) != 0) [[unlikely]] return kEperm;
  (void)uapi_put(args, f::out_addr_ptr, object->mmap_offset());
  return 0;
}

int AmdCoreGemFile::gem_userptr(ByteView args) {
  namespace f = d::drm_amdgpu_gem_userptr;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint64_t address = get(args, f::addr);
  const uint64_t size = get(args, f::size_);
  const uint32_t flags = static_cast<uint32_t>(get(args, f::flags));
  if (address == 0 || ((address | size) & kPageMask) != 0) [[unlikely]] return kEinval;
  if (!platform_.user_range_ok(address, size)) [[unlikely]] return kEfault;
  if ((flags & ~gem::kUserptrFlags) != 0) [[unlikely]] return kEinval;
  // Writable user memory needs the notifier that REGISTER installs.
  if ((flags & d::kAmdgpuGemUserptrReadonly) == 0 && (flags & d::kAmdgpuGemUserptrRegister) == 0) [[unlikely]] return kEacces;
  AmdGemRef object;
  int r = device_.create_userptr(address, size, flags, this, &object);
  if (r != 0) [[unlikely]] return r;
  kernel::ScopedMutex hold(lock_);
  if ((flags & d::kAmdgpuGemUserptrValidate) != 0) {
    r = validate_locked(*object);
    if (r != 0) [[unlikely]] return r;
  }
  uint32_t handle = 0;
  r = add_handle_locked(object, &handle);
  if (r != 0) [[unlikely]] return r;
  (void)uapi_put(args, f::handle, handle);
  return 0;
}

int AmdCoreGemFile::gem_wait_idle(ByteView args) {
  namespace f = d::drm_amdgpu_gem_wait_idle;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t handle = static_cast<uint32_t>(get(args, f::in_handle));
  const uint64_t timeout_ns = get(args, f::in_timeout);
  List<AmdFenceRef> fences(allocator_);
  {
    kernel::ScopedMutex hold(lock_);
    const AmdGemRef object = lookup_locked(handle);
    if (!object) [[unlikely]] return kEnoent;
    if (!object->reservation().collect(FenceUsage::kRead, fences)) [[unlikely]] return kEnomem;
  }
  // An absolute CLOCK_MONOTONIC time in ns; past INT64_MAX: no limit; 0 or a time already past: only look.
  const uint64_t deadline = timeout_ns > kInt64Max ? AmdCoreFence::kForever : timeout_ns / 1000;
  const bool idle = amd_wait_all(fences.view(), deadline, device_.time());
  args.first(f::kSize).fill(0);
  (void)uapi_put(args, f::out_status, idle ? 0u : 1u);
  return 0;
}

int AmdCoreGemFile::gem_metadata(ByteView args) {
  namespace f = d::drm_amdgpu_gem_metadata;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  const AmdGemRef object = lookup_locked(static_cast<uint32_t>(get(args, f::handle)));
  if (!object) [[unlikely]] return kEnoent;
  AmdCoreGemObject& o = *object;
  const uint32_t op = static_cast<uint32_t>(get(args, f::op));
  const ByteView data = args.subview(f::data_data.offset, gem::kMetadataBytes);
  if (op == d::kAmdgpuGemMetadataOpGetMetadata) {
    (void)uapi_put(args, f::data_tiling_info, o.tiling_flags_);
    const ConstByteView stored = o.metadata_.view();
    if (stored.size() != 0) (void)data.first(stored.size()).copy_from(stored);
    (void)uapi_put(args, f::data_data_size_bytes, stored.size());
    (void)uapi_put(args, f::data_flags, o.metadata_flags_);
    return 0;
  }
  if (op == d::kAmdgpuGemMetadataOpSetMetadata) {
    const uint64_t bytes = get(args, f::data_data_size_bytes);
    if (bytes > gem::kMetadataBytes) [[unlikely]] return kEinval;
    const uint64_t tiling = get(args, f::data_tiling_info);
    // SI to Carrizo have tile splits 0 to 6 only.
    if (device_.config().family <= d::kAmdgpuFamilyCz &&
        tiling_get(tiling, d::kAmdgpuTilingTileSplitShift, d::kAmdgpuTilingTileSplitMask) > 6) [[unlikely]] {
      return kEinval;
    }
    o.tiling_flags_ = tiling;
    if (bytes == 0) {
      o.metadata_.clear();
      return 0;
    }
    const uint64_t have = o.metadata_.size();
    if (bytes > have && !o.metadata_.reserve_more(bytes - have)) [[unlikely]] return kEnomem;   // the old metadata stays
    o.metadata_.clear();
    (void)o.metadata_.append(ConstByteView(data).first(bytes));
    o.metadata_flags_ = get(args, f::data_flags);
    return 0;
  }
  return 0;   // any other operation does nothing (and succeeds), as in the reference
}

int AmdCoreGemFile::gem_op(ByteView args) {
  namespace f = d::drm_amdgpu_gem_op;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  if (get(args, f::padding) != 0) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  const AmdGemRef object = lookup_locked(static_cast<uint32_t>(get(args, f::handle)));
  if (!object) [[unlikely]] return kEnoent;
  AmdCoreGemObject& o = *object;
  const uint64_t value = get(args, f::value);
  switch (get(args, f::op)) {
    case d::kAmdgpuGemOpGetGemCreateInfo: {
      namespace c = d::drm_amdgpu_gem_create_in;
      uint8_t info[c::kSize] = {};
      const ByteView view(info, c::kSize);
      (void)uapi_put(view, c::bo_size, o.size());
      (void)uapi_put(view, c::alignment, o.alignment());
      (void)uapi_put(view, c::domains, o.preferred_domains());
      (void)uapi_put(view, c::domain_flags, o.flags());
      if (!platform_.copy_to_user(value, view)) [[unlikely]] return kEfault;
      return 0;
    }
    case d::kAmdgpuGemOpSetPlacement: {
      if (o.userptr()) [[unlikely]] return kEperm;
      // Takes effect when the buffer is next validated (a submission, a CPU access): it may stay where it is if that is allowed.
      o.preferred_ = static_cast<uint32_t>(value) & (d::kAmdgpuGemDomainVram | d::kAmdgpuGemDomainGtt | d::kAmdgpuGemDomainCpu);
      o.allowed_ = o.preferred_ == d::kAmdgpuGemDomainVram ? o.preferred_ | d::kAmdgpuGemDomainGtt : o.preferred_;
      return 0;
    }
    case d::kAmdgpuGemOpGetMappingInfo: {
      namespace e = d::drm_amdgpu_gem_vm_entry;
      const uint64_t room = get(args, f::num_entries);
      if (room > kIntMax / e::kSize) [[unlikely]] return kEinval;
      // Room only for what there is to report (the caller's count may be far larger than the buffer's mappings).
      uint64_t present = 0;
      for (const AmdGemMapping& m : mappings_.view()) present += m.bo.get() == &o;
      const uint64_t kept = present < room ? present : room;
      ByteBuffer entries(allocator_);
      if (!entries.put_zeros(kept * e::kSize)) [[unlikely]] return kEnomem;
      const ByteView out = entries.writable_view();
      const uint8_t va_bits = device_.config().profile.va_bits;
      uint64_t found = 0;
      // The mappings whose entries are written first, then the ones still pending (the reference's valid and invalid lists).
      for (uint32_t pass = 0; pass < 2; ++pass) {
        for (const AmdGemMapping& m : mappings_.view()) {
          if (m.bo.get() != &o || (m.written != 0) != (pass == 0)) continue;
          if (found < kept) {
            const ByteView entry = out.subview(found * e::kSize, e::kSize);
            (void)uapi_put(entry, e::addr, va_canonical(m.start << 12, va_bits));
            (void)uapi_put(entry, e::size_, (m.last - m.start + 1) * gem::kPage);
            (void)uapi_put(entry, e::offset, m.offset);
            (void)uapi_put(entry, e::flags, m.flags);
          }
          ++found;
        }
      }
      int r = 0;
      if (found > 0 && found <= room && !platform_.copy_to_user(value, ConstByteView(out).first(found * e::kSize))) [[unlikely]] {
        r = kEfault;
      }
      (void)uapi_put(args, f::num_entries, found);
      return r;
    }
    default:
      return kEinval;
  }
}

int AmdCoreGemFile::gem_list_handles(ByteView args) {
  namespace f = d::drm_amdgpu_gem_list_handles;
  namespace e = d::drm_amdgpu_gem_list_handles_entry;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint64_t room = get(args, f::num_entries);
  kernel::ScopedMutex hold(lock_);
  uint64_t count = 0;
  for (const AmdGemRef& h : handles_.view()) count += h ? 1u : 0u;
  if (room < count || count == 0) {
    (void)uapi_put(args, f::num_entries, count);
    return 0;
  }
  ByteBuffer entries(allocator_);
  if (!entries.put_zeros(count * e::kSize)) [[unlikely]] return kEnomem;
  const ByteView out = entries.writable_view();
  uint64_t index = 0;
  const ArrayView<const AmdGemRef> all = handles_.view();
  for (uint64_t i = 0; i < all.size(); ++i) {
    if (!all[i]) continue;
    const AmdCoreGemObject& o = *all[i];
    const ByteView entry = out.subview(index * e::kSize, e::kSize);
    (void)uapi_put(entry, e::gem_handle, i + 1);
    (void)uapi_put(entry, e::flags, 0);   // nothing is imported: there is no dma-buf import yet
    (void)uapi_put(entry, e::size_, o.size());
    (void)uapi_put(entry, e::preferred_domains, o.preferred_domains());
    (void)uapi_put(entry, e::alloc_flags, o.flags() & gem::kSettableMask);
    (void)uapi_put(entry, e::alignment, o.alignment());
    ++index;
  }
  (void)uapi_put(args, f::num_entries, index);
  if (!platform_.copy_to_user(get(args, f::entries), out)) [[unlikely]] return kEfault;
  return 0;
}

int AmdCoreGemFile::gem_va(ByteView args) {
  namespace f = d::drm_amdgpu_gem_va;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const AmdGemDeviceConfig& c = device_.config();
  const uint8_t va_bits = c.profile.va_bits;
  uint64_t va = get(args, f::va_address);
  const uint64_t size = get(args, f::map_size);
  const uint64_t offset = get(args, f::offset_in_bo);
  const uint32_t flags = static_cast<uint32_t>(get(args, f::flags));
  const uint32_t op = static_cast<uint32_t>(get(args, f::operation));
  const uint32_t syncobj_out = static_cast<uint32_t>(get(args, f::vm_timeline_syncobj_out));
  const uint64_t point = get(args, f::vm_timeline_point);
  const uint32_t inputs = static_cast<uint32_t>(get(args, f::num_syncobj_handles));

  if (va < gem::kVaReservedBottom) [[unlikely]] return kEinval;
  if (va_bits < 32 || va_bits > 63) [[unlikely]] return kEinval;
  if (va >= va_hole_start(va_bits) && va < va_hole_end(va_bits)) [[unlikely]] return kEinval;
  va &= (uint64_t{1} << va_bits) - 1;
  const uint64_t vm_bytes = c.max_pfn << 12;
  const uint64_t vm_size = vm_bytes > gem::kVaReservedTop ? vm_bytes - gem::kVaReservedTop : 0;
  if (va > ~uint64_t{0} - size || va + size > vm_size) [[unlikely]] return kEinval;
  if ((flags & ~gem::kVaValidFlags) != 0 && (flags & ~gem::kVaPrtFlags) != 0) [[unlikely]] return kEinval;
  if (op < d::kAmdgpuVaOpMap || op > d::kAmdgpuVaOpReplace) [[unlikely]] return kEinval;
  if ((flags & d::kAmdgpuVmDelayUpdate) != 0 && syncobj_out != 0) [[unlikely]] return kEinval;

  AmdGemRef object;
  if (op != d::kAmdgpuVaOpClear && (flags & d::kAmdgpuVmPagePrt) == 0) {
    object = lookup(static_cast<uint32_t>(get(args, f::handle)));
    if (!object) [[unlikely]] return kEnoent;
  }
  IAmdSyncObjects* sync = platform_.sync_objects();
  // The input sync objects: each must exist and have a fence, which is waited for before the VM changes.
  // The handle array is read in chunks, never copied whole (its count comes from the caller). The first walk only reads, so an
  // unreadable array is EFAULT before any handle is looked at, as when the whole array is copied first.
  constexpr uint64_t kChunk = 64;
  const uint64_t array = get(args, f::input_fence_syncobj_handles);
  uint8_t chunk[kChunk * 4];
  for (uint32_t walk = 0; walk < 2 && inputs != 0; ++walk) {
    for (uint64_t done = 0; done < inputs;) {
      const uint64_t n = inputs - done < kChunk ? inputs - done : kChunk;
      const ByteView view(chunk, n * 4);
      if (array > ~uint64_t{0} - done * 4 || !platform_.copy_from_user(array + done * 4, view)) [[unlikely]] return kEfault;
      if (walk == 1) {
        for (uint64_t i = 0; i < n; ++i) {
          const uint32_t h = static_cast<uint32_t>(chunk[i * 4]) | static_cast<uint32_t>(chunk[i * 4 + 1]) << 8 |
                             static_cast<uint32_t>(chunk[i * 4 + 2]) << 16 | static_cast<uint32_t>(chunk[i * 4 + 3]) << 24;
          if (h == 0) [[unlikely]] return kEinval;
          AmdFenceRef fence;
          const int r = sync != nullptr ? sync->find_fence(h, 0, &fence) : kEnoent;
          if (r != 0) [[unlikely]] return r;
          if (fence) (void)fence->wait(AmdCoreFence::kForever, device_.time());
        }
      }
      done += n;
    }
  }
  if (syncobj_out != 0 && (sync == nullptr || !sync->exists(syncobj_out))) [[unlikely]] return kEnoent;

  int r = 0;
  {
    kernel::ScopedMutex hold(lock_);
    const uint64_t first = va >> 12;
    switch (op) {
      case d::kAmdgpuVaOpMap:
      case d::kAmdgpuVaOpReplace: {
        r = verify_locked(object.get(), va, offset, size);
        if (r != 0) [[unlikely]] break;
        const uint64_t last = first + (size - 1) / gem::kPage;
        AmdGemMapping m;
        m.start = first;
        m.last = last;
        m.offset = offset;
        m.flags = flags;
        m.bo = object;
        if (op == d::kAmdgpuVaOpMap) {
          const uint64_t at = find_index_locked(first);
          if (at < mappings_.count() && mappings_[at].start <= last) [[unlikely]] {
            r = kEinval;   // overlaps an existing mapping
            break;
          }
        } else {
          if (!mappings_.reserve(mappings_.count() + 2)) [[unlikely]] {
            r = kEnomem;
            break;
          }
          r = clear_range_locked(first, last);
          if (r != 0) [[unlikely]] break;
        }
        const uint64_t at = find_index_locked(first);
        if (!mappings_.insert(at, m)) [[unlikely]] r = kEnomem;
        break;
      }
      case d::kAmdgpuVaOpUnmap: {
        uint64_t at = find_index_locked(first);
        // The mapping of this buffer (or the PRT range) that starts exactly there.
        while (at < mappings_.count() && mappings_[at].start == first && mappings_[at].bo.get() != object.get()) ++at;
        if (at >= mappings_.count() || mappings_[at].start != first || mappings_[at].bo.get() != object.get()) [[unlikely]] {
          r = kEnoent;
          break;
        }
        const AmdGemMapping& m = mappings_[at];
        if (m.written != 0) {
          Freed fr;
          fr.start = m.start;
          fr.last = m.last;
          if (!freed_.push_back(fr)) [[unlikely]] {
            r = kEnomem;
            break;
          }
        }
        (void)mappings_.remove_at(at);
        break;
      }
      case d::kAmdgpuVaOpClear:
        r = verify_locked(nullptr, va, 0, size);
        if (r == 0) r = clear_range_locked(first, first + (size - 1) / gem::kPage);
        break;
    }
    if (r != 0) [[unlikely]] return r;
    if ((flags & d::kAmdgpuVmDelayUpdate) == 0) {
      // A failed page-table write is not reported here: the mapping stays pending and the next submission writes it.
      (void)update_locked(op != d::kAmdgpuVaOpClear, false, object.get());
    }
  }
  if ((flags & d::kAmdgpuVmDelayUpdate) == 0 && syncobj_out != 0) {
    // The update is done (written by the CPU, TLB flushed): its fence is already signalled.
    const AmdFenceRef fence = amd_signaled_fence(allocator_);
    if (!fence) [[unlikely]] return kEnomem;
    r = sync->signal(syncobj_out, point, fence);
  }
  return r;
}

}  // namespace hardware::amd_core
