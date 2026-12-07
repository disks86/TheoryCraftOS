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
#include "Process/WindowsMemory.hpp"
#include "Process/WindowsSystem.hpp"
#include "Process/AddressSpace.hpp"
#include "Process/Objects.hpp"
#include "Process/WindowsFiles.hpp"
#include "Process/WindowsProcess.hpp"
#include "Process/WindowsThreads.hpp"
#include "Process/WindowsObjects.hpp"
#include "Process/WindowsStartup.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/Utf16.hpp"

namespace process::windowsabi {

namespace {

constexpr uint32_t kStatusSuccess = 0, kStatusInvalidHandle = 0xC0000008u, kStatusInvalidParameter = 0xC000000Du, kStatusAccessViolation = 0xC0000005u,
                   kStatusNoMemory = 0xC0000017u, kStatusConflictingAddresses = 0xC0000018u, kStatusUnableToFreeVm = 0xC000001Au, kStatusInvalidPageProtection = 0xC0000045u,
                   kStatusPartialCopy = 0x8000000Du, kStatusInvalidCid = 0xC000000Bu, kStatusInfoLengthMismatch = 0xC0000004u, kStatusInvalidInfoClass = 0xC0000003u,
                   kStatusProcessIsTerminating = 0xC000010Au, kStatusNotImplemented = 0xC0000002u,
                   kStatusBufferOverflow = 0x80000005u, kStatusNameTooLong = 0xC0000106u;
constexpr uint64_t kCurrentProcess = ~uint64_t{0};      // NtCurrentProcess()
constexpr uint32_t kMemCommit = 0x1000, kMemReserve = 0x2000, kMemDecommit = 0x4000, kMemRelease = 0x8000;
constexpr uint32_t kPageNoAccess = 0x01, kPageReadOnly = 0x02, kPageReadWrite = 0x04, kPageWriteCopy = 0x08, kPageExecute = 0x10, kPageExecuteRead = 0x20,
                   kPageExecuteReadWrite = 0x40, kPageExecuteWriteCopy = 0x80;
constexpr uint64_t kAllocationGranularity = 0x10000;
constexpr uint64_t kChunk = 2048;      // how much of another process's memory is moved at a time

// PAGE_* -> our permission bits. The no-cache and write-combine modifiers are not supported.
bool page_protection(uint32_t page, uint8_t* out) {
  if (page & ~uint32_t{0x7FF}) return false;
  if (page & 0x100) {      // PAGE_GUARD: the first access gets the page back with its protection and raises an exception (see guard_fault); until then nothing may touch it
    if ((page & 0xFF) == kPageNoAccess || (page & 0x600)) return false;
    uint8_t base = 0;
    if (!page_protection(page & 0xFF, &base)) return false;
    *out = 0;
    return true;
  }
  switch (page & 0xFF) {
    case kPageNoAccess: *out = 0; return true;
    case kPageReadOnly: *out = kProtRead; return true;
    case kPageReadWrite: *out = kProtRead | kProtWrite; return true;
    case kPageWriteCopy: *out = kProtRead; return true;      // (the first write copies the page: AddressSpace::break_copy_on_write)
    case kPageExecute: *out = kProtExecute; return true;
    case kPageExecuteRead: *out = kProtRead | kProtExecute; return true;
    case kPageExecuteReadWrite: *out = kProtRead | kProtWrite | kProtExecute; return true;
    case kPageExecuteWriteCopy: *out = kProtRead | kProtExecute; return true;
    default: return false;
  }
}
uint32_t page_constant(uint8_t protection) {
  switch (protection) {
    case 0: return kPageNoAccess;
    case kProtRead: return kPageReadOnly;
    case kProtRead | kProtWrite: return kPageReadWrite;
    case kProtWrite: return kPageReadWrite;
    case kProtExecute: return kPageExecute;
    case kProtRead | kProtExecute: return kPageExecuteRead;
    default: return kPageExecuteReadWrite;
  }
}

// The PAGE_* constant of the page, as the program asked for it (copy-on-write and the like); pages the loader mapped have only their permissions to go by.
uint32_t effective_protect(const AddressSpace& space, uint64_t address) {
  uint8_t prot = 0;
  PageAttributes attributes;
  if (!space.protection_at(address, &prot)) return 0;
  if (space.attributes_at(address, &attributes) && attributes.protect != 0) return attributes.protect;
  return page_constant(prot);
}

constexpr uint32_t kStatusAccessDenied = 0xC0000022u, kStatusFreeVmNotAtBase = 0xC000009Fu, kStatusMemoryNotAllocated = 0xC00000A0u, kStatusInvalidParameter3 = 0xC00000F1u,
                   kStatusInvalidParameter4 = 0xC00000F2u;
constexpr uint32_t kMemReplacePlaceholder = 0x4000, kMemReservePlaceholder = 0x40000, kMemTopDown = 0x100000, kMemWriteWatch = 0x200000;
constexpr uint32_t kMemCoalescePlaceholders = 0x1, kMemPreservePlaceholder = 0x2;      // (NtFreeVirtualMemory, with MEM_RELEASE)
// The end of the addresses a 64-bit program may allocate at: SYSTEM_BASIC_INFORMATION.MaximumUserModeAddress (0x7FFFFFFEFFFF) + 1.
constexpr uint64_t kUserLimit64 = 0x00007FFFFFFF0000ull;

// ---- the operations, on one process

void set_private_attributes(AddressSpace& space, uint64_t base, uint64_t size, uint32_t protect, uint32_t type, bool from_placeholder = false) {
  PageAttributes attributes;
  attributes.allocation_protect = protect;
  attributes.reserved = !(type & kMemCommit);
  attributes.protect = attributes.reserved ? kPageNoAccess : protect;
  attributes.placeholder = (type & kMemReservePlaceholder) != 0;
  attributes.from_placeholder = from_placeholder || attributes.placeholder;
  attributes.write_watch = (type & kMemWriteWatch) != 0;      // (its pages are unwritten: AddressSpace::set_attributes takes their write permission until the first write)
  space.set_attributes(base, size, attributes);
}

// Whether a page of [base, base + size) is a placeholder (only a replacement or a free with the placeholder flags may touch those).
bool range_has_placeholder(const AddressSpace& space, uint64_t base, uint64_t size) {
  AddressSpace::RegionInfo region;
  for (uint64_t i = space.region_index(base); space.region_at(i, &region) && region.base < base + size; ++i) {
    if (region.attributes.placeholder) return true;
  }
  return false;
}

// Pages of a view of a SEC_RESERVE section were committed: the section remembers, and the other views of it in this address space show them committed too (with the
// protection each view was made with).
void commit_in_section(AddressSpace& space, uint64_t base, uint64_t size) {
  ObjectManager* objects = system_objects();
  SharedMemory* owner = space.shared_at(base);
  const uint8_t* storage = space.storage_at(base);
  if (!objects || !owner || !storage || !objects->section_reserved(owner)) return;
  const uint64_t offset = objects->section_offset(owner, storage);
  objects->section_commit_pages(owner, offset, size);
  AddressSpace::ViewPart parts[16];
  const uint32_t count = space.views_of(owner, parts, 16);
  for (uint32_t i = 0; i < count && i < 16; ++i) {
    const uint64_t part_offset = objects->section_offset(owner, parts[i].storage);
    if (part_offset + parts[i].size <= offset || part_offset >= offset + size) continue;
    if (parts[i].base <= base && base < parts[i].base + parts[i].size && parts[i].base + parts[i].size >= base + size && part_offset <= offset) continue;      // (the view that was committed)
    const uint64_t from = part_offset > offset ? part_offset : offset;
    const uint64_t to = part_offset + parts[i].size < offset + size ? part_offset + parts[i].size : offset + size;
    const uint64_t at = parts[i].base + (from - part_offset);
    PageAttributes attributes;
    if (!space.attributes_at(at, &attributes) || !attributes.reserved) continue;
    uint8_t prot = 0;
    if (!page_protection(attributes.allocation_protect & 0xFF, &prot)) continue;
    if (space.protect(at, to - from, prot)) space.set_page_protect(at, to - from, attributes.allocation_protect, false);
  }
}

// Pages [base, base + size) of a view are to be committed: if the view is one of an extendable section, the section (and its file) grow to cover them. kStatusSuccess
// when they may be committed; STATUS_ACCESS_DENIED for a view of any other file (its pages are all there), STATUS_INVALID_PARAMETER for a protection the view does not
// allow, STATUS_CONFLICTING_ADDRESSES when the pages run past the view.
uint32_t commit_in_extendable_view(AddressSpace& space, uint64_t base, uint64_t size, uint32_t protect, const PageAttributes& view_attributes) {
  ObjectManager* objects = system_objects();
  SharedMemory* owner = space.shared_at(base);
  const uint8_t* storage = space.storage_at(base);
  if (!objects || !owner || !storage || !objects->section_extendable_owner(owner)) return kStatusAccessDenied;
  uint64_t view_base = 0, view_size = 0;
  if (!space.allocation_extent(base, &view_base, &view_size) || base + size > view_base + view_size) [[unlikely]] return kStatusConflictingAddresses;
  if (space.shared_at(base + size - AddressSpace::kPageSize) != owner) [[unlikely]] return kStatusConflictingAddresses;
  if (page_access(protect) & ~page_access(view_attributes.allocation_protect)) [[unlikely]] return kStatusInvalidParameter;
  const uint64_t offset = objects->section_offset(owner, storage);
  return objects->section_extend(owner, offset + size);
}

// `high`: the end of the addresses the allocation may lie in when the place is ours to choose (the zero bits of NtAllocateVirtualMemory, the highest address of
// NtAllocateVirtualMemoryEx), 0 for no limit; `low` and `alignment` (a power of two, or 0 for the granularity) narrow the choice further.
uint32_t vm_allocate(Process& target, uint64_t* base_io, uint64_t* size_io, uint32_t type, uint32_t protect, uint64_t high = 0, uint64_t low = 0, uint64_t alignment = 0) {
  if (type == (kMemReserve | 0x400000)) type = kMemReserve;      // MEM_PHYSICAL (address windowing): a plain reservation
  AddressSpace* space = target.address_space();
  uint64_t base = *base_io, size = *size_io;
  uint8_t prot = 0;
  constexpr uint32_t kMemReset = 0x80000, kMemResetUndo = 0x1000000;
  if (type & (kMemReset | kMemResetUndo)) {      // the contents of the pages may be dropped; nothing here keeps them, so the pages only have to exist
    if (!space || base == 0 || size == 0 || (type & ~uint32_t{kMemReset | kMemResetUndo})) return kStatusInvalidParameter;
    uint64_t reset_size = 0;
    const uint64_t reset_base = AddressSpace::round_down(base);
    if (!AddressSpace::round_up(size + (base - reset_base), &reset_size)) return kStatusInvalidParameter;
    if (!space->check(reset_base, reset_size, 0)) return kStatusConflictingAddresses;
    if (type & kMemReset) {      // the contents may be dropped: the memory of private pages goes back (they read as zeros, as Windows allows)
      PageAttributes existing;
      if (space->attributes_at(reset_base, &existing) && existing.type == PageAttributes::Private) space->discard(reset_base, reset_size);
    }
    *base_io = reset_base;
    *size_io = reset_size;
    return kStatusSuccess;
  }
  // MEM_LARGE_PAGES: a reservation and commit of whole large pages (2 MiB), which needs SeLockMemoryPrivilege. Large pages are not given to programs on this system,
  // so a well-formed request is refused as an unprivileged one is on Windows.
  constexpr uint32_t kMemLargePages = 0x20000000, kLargePage = 0x200000;
  if (type & kMemLargePages) [[unlikely]] {
    if ((type & (kMemCommit | kMemReserve)) != (kMemCommit | kMemReserve) || size == 0 || size % kLargePage != 0) return kStatusInvalidParameter;
    return 0xC0000061u;      // STATUS_PRIVILEGE_NOT_HELD
  }
  constexpr uint32_t kKnownTypes = kMemCommit | kMemReserve | kMemWriteWatch | kMemTopDown | kMemReservePlaceholder | kMemReplacePlaceholder;
  if (!(type & (kMemCommit | kMemReserve)) || (type & ~kKnownTypes)) [[unlikely]] return kStatusInvalidParameter;
  if ((type & kMemWriteWatch) && !(type & kMemReserve)) [[unlikely]] return kStatusInvalidParameter;      // MEM_WRITE_WATCH goes with MEM_RESERVE
  // A placeholder is reserved, inaccessible address space and nothing else; a replacement is a new reservation in exactly the place of one.
  if ((type & kMemReservePlaceholder) && ((type & ~uint32_t{kMemReserve | kMemReservePlaceholder | kMemTopDown}) != 0 || !(type & kMemReserve) || protect != kPageNoAccess)) [[unlikely]] {
    return kStatusInvalidParameter;
  }
  if ((type & kMemReplacePlaceholder) && (!(type & kMemReserve) || base == 0)) [[unlikely]] return kStatusInvalidParameter;
  if (!page_protection(protect, &prot)) [[unlikely]] return kStatusInvalidPageProtection;
  if (!space) [[unlikely]] return kStatusNoMemory;
  if (size == 0) [[unlikely]] return kStatusInvalidParameter;
  if ((protect & 0xFF) == kPageWriteCopy || (protect & 0xFF) == kPageExecuteWriteCopy) {      // private memory is not copy-on-write; only a view can be (committing into a view is checked below)
    PageAttributes existing;
    if (base == 0 || !space->attributes_at(AddressSpace::round_down(base), &existing) || (existing.type != PageAttributes::Mapped && existing.type != PageAttributes::Image)) return kStatusInvalidPageProtection;
  }
  if (!(type & kMemCommit)) prot = 0;      // reserved memory cannot be touched until it is committed
  uint64_t rounded = 0;
  if (base != 0) {
    // A new reservation starts on the allocation granularity (64 KiB) and covers every page of [base, base + size); committing works page by page.
    const uint64_t requested = base;
    base = (type & kMemReserve) && !(type & kMemReplacePlaceholder) ? requested & ~(kAllocationGranularity - 1) : AddressSpace::round_down(requested);
    uint64_t end = 0;
    if (size > ~uint64_t{0} - requested || !AddressSpace::round_up(requested + size, &end)) [[unlikely]] return kStatusInvalidParameter;
    rounded = end - base;
    if (base < AddressSpace::kWindowsLowest) [[unlikely]] return kStatusInvalidParameter;      // (the lowest 64 KiB are never given out)
    if (!space->is_32bit() && end > kUserLimit64) [[unlikely]] return kStatusInvalidParameter;      // beyond the user's addresses
    if (type & kMemReplacePlaceholder) {
      // Exactly one placeholder, the whole of it: it becomes an allocation of its own (fresh, zeroed pages) that can be turned back into a placeholder.
      uint64_t extent_base = 0, extent_size = 0;
      PageAttributes existing;
      if (!space->allocation_extent(base, &extent_base, &extent_size) || extent_base != base || extent_size != rounded || !space->attributes_at(base, &existing) ||
          !existing.placeholder) [[unlikely]] {
        return kStatusConflictingAddresses;
      }
      if (!space->unmap(base, rounded)) [[unlikely]] return kStatusNoMemory;
      if (!space->map(base, rounded, prot)) [[unlikely]] {
        if (space->map(base, rounded, 0)) set_private_attributes(*space, base, rounded, kPageNoAccess, kMemReserve | kMemReservePlaceholder);      // (the placeholder comes back)
        return kStatusNoMemory;
      }
      set_private_attributes(*space, base, rounded, protect, type & ~kMemReplacePlaceholder, true);
    } else if (space->check(base, rounded, 0)) {
      // Committing pages that were reserved earlier.
      if (type & kMemReserve) return kStatusConflictingAddresses;      // (the place is taken)
      if (range_has_placeholder(*space, base, rounded)) return kStatusConflictingAddresses;      // a placeholder is never committed: it has to be replaced
      PageAttributes existing;
      if (space->attributes_at(base, &existing) && existing.type == PageAttributes::Image) return kStatusAccessDenied;      // the pages of an image are never committed again
      if (space->attributes_at(base, &existing) && existing.type == PageAttributes::Mapped) {      // a view: a file's pages are already there; plain memory takes what the view allows
        if (existing.file_view) {
          // A reserved view of an extendable section (a file's SEC_RESERVE section, mapped with MEM_RESERVE): committing pages in it extends the section and the file
          // to the end of the committed pages, as Windows does. Any other view of a file has all its pages already.
          const uint32_t extended = commit_in_extendable_view(*space, base, rounded, protect, existing);
          if (extended != kStatusSuccess) return extended;
          if (!space->protect(base, rounded, prot) || !space->set_page_protect(base, rounded, protect, false)) return kStatusConflictingAddresses;
          commit_in_section(*space, base, rounded);
          *base_io = base;
          *size_io = rounded;
          return kStatusSuccess;
        }
        if (page_access(protect) & ~page_access(existing.allocation_protect)) return kStatusInvalidParameter;
        protect |= existing.allocation_protect & 0x200;      // (a no-cache view stays so)
      }
      if (!space->protect(base, rounded, prot) || !space->set_page_protect(base, rounded, protect, false)) return kStatusConflictingAddresses;
      if (existing.type == PageAttributes::Mapped) commit_in_section(*space, base, rounded);
    } else if (!space->map(base, rounded, prot)) {
      return kStatusConflictingAddresses;
    } else {
      set_private_attributes(*space, base, rounded, protect, type);
    }
  } else {
    if (!AddressSpace::round_up(size, &rounded)) [[unlikely]] return kStatusInvalidParameter;
    uint64_t at = 0;
    const bool top_down = (type & kMemTopDown) != 0;
    if (high != 0 || low != 0 || alignment > kAllocationGranularity) {
      // A place inside limits: the lowest that fits, or with MEM_TOP_DOWN the highest.
      const uint64_t from = low > AddressSpace::kWindowsLowest ? low : AddressSpace::kWindowsLowest;
      uint64_t to = space->is_32bit() ? AddressSpace::kWindowsHighest32 : kUserLimit64;
      if (high != 0 && high < to) to = high;
      const uint64_t align = alignment > kAllocationGranularity ? alignment : kAllocationGranularity;
      if (to <= from || !space->find_free_in(rounded, from, to, align, top_down, &at)) return kStatusNoMemory;
    } else if (space->is_32bit()) {
      // A 32-bit program: the lowest free place, or with MEM_TOP_DOWN the highest, as Windows chooses - a cursor that only moves up leaves the holes that frees make
      // behind it, and a long-running program walks to the top of its 2 GiB and fails while most of them are free.
      if (!space->find_free_windows32(rounded, top_down, &at)) return kStatusNoMemory;
    } else {
      const uint64_t hint = (target.mmap_cursor() + kAllocationGranularity - 1) & ~(kAllocationGranularity - 1);
      for (uint64_t probe = hint, attempt = 0;; ++attempt) {      // reservations begin on the allocation granularity: a free place that starts on it
        if (attempt >= 256 || !space->find_free(rounded, probe, &at)) return kStatusNoMemory;
        const uint64_t aligned = (at + kAllocationGranularity - 1) & ~(kAllocationGranularity - 1);
        if (aligned == at) break;
        probe = aligned;
      }
    }
    if (!space->map(at, rounded, prot)) return kStatusNoMemory;
    set_private_attributes(*space, at, rounded, protect, type);
    if (!space->is_32bit() && high == 0 && low == 0 && alignment <= kAllocationGranularity) target.set_mmap_cursor(at + rounded);
    base = at;
  }
  *base_io = base;
  *size_io = rounded;
  return kStatusSuccess;
}

// The allocation `address` lies in: where it starts, how long it is, and what its pages are.
struct Allocation {
  uint64_t base = 0, size = 0;
  PageAttributes attributes;
};
bool allocation_at(const AddressSpace& space, uint64_t address, Allocation* out) {
  return space.allocation_extent(address, &out->base, &out->size) && space.attributes_at(address, &out->attributes);
}

// Releases [base, base + size) of the private allocation `a` (which it lies in): the pages go, and what is left after the hole becomes an allocation of its own, as
// Windows cuts the allocation in two. With `preserve`, the pages become a placeholder (an allocation of their own) instead of free addresses.
uint32_t release_part(AddressSpace& space, const Allocation& a, uint64_t base, uint64_t size, bool preserve) {
  const uint64_t end = base + size, allocation_end = a.base + a.size;
  if (!space.unmap(base, size)) [[unlikely]] return kStatusNoMemory;
  if (end < allocation_end && base > a.base && !space.split_allocation(end, allocation_end - end)) [[unlikely]] return kStatusNoMemory;
  if (preserve) {
    if (!space.map(base, size, 0)) [[unlikely]] return kStatusNoMemory;
    set_private_attributes(space, base, size, kPageNoAccess, kMemReserve | kMemReservePlaceholder);
  }
  return kStatusSuccess;
}

uint32_t vm_free(Process& target, uint64_t* base_io, uint64_t* size_io, uint32_t type) {
  AddressSpace* space = target.address_space();
  if (!space) [[unlikely]] return kStatusNoMemory;
  const uint32_t placeholder_flags = type & (kMemCoalescePlaceholders | kMemPreservePlaceholder);
  const uint32_t action = type & ~(kMemCoalescePlaceholders | kMemPreservePlaceholder);
  if (placeholder_flags != 0 && (action != kMemRelease || placeholder_flags == (kMemCoalescePlaceholders | kMemPreservePlaceholder))) [[unlikely]] return kStatusInvalidParameter4;
  if (action != kMemRelease && action != kMemDecommit) [[unlikely]] return kStatusInvalidParameter;
  const uint64_t address = *base_io;
  uint64_t size = *size_io;
  const uint64_t base = AddressSpace::round_down(address);
  if (size != 0) {      // every page that [address, address + size) touches
    uint64_t end = 0;
    if (size > ~uint64_t{0} - address || !AddressSpace::round_up(address + size, &end)) [[unlikely]] return kStatusInvalidParameter;
    size = end - base;
  }
  if (base == 0 || base >= AddressSpace::kUserTop) [[unlikely]] return kStatusInvalidParameter;
  Allocation a;
  if (!allocation_at(*space, base, &a)) [[unlikely]] return kStatusMemoryNotAllocated;
  if (a.attributes.type != PageAttributes::Private) {
    // A view or an image (NtUnmapViewOfSection's): only all of it, asked for at its base, is let go of here. Its pages stay committed.
    if (action != kMemRelease || placeholder_flags != 0 || size != 0 || base != a.base) [[unlikely]] return kStatusInvalidParameter;
    if (!space->unmap(a.base, a.size)) [[unlikely]] return kStatusUnableToFreeVm;
    *base_io = a.base;
    *size_io = a.size;
    return kStatusSuccess;
  }
  if (size == 0 && base != a.base) [[unlikely]] return kStatusFreeVmNotAtBase;
  if (size != 0 && size > a.base + a.size - base && !(placeholder_flags & kMemCoalescePlaceholders)) [[unlikely]] return kStatusUnableToFreeVm;
  if (action == kMemDecommit) {
    // Size 0 at the base: the whole allocation (and the size stays 0, as Windows reports it).
    const uint64_t length = size != 0 ? size : a.size;
    if (range_has_placeholder(*space, base, length)) [[unlikely]] return kStatusConflictingAddresses;
    if (!space->protect(base, length, 0)) [[unlikely]] return kStatusUnableToFreeVm;      // decommitted pages become inaccessible, and their memory goes (committed again, they are zero)
    space->set_page_protect(base, length, kPageNoAccess, true);
    if (a.attributes.write_watch) (void)space->change_write_watch(base, length, AddressSpace::WriteWatchChange::Decommit);
    space->discard(base, length);
    *base_io = base;
    *size_io = size;
    return kStatusSuccess;
  }
  if (placeholder_flags & kMemCoalescePlaceholders) {
    // Placeholders next to each other, from the start of the first to the end of the last, become one.
    if (size == 0) [[unlikely]] return kStatusInvalidParameter3;
    if (base != a.base || !a.attributes.placeholder || size > ~uint64_t{0} - base) [[unlikely]] return kStatusConflictingAddresses;
    const uint64_t end = base + size;
    uint64_t at = base, pieces = 0;
    while (at < end) {
      Allocation piece;
      if (!allocation_at(*space, at, &piece) || piece.base != at || !piece.attributes.placeholder || piece.size > end - at) [[unlikely]] return kStatusConflictingAddresses;
      at += piece.size;
      ++pieces;
    }
    if (pieces < 2) [[unlikely]] return kStatusConflictingAddresses;
    if (!space->join_allocation(base, size, base)) [[unlikely]] return kStatusNoMemory;
    set_private_attributes(*space, base, size, kPageNoAccess, kMemReserve | kMemReservePlaceholder);      // (one run of pages again)
    *base_io = base;
    *size_io = size;
    return kStatusSuccess;
  }
  if (placeholder_flags & kMemPreservePlaceholder) {
    // Memory that replaced a placeholder becomes one again; a placeholder is split, the part freed becoming a placeholder of its own.
    if (!a.attributes.from_placeholder) [[unlikely]] return kStatusConflictingAddresses;
    if (size == 0) [[unlikely]] return kStatusInvalidParameter3;
    if (a.attributes.placeholder && base == a.base && size == a.size) [[unlikely]] return kStatusConflictingAddresses;      // (there is nothing to split off)
    const uint32_t status = release_part(*space, a, base, size, true);
    if (status != kStatusSuccess) [[unlikely]] return status;
    *base_io = base;
    *size_io = size;
    return kStatusSuccess;
  }
  if (size == 0) size = a.size;
  const uint32_t status = release_part(*space, a, base, size, false);
  if (status != kStatusSuccess) [[unlikely]] return status;
  *base_io = base;
  *size_io = size;
  return kStatusSuccess;
}

uint32_t vm_protect(Process& target, uint64_t* base_io, uint64_t* size_io, uint32_t protect, uint32_t* old_protect) {
  AddressSpace* space = target.address_space();
  uint8_t prot = 0;
  if (!page_protection(protect, &prot)) return kStatusInvalidPageProtection;
  if (!space) return kStatusNoMemory;
  uint64_t rounded = 0;
  const uint64_t base = AddressSpace::round_down(*base_io);
  if ((protect & 0xFF) == kPageWriteCopy || (protect & 0xFF) == kPageExecuteWriteCopy) {      // only a view can be copy-on-write
    PageAttributes existing;
    if (!space->attributes_at(base, &existing) || existing.type == PageAttributes::Private) return kStatusInvalidPageProtection;
  }
  {      // every page that [address, address + size) touches
    uint64_t end = 0;
    if (*size_io == 0 || *size_io > ~uint64_t{0} - *base_io || !AddressSpace::round_up(*base_io + *size_io, &end)) [[unlikely]] return kStatusInvalidParameter;
    rounded = end - base;
  }
  uint8_t old = 0;
  if (!space->protection_at(base, &old)) [[unlikely]] {      // (nothing there: the old protection reads PAGE_NOACCESS)
    *old_protect = kPageNoAccess;
    return kStatusConflictingAddresses;
  }
  {      // every page of the range has to be committed
    AddressSpace::RegionInfo region;
    for (uint64_t i = space->region_index(base); space->region_at(i, &region); ++i) {
      if (region.base + region.size <= base) continue;
      if (region.base >= base + rounded) break;
      if (region.attributes.protect != 0 && region.attributes.reserved) [[unlikely]] {
        *old_protect = kPageNoAccess;
        return 0xC000002Du;      // STATUS_NOT_COMMITTED
      }
    }
  }
  *old_protect = effective_protect(*space, base);
  PageAttributes attributes;
  if (space->attributes_at(base, &attributes) && attributes.type == PageAttributes::Mapped && (page_access(protect) & ~page_access(attributes.allocation_protect))) return kStatusInvalidParameter;
  if (attributes.type == PageAttributes::Mapped && !space->is_shared(base)) {      // a page of a view that already has a copy of its own is written to freely
    if (protect == kPageWriteCopy) { protect = kPageReadWrite; prot = kProtRead | kProtWrite; }
    else if (protect == kPageExecuteWriteCopy) { protect = kPageExecuteReadWrite; prot = kProtRead | kProtWrite | kProtExecute; }
  }
  if (attributes.type == PageAttributes::Image && attributes.copied) {      // a page of an image that was written to has a copy of its own
    if (protect == kPageWriteCopy) { protect = kPageReadWrite; prot = kProtRead | kProtWrite; }
    else if (protect == kPageExecuteWriteCopy) { protect = kPageExecuteReadWrite; prot = kProtRead | kProtWrite | kProtExecute; }
  } else if (attributes.type == PageAttributes::Image) {      // an image is never written through: asking for write gives copy-on-write
    if (protect == kPageReadWrite) { protect = kPageWriteCopy; prot = kProtRead; }
    else if (protect == kPageExecuteReadWrite) { protect = kPageExecuteWriteCopy; prot = kProtRead | kProtExecute; }
  }
  if (attributes.type == PageAttributes::Mapped) protect |= attributes.allocation_protect & 0x200;
  if (!space->protect(base, rounded, prot) || !space->set_page_protect(base, rounded, protect, false)) return kStatusConflictingAddresses;
  (void)space->change_write_watch(base, rounded, AddressSpace::WriteWatchChange::Latch);      // (a written watched page stays written through a decommit now)
  *base_io = base;
  *size_io = rounded;
  return kStatusSuccess;
}

void vm_query(Process& target, uint64_t address, uint8_t* out) {
  for (uint32_t i = 0; i < 48; ++i) out[i] = 0;
  auto put64 = [&](uint32_t at, uint64_t v) { for (uint32_t i = 0; i < 8; ++i) out[at + i] = uint8_t(v >> (8 * i)); };
  auto put32 = [&](uint32_t at, uint32_t v) { for (uint32_t i = 0; i < 4; ++i) out[at + i] = uint8_t(v >> (8 * i)); };
  AddressSpace* space = target.address_space();
  const uint64_t page = AddressSpace::round_down(address);
  uint64_t base = 0, size = 0;
  uint8_t protection = 0;
  if (space && space->region_extent(page, &base, &size) && space->protection_at(page, &protection)) {
    uint64_t allocation = 0, allocation_size = 0;
    if (!space->allocation_base(page, &allocation) && !space->allocation_extent(page, &allocation, &allocation_size)) allocation = base;
    PageAttributes attributes;
    const bool known = space->attributes_at(page, &attributes) && attributes.protect != 0;
    const uint32_t current = known ? attributes.protect : page_constant(protection);
    // The run of pages that look the same: neighbours of one allocation with the same permissions and attributes.
    // (what write watch keeps - whether a page was written, and the write permission it takes away until then - does not show)
    auto unwatched = [](PageAttributes a) { a.written = a.write_latched = false; return a; };
    const uint8_t watch_mask = attributes.write_watch ? uint8_t(~kProtWrite) : uint8_t(0xFF);
    uint64_t end = base + size, id = 0;
    AddressSpace::RegionInfo next;
    for (uint64_t i = space->region_index(base); space->region_at(i, &next); ++i) {
      if (next.base == base) { id = next.allocation; continue; }
      if (next.base < end) continue;
      if (next.base != end || next.allocation != id || (next.protection & watch_mask) != (protection & watch_mask) || !(unwatched(next.attributes) == unwatched(attributes))) break;
      end = next.base + next.size;
    }
    put64(0, page);
    put64(8, allocation);
    put32(16, known && attributes.allocation_protect ? attributes.allocation_protect : current);      // AllocationProtect
    put64(24, end - page);                     // RegionSize: to the end of this run of pages
    const bool reserved = known ? attributes.reserved : protection == 0;
    put32(32, reserved ? 0x2000 : 0x1000);     // State: MEM_RESERVE for pages nobody may touch, else MEM_COMMIT
    put32(36, reserved ? 0 : current);         // Protect
    put32(40, attributes.type == PageAttributes::Mapped ? 0x40000 : attributes.type == PageAttributes::Image ? 0x1000000 : 0x20000);      // Type: MEM_MAPPED, MEM_IMAGE, MEM_PRIVATE
  } else {
    // Free: up to the next mapped page (or the end of the program's addresses).
    uint64_t next = space && !space->is_32bit() && page < kUserLimit64 ? kUserLimit64 : AddressSpace::kUserTop;      // (the kernel's callers may ask past the limit)
    AddressSpace::RegionInfo region;
    for (uint64_t i = space ? space->region_index(page) : 0; space && space->region_at(i, &region); ++i) {
      if (region.base > page) { next = region.base; break; }
    }
    put64(0, page);
    put64(24, next - page);
    put32(32, 0x10000);      // MEM_FREE
    put32(36, 0x01);         // PAGE_NOACCESS
  }
}

constexpr uint32_t kStatusInvalidAddress = 0xC0000141u;
constexpr uint32_t kMemoryBasicInformation = 0, kMemoryMappedFilenameInformation = 2, kMemoryRegionInformation = 3, kMemoryImageInformation = 6;

// NtQueryVirtualMemory's other classes, for the page at `address` (48 bytes at most go to `out`):
// MemoryRegionInformation (MEMORY_REGION_INFORMATION): the allocation the page is in - its base and protection, its length, and the memory it is charged for (the committed
// pages of private memory; the pages of a view that are copy-on-write or were copied, a shared page being the section's).
// MemoryImageInformation (MEMORY_IMAGE_INFORMATION): the image the page is in (its base and the SizeOfImage of its headers), zeros for other memory.
// A free page is STATUS_INVALID_ADDRESS.
uint32_t vm_query_class(Process& target, uint64_t address, uint32_t klass, uint8_t* out) {
  for (uint32_t i = 0; i < 48; ++i) out[i] = 0;
  auto put64 = [&](uint32_t at, uint64_t v) { for (uint32_t i = 0; i < 8; ++i) out[at + i] = uint8_t(v >> (8 * i)); };
  auto put32 = [&](uint32_t at, uint32_t v) { for (uint32_t i = 0; i < 4; ++i) out[at + i] = uint8_t(v >> (8 * i)); };
  if (klass == kMemoryBasicInformation) {
    vm_query(target, address, out);
    return kStatusSuccess;
  }
  AddressSpace* space = target.address_space();
  const uint64_t page = AddressSpace::round_down(address);
  uint64_t base = 0, size = 0;
  PageAttributes attributes;
  if (!space || !space->allocation_extent(page, &base, &size) || !space->attributes_at(page, &attributes)) [[unlikely]] return kStatusInvalidAddress;
  uint64_t first = base;
  space->allocation_base(page, &first);
  if (klass == kMemoryRegionInformation) {
    uint64_t commit = 0;
    AddressSpace::RegionInfo region;
    for (uint64_t i = space->region_index(base); space->region_at(i, &region) && region.base < base + size; ++i) {
      const PageAttributes& a = region.attributes;
      const bool charged = a.type == PageAttributes::Private ? !a.reserved : (!a.reserved && (a.copied || (a.protect & 0xFF) == kPageWriteCopy || (a.protect & 0xFF) == kPageExecuteWriteCopy));
      commit += charged ? region.size : 0;
    }
    put64(0, first);                                                                           // AllocationBase
    put32(8, attributes.allocation_protect ? attributes.allocation_protect : effective_protect(*space, page));      // AllocationProtect
    put32(12, attributes.type == PageAttributes::Image ? 0x4u : attributes.file_view ? 0x2u : 0u);      // RegionType: MappedImage, MappedDataFile
    put64(16, base + size - first);                                                            // RegionSize
    put64(24, commit);                                                                         // CommitSize
    return kStatusSuccess;                                                                     // (PartitionId, NodePreference: 0)
  }
  // kMemoryImageInformation
  if (attributes.type != PageAttributes::Image) return kStatusSuccess;
  uint8_t header[4] = {}, image_size[4] = {};
  uint32_t nt_offset = 0, size_of_image = 0;
  if (space->read_privileged(first + 0x3C, ByteView(header, 4))) {
    for (uint32_t i = 0; i < 4; ++i) nt_offset |= uint32_t{header[i]} << (8 * i);
    if (nt_offset < 0x1000 && space->read_privileged(first + nt_offset + 0x50, ByteView(image_size, 4))) {      // IMAGE_NT_HEADERS.OptionalHeader.SizeOfImage (PE32 and PE32+)
      for (uint32_t i = 0; i < 4; ++i) size_of_image |= uint32_t{image_size[i]} << (8 * i);
    }
  }
  const uint64_t mapped = base + size - first;
  const uint64_t whole = (uint64_t{size_of_image} + AddressSpace::kPageSize - 1) & ~(AddressSpace::kPageSize - 1);
  put64(0, first);                                                       // ImageBase
  put64(8, size_of_image ? size_of_image : mapped);                      // SizeOfImage
  put32(16, size_of_image != 0 && mapped < whole ? 1u : 0u);             // ImageFlags: ImagePartialMap (a view of part of the image); executable, not signed
  return kStatusSuccess;
}


// The NT name of the file mapped at `address` in `target` (MemoryMappedFilenameInformation), as UTF-16LE characters in *out (no terminator):
// "\Device\HarddiskVolume1\Windows\System32\ntdll.dll". The file is the one behind the section of a shared view, the one a view of an image section was
// mapped from, the one a library was loaded from, or the program's own. STATUS_INVALID_ADDRESS for memory that is not a view of a file (private memory, free
// pages, a view of a section with no file).
uint32_t vm_mapped_file_name(Process& target, uint64_t address, ByteBuffer* out) {
  AddressSpace* space = target.address_space();
  const uint64_t page = AddressSpace::round_down(address);
  PageAttributes attributes;
  if (!space || !space->attributes_at(page, &attributes)) return kStatusInvalidAddress;
  if (attributes.type != PageAttributes::Image && !attributes.file_view) return kStatusInvalidAddress;
  uint64_t first = page;
  space->allocation_base(page, &first);
  allocators::IAllocator& allocator = target.files().allocator();
  String system(allocator), windows(allocator);
  ObjectManager* objects = system_objects();
  SharedMemory* shared = space->shared_at(page);
  bool found = shared && objects && objects->section_file_path_of_owner(shared, &system);
  found = found || target.view_file_path(first, &system);
  found = found || (target.module_host() && target.module_host()->module_file_at(page, &system));
  bool have_windows = false;
  if (found) {
    have_windows = filesystem::layout::windows_view_of(system.view(), &windows);
  } else {      // the program: its file is the ImagePathName of its parameters (a Win32 path), when the image is the one the PEB names
    uint64_t peb = 0, image_base = 0, parameters = 0;
    uint8_t name[16] = {};
    if (target.read_user_u64(target.gs_base() + 0x60, &peb) && peb != 0 && target.read_user_u64(peb + 0x10, &image_base) && image_base == first &&
        target.read_user_u64(peb + 0x20, &parameters) && target.read_user(parameters + 0x60, ByteView(name, 16))) {
      const uint32_t bytes = name[0] | (uint32_t{name[1]} << 8);
      uint64_t text_at = 0;
      for (uint32_t i = 0; i < 8; ++i) text_at |= uint64_t{name[8 + i]} << (8 * i);
      uint8_t text[2 * 520] = {};
      if (bytes != 0 && bytes <= sizeof(text) && target.read_user(text_at, ByteView(text, bytes))) {
        have_windows = util::append_utf8_from_utf16le(&windows, ConstByteView(text, bytes));
      }
    }
  }
  if (!have_windows || windows.size() < 3 || windows.view()[1] != ':') return kStatusInvalidAddress;
  out->clear();
  if (!util::append_utf16le(out, "\\Device\\HarddiskVolume1") || !util::append_utf16le(out, windows.view().without_prefix(2))) [[unlikely]] return kStatusNoMemory;
  return kStatusSuccess;
}

// How many bytes from `address` on lie in committed pages (readable or not: another program's memory is reached without its permissions).
uint64_t committed_prefix(AddressSpace& space, uint64_t address, uint64_t size) {
  uint64_t done = 0;
  while (done < size) {
    const uint64_t at = address + done;
    if (at < address || at >= AddressSpace::kUserTop) break;
    uint8_t protection = 0;
    if (!space.protection_at(at, &protection) || protection == 0) break;
    const uint64_t to_page_end = AddressSpace::kPageSize - (at & (AddressSpace::kPageSize - 1));
    done += to_page_end < size - done ? to_page_end : size - done;
  }
  return done;
}

// Whether [from, end) lies in one allocation made with MEM_WRITE_WATCH.
bool watched_range(const AddressSpace& space, uint64_t from, uint64_t end) {
  uint64_t base = 0, size = 0;
  PageAttributes attributes;
  return from < end && space.allocation_extent(from, &base, &size) && end <= base + size && space.attributes_at(from, &attributes) && attributes.write_watch;
}

// One step of NtGetWriteWatch: the pages of [from, end) written to since the last reset, as many as `out` holds (8 bytes each, *found of them); *next is where the scan
// stopped: `end`, or the page after the last one reported when `out` is full. With `reset` the writes to the pages scanned are forgotten. The range has to lie in one
// allocation made with MEM_WRITE_WATCH (STATUS_INVALID_PARAMETER).
uint32_t vm_write_watch_step(Process& target, uint64_t from, uint64_t end, bool reset, ByteView out, uint64_t* found, uint64_t* next) {
  AddressSpace* space = target.address_space();
  *found = 0;
  *next = from;
  if (!space) [[unlikely]] return kStatusNotImplemented;
  if (!watched_range(*space, from, end)) [[unlikely]] return kStatusInvalidParameter;
  const uint64_t capacity = out.size() / 8;
  uint64_t n = 0, at = from;
  AddressSpace::RegionInfo region;
  for (uint64_t i = space->region_index(from); at < end && n < capacity && space->region_at(i, &region); ++i) {
    const uint64_t region_end = region.base + region.size;
    if (region_end <= at) continue;
    const uint64_t stop = region_end < end ? region_end : end;
    if (!region.attributes.written) {
      at = stop;
      continue;
    }
    for (; at < stop && n < capacity; at += AddressSpace::kPageSize, ++n) {
      for (uint32_t k = 0; k < 8; ++k) out[n * 8 + k] = uint8_t(at >> (8 * k));
    }
  }
  if (reset && at > from && !space->reset_write_watch(from, at - from)) [[unlikely]] return kStatusNoMemory;
  *found = n;
  *next = at;
  return kStatusSuccess;
}

// NtResetWriteWatch on one process: the writes to the pages of [from, end), which must lie in one allocation made with MEM_WRITE_WATCH, are forgotten.
uint32_t vm_reset_write_watch(Process& target, uint64_t from, uint64_t end) {
  AddressSpace* space = target.address_space();
  if (!space) [[unlikely]] return kStatusNotImplemented;
  if (!watched_range(*space, from, end)) [[unlikely]] return kStatusInvalidParameter;
  return space->reset_write_watch(from, end - from) ? kStatusSuccess : kStatusNoMemory;
}

uint32_t vm_read(Process& target, uint64_t address, ByteView out, uint64_t* done) {
  AddressSpace* space = target.address_space();
  *done = 0;
  if (!space) return kStatusNoMemory;
  const uint64_t n = committed_prefix(*space, address, out.size());
  if (n > 0 && !space->read_privileged(address, out.first(n))) return kStatusAccessViolation;
  *done = n;
  return n == out.size() ? kStatusSuccess : kStatusPartialCopy;
}

// How many bytes from `address` on lie in pages that a write may change (read-write, copy-on-write, or the executable versions of those).
uint64_t writable_prefix(AddressSpace& space, uint64_t address, uint64_t size) {
  uint64_t done = 0;
  while (done < size) {
    const uint64_t at = address + done;
    if (at < address || at >= AddressSpace::kUserTop) break;
    PageAttributes attributes;
    if (!space.attributes_at(AddressSpace::round_down(at), &attributes)) break;
    if (attributes.protect != 0 && !attributes.reserved) {
      const uint32_t page = attributes.protect & 0xFF;
      if (page != kPageReadWrite && page != kPageWriteCopy && page != kPageExecuteReadWrite && page != kPageExecuteWriteCopy) break;
    } else {
      uint8_t protection = 0;
      if (!space.protection_at(at, &protection) || !(protection & kProtWrite)) break;
    }
    const uint64_t to_page_end = AddressSpace::kPageSize - (at & (AddressSpace::kPageSize - 1));
    done += to_page_end < size - done ? to_page_end : size - done;
  }
  return done;
}

uint32_t vm_write(Process& target, uint64_t address, ConstByteView in, uint64_t* done) {
  AddressSpace* space = target.address_space();
  *done = 0;
  if (!space) return kStatusNoMemory;
  const uint64_t n = writable_prefix(*space, address, in.size());
  if (n > 0 && !space->write_privileged(address, in.first(n))) return kStatusAccessViolation;
  *done = n;
  return n == in.size() ? kStatusSuccess : kStatusPartialCopy;
}

// The process a handle names for memory work: this one (*remote false), or another running program (its id in *pid).
// `rights` are the access rights (PROCESS_VM_OPERATION ...) a handle that was opened with an access mask needs, all of them at once; `any_of` instead asks for one of them.
uint32_t resolve(Process& p, uint64_t handle, bool* remote, uint64_t* pid, uint32_t rights = 0, bool any_of = false) {
  *remote = false;
  if (handle == kCurrentProcess) return kStatusSuccess;
  if (rights != 0) {
    bool lacks = false;
    if (any_of) lacks = process_handle_lacks(p, handle, rights);
    else for (uint32_t bit = 1; bit != 0; bit <<= 1) if ((rights & bit) && process_handle_lacks(p, handle, bit)) lacks = true;
    if (lacks) return 0xC0000022u;      // STATUS_ACCESS_DENIED
  }
  bool exited = false;
  uint32_t code = 0;
  uint64_t id = 0;
  if (!process_handle_info(p, handle, &exited, &code, &id)) return kStatusInvalidHandle;
  if (id == p.id()) return kStatusSuccess;
  if (exited) return kStatusProcessIsTerminating;
  if (!p.runtime()) return kStatusNotImplemented;
  *remote = true;
  *pid = id;
  return kStatusSuccess;
}

// The calling thread's stack as its TEB describes it (the 32-bit TEB for a thread of a 32-bit program): StackBase, StackLimit, DeallocationStack, and where StackLimit is.
struct ThreadStack {
  uint64_t teb = 0, base = 0, limit = 0, deallocation = 0, limit_at = 0;
  uint32_t width = 8;
};
bool own_stack(Process& process, ThreadStack* out) {
  if (!process.runtime()) return false;
  const Process::ThreadRecord* thread = process.find_thread(process.runtime()->current_thread_id());
  AddressSpace* space = process.address_space();
  if (!thread || thread->teb == 0 || !space) return false;
  const bool narrow = process.arch() == UserArch::X86_32;
  const uint64_t tib = narrow ? thread->teb + kWindowsTeb32Offset : thread->teb;
  out->teb = thread->teb;
  out->width = narrow ? 4 : 8;
  out->limit_at = tib + (narrow ? 0x08 : 0x10);
  uint8_t base_bytes[8] = {}, limit_bytes[8] = {}, dealloc_bytes[8] = {};
  if (!space->read_privileged(tib + (narrow ? 0x04 : 0x08), ByteView(base_bytes, out->width)) || !space->read_privileged(out->limit_at, ByteView(limit_bytes, out->width)) ||
      !space->read_privileged(tib + (narrow ? 0xE0C : 0x1478), ByteView(dealloc_bytes, out->width))) {
    return false;
  }
  for (uint32_t i = 0; i < 8; ++i) {
    out->base |= uint64_t{base_bytes[i]} << (8 * i);
    out->limit |= uint64_t{limit_bytes[i]} << (8 * i);
    out->deallocation |= uint64_t{dealloc_bytes[i]} << (8 * i);
  }
  return true;
}

// PAGE_GUARD was set on [base, base + size) by the calling thread. Inside its own stack, above its StackLimit, that cuts the stack short as on Windows: StackLimit moves
// up to the end of the guard pages, and the stack grows back down through them (guard_fault).
void guard_set_in_own_stack(Process& process, uint64_t base, uint64_t size) {
  ThreadStack stack;
  if (!own_stack(process, &stack)) return;
  const uint64_t end = base + size;
  if (base < stack.deallocation || end > stack.base || end <= stack.limit) return;
  uint8_t bytes[8];
  for (uint32_t i = 0; i < 8; ++i) bytes[i] = uint8_t(end >> (8 * i));
  process.address_space()->write_privileged(stack.limit_at, ConstByteView(bytes, stack.width));
}

}  // namespace

GuardResult guard_fault(Process& process, uint64_t teb, uint64_t address, bool write, ExceptionInfo* info) {
  AddressSpace* space = process.address_space();
  if (!space) return GuardResult::NotGuard;
  const uint64_t page = AddressSpace::round_down(address);
  PageAttributes attributes;
  if (!space->attributes_at(page, &attributes) || attributes.reserved || !(attributes.protect & 0x100)) return GuardResult::NotGuard;
  const uint32_t base_protect = attributes.protect & ~uint32_t{0x100};
  uint8_t prot = 0;
  if (!page_protection(base_protect, &prot) || !space->protect(page, AddressSpace::kPageSize, prot) || !space->set_page_protect(page, AddressSpace::kPageSize, base_protect, false)) return GuardResult::NotGuard;
  // The guard page of a thread's stack: the stack grows by one page, the page below becomes the guard.
  // The stack is the one the TEB describes: StackBase, DeallocationStack and StackLimit, in the 64-bit TEB (the GS base) or, for a thread of a 32-bit program, in
  // its 32-bit TEB after it (the stack its code runs on; the 64-bit TEB's fields describe its WoW64 CPU area: see WindowsStartup.cpp).
  const bool narrow = process.arch() == UserArch::X86_32;
  const uint64_t tib = narrow ? teb + kWindowsTeb32Offset : teb;
  const uint32_t width = narrow ? 4 : 8, base_at = narrow ? 0x04 : 0x08, limit_at = narrow ? 0x08 : 0x10, deallocation_at = narrow ? 0xE0C : 0x1478;
  uint8_t base_bytes[8] = {}, dealloc_bytes[8] = {};
  uint64_t stack_base = 0, deallocation = 0;
  if (teb != 0 && space->read_privileged(tib + base_at, ByteView(base_bytes, width)) && space->read_privileged(tib + deallocation_at, ByteView(dealloc_bytes, width))) {
    for (uint32_t i = 0; i < 8; ++i) { stack_base |= uint64_t{base_bytes[i]} << (8 * i); deallocation |= uint64_t{dealloc_bytes[i]} << (8 * i); }
  }
  if (deallocation != 0 && page >= deallocation && page < stack_base) {
    constexpr uint64_t kReserve = 2 * AddressSpace::kPageSize;      // the lowest pages of the stack are never committed: running into them is a stack overflow
    if (page < deallocation + kReserve) {
      *info = ExceptionInfo();
      info->code = 0xC00000FDu;      // STATUS_STACK_OVERFLOW
      return GuardResult::Exception;
    }
    const uint64_t next = page - AddressSpace::kPageSize;
    PageAttributes below;
    // (the page below becomes the guard whether it was only reserved or committed: a stack that was cut short by a guard page set inside it grows back through it)
    if (next >= deallocation + kReserve && space->attributes_at(next, &below) && below.type == PageAttributes::Private && !(below.protect & 0x100)) {
      if (space->protect(next, AddressSpace::kPageSize, 0)) space->set_page_protect(next, AddressSpace::kPageSize, base_protect | 0x100, false);      // (the guard page itself is committed but inaccessible)
    }
    uint8_t limit[8];
    for (uint32_t i = 0; i < 8; ++i) limit[i] = uint8_t(page >> (8 * i));
    space->write_privileged(tib + limit_at, ConstByteView(limit, width));      // StackLimit
    return GuardResult::Retry;
  }
  *info = ExceptionInfo();
  info->code = 0x80000001u;      // STATUS_GUARD_PAGE_VIOLATION
  info->count = 2;
  info->information[0] = write ? 1 : 0;
  info->information[1] = address;
  return GuardResult::Exception;
}

bool grow_own_stack(Process& process, uint64_t address, uint64_t size) {
  ThreadStack stack;
  if (size == 0 || process.abi() != SyscallAbi::Windows || !own_stack(process, &stack)) return false;
  const uint64_t low = AddressSpace::round_down(address);
  // (only the part of the calling thread's stack that is not committed yet: below StackLimit, inside its allocation)
  if (low >= stack.limit || address >= stack.base || low < stack.deallocation || stack.limit < AddressSpace::kPageSize) return false;
  // The guard page is the one below StackLimit: each step commits it and makes the next one the guard, down to the lowest page asked for. (guard_fault refuses the
  // last pages of the stack: the access then fails as an overflow would.)
  for (uint64_t page = AddressSpace::round_down(stack.limit) - AddressSpace::kPageSize;; page -= AddressSpace::kPageSize) {
    ExceptionInfo info;
    if (guard_fault(process, stack.teb, page, true, &info) != GuardResult::Retry) [[unlikely]] return false;
    if (page <= low) return true;
  }
}

uint32_t run_remote(Process& target, IProcessRuntime::RemoteOp& op) {
  if (target.exited()) return kStatusProcessIsTerminating;
  switch (op.kind) {
    case IProcessRuntime::RemoteOp::Read: return vm_read(target, op.address, op.out, &op.done);
    case IProcessRuntime::RemoteOp::Write: return vm_write(target, op.address, op.in, &op.done);
    case IProcessRuntime::RemoteOp::Allocate: return vm_allocate(target, &op.address, &op.size, op.type, op.protect, op.argument, op.stack_size, op.thread_id);
    case IProcessRuntime::RemoteOp::Free: return vm_free(target, &op.address, &op.size, op.type);
    case IProcessRuntime::RemoteOp::Protect: return vm_protect(target, &op.address, &op.size, op.protect, &op.old_protect);
    case IProcessRuntime::RemoteOp::Query: {      // (`type`: the information class; MemoryMappedFilenameInformation's name goes to `out`, `done` its size)
      if (op.type != kMemoryMappedFilenameInformation) return vm_query_class(target, op.address, op.type, op.info);
      ByteBuffer name(target.files().allocator());
      const uint32_t status = vm_mapped_file_name(target, op.address, &name);
      if (status != kStatusSuccess) return status;
      op.done = name.size();
      if (name.size() <= op.out.size()) op.out.first(name.size()).copy_from(name.view());
      return kStatusSuccess;
    }
    case IProcessRuntime::RemoteOp::GetWriteWatch: return vm_write_watch_step(target, op.address, op.size, op.type != 0, op.out, &op.done, &op.argument);      // (`type`: reset)
    case IProcessRuntime::RemoteOp::ResetWriteWatch: return vm_reset_write_watch(target, op.address, op.size);
    case IProcessRuntime::RemoteOp::CreateThread: return create_thread_in(target, op.address, op.argument, op.suspended, op.stack_size, op.size, op.done, &op.thread_id);      // (commit, reserve, address limit)
    case IProcessRuntime::RemoteOp::ThreadStatus: {
      const uint32_t status = thread_status_in(target, op.thread_id, &op.size);
      const Process::ThreadRecord* record = target.find_thread(op.thread_id);
      op.old_protect = record ? uint32_t(record->suspend_count) : 0;      // (the suspend count comes back here)
      return status;
    }
    case IProcessRuntime::RemoteOp::TerminateThread: return terminate_thread_in(target, op.thread_id, uint32_t(op.size));
    case IProcessRuntime::RemoteOp::ResumeThread: return resume_thread_in(target, op.thread_id, &op.size);
    case IProcessRuntime::RemoteOp::SuspendThread: return suspend_thread_in(target, op.thread_id, &op.size);
    case IProcessRuntime::RemoteOp::ReleaseThread: return release_debug_hold_in(target, op.thread_id);
    case IProcessRuntime::RemoteOp::GetContext: return context_in(target, op.thread_id, false, op.context, &op.type);      // (what the thread is comes back in `type`)
    case IProcessRuntime::RemoteOp::SetContext: return context_in(target, op.thread_id, true, op.context, &op.type);
    case IProcessRuntime::RemoteOp::Unmap: return unmap_view_in(target, op.address);
    case IProcessRuntime::RemoteOp::MapView: return map_view_in(target, uint32_t(op.thread_id), op.argument, &op.address, &op.size, op.protect, op.type & (0x100000u | 0x2000u), op.done, op.stack_size, op.cpu_time);      // (MEM_TOP_DOWN and MEM_RESERVE, the highest and lowest place, where the image is loaded)
    case IProcessRuntime::RemoteOp::TakeHandle: return take_object_handle_from(target, op);
    case IProcessRuntime::RemoteOp::Duplicate: return give_object_handle_in(target, op.type, op.argument, op.protect, op.suspended, &op.address, op.object);
    case IProcessRuntime::RemoteOp::Handles: op.done = handle_records(target, op.out); return kStatusSuccess;
    case IProcessRuntime::RemoteOp::ProcessInfo: {
      op.address = 0;
      target.read_user_u64(target.gs_base() + 0x60, &op.address);      // TEB.ProcessEnvironmentBlock
      op.wow64_peb = target.arch() == UserArch::X86_32 && op.address != 0 ? op.address + kWindowsPeb32Offset : 0;      // (the 32-bit PEB follows the PEB)
      for (uint32_t i = 0; i < 64; ++i) op.image[i] = target.image_information()[i];
      op.protect = target.priority_class;      // (the Win32 priority class)
      if (const Process::ThreadRecord* main_thread = target.find_thread(target.main_thread_id())) op.argument = main_thread->teb;      // (the TEB of its main thread)
      if (target.runtime()) target.runtime()->cpu_time(0, &op.cpu_time);
      op.create_time = target.create_time;
      const Process::IoCounters& io = target.io_counters;
      const uint64_t counters[6] = {Process::counted(io.read_operations), Process::counted(io.write_operations), Process::counted(io.other_operations),
                                    Process::counted(io.read_bytes), Process::counted(io.write_bytes), Process::counted(io.other_bytes)};
      for (uint32_t i = 0; i < 6; ++i) op.io[i] = counters[i];
      if (const AddressSpace* space = target.address_space()) { op.mapped_bytes = space->mapped_bytes(); op.resident_bytes = space->resident_bytes(); }
      return kStatusSuccess;
    }
  }
  return kStatusInvalidParameter;
}

namespace {
// Allocates in this process or (a handle to) another one; `high`, `low` and `alignment` limit where the place is chosen (see vm_allocate). For another process they travel
// in the RemoteOp fields an allocation has no use for otherwise: argument (high), stack_size (low) and thread_id (alignment).
uint32_t allocate_in(Process& process, bool remote, uint64_t pid, uint64_t* base, uint64_t* size, uint32_t type, uint32_t protect, uint64_t high, uint64_t low, uint64_t alignment) {
  if (!remote) return vm_allocate(process, base, size, type, protect, high, low, alignment);
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::Allocate;
  op.address = *base; op.size = *size; op.type = type; op.protect = protect;
  op.argument = high; op.stack_size = low; op.thread_id = alignment;
  const uint32_t status = process.runtime()->remote_operation(pid, op);
  *base = op.address; *size = op.size;
  return status;
}
}  // namespace

uint32_t zero_bits_limit(uint64_t zero_bits, uint64_t* high) {
  *high = 0;
  if (zero_bits >= 32) {
    const uint64_t top_bit = 63 - uint64_t(__builtin_clzll(zero_bits));
    *high = top_bit >= 46 ? 0 : uint64_t{2} << top_bit;      // (a mask that reaches the top of the user half limits nothing)
  } else if (zero_bits > 21) [[unlikely]] {
    return kStatusInvalidParameter3;
  } else if (zero_bits != 0) {
    *high = uint64_t{1} << (32 - zero_bits);
  }
  return kStatusSuccess;
}

// NtAllocateVirtualMemory(Process, PVOID* Base, ULONG_PTR ZeroBits, PSIZE_T Size, ULONG Type, ULONG Protect)
// ZeroBits: 1 to 21, how many of the high bits of a 32-bit address must be zero (the allocation ends below 1 << (32 - ZeroBits)); larger than 31 (a 64-bit caller), a mask whose
// leading zeros the address must keep (it ends below the mask's highest set bit, doubled).
uint32_t nt_allocate_virtual_memory(Process& process, const SyscallRequest& r) {
  uint64_t type = 0, protect = 0, base = 0, size = 0, pid = 0;
  bool remote = false;
  if (!argument(process, r, 4, &type) || !argument(process, r, 5, &protect)) return kStatusAccessViolation;
  const uint32_t resolved = resolve(process, r.args[0], &remote, &pid, 0x8);      // PROCESS_VM_OPERATION
  if (resolved != kStatusSuccess) return resolved;
  if (!process.read_user_u64(r.args[1], &base) || !process.read_user_u64(r.args[3], &size)) return kStatusAccessViolation;
  uint64_t high = 0;
  const uint32_t limited = zero_bits_limit(r.args[2], &high);
  if (limited != kStatusSuccess) [[unlikely]] return limited;
  if (type & kMemReservePlaceholder) [[unlikely]] return kStatusInvalidParameter;      // placeholders are made with NtAllocateVirtualMemoryEx only
  if (type & kMemReplacePlaceholder) [[unlikely]] return kStatusInvalidParameter;
  const uint32_t status = allocate_in(process, remote, pid, &base, &size, uint32_t(type), uint32_t(protect), high, 0, 0);
  if (status != kStatusSuccess) return status;
  if (!remote && (type & kMemCommit) && (protect & 0x100)) guard_set_in_own_stack(process, base, size);
  return process.write_user_u64(r.args[1], base) && process.write_user_u64(r.args[3], size) ? kStatusSuccess : kStatusAccessViolation;
}

// NtAllocateVirtualMemoryEx(Process, PVOID* Base, PSIZE_T Size, ULONG Type, ULONG Protect, PMEM_EXTENDED_PARAMETER Parameters, ULONG Count) (VirtualAlloc2, VirtualAllocExNuma):
// the allocation of NtAllocateVirtualMemory with extended parameters (each type at most once). Address requirements (type 1: lowest starting address, on the 64 KiB granularity;
// highest ending address, the last byte of a page; an alignment, a power of two of at least 64 KiB) choose where the memory goes and cannot go with a base of the caller's; a
// NUMA node (2), a partition (3) and attribute flags (5) are accepted and have no effect on this machine's one memory (except EC_CODE: see below); a physical-pages
// handle (4) is not supported. Placeholders (MEM_RESERVE_PLACEHOLDER, MEM_REPLACE_PLACEHOLDER) are made and replaced here.
uint32_t nt_allocate_virtual_memory_ex(Process& process, const SyscallRequest& r) {
  uint64_t protect = 0, parameters = 0, count = 0, base = 0, size = 0, pid = 0;
  bool remote = false;
  if (!argument(process, r, 4, &protect) || !argument(process, r, 5, &parameters) || !argument(process, r, 6, &count)) return kStatusAccessViolation;
  count = uint32_t(count);
  const uint32_t resolved = resolve(process, r.args[0], &remote, &pid, 0x8);      // PROCESS_VM_OPERATION
  if (resolved != kStatusSuccess) return resolved;
  if (!process.read_user_u64(r.args[1], &base) || !process.read_user_u64(r.args[2], &size)) return kStatusAccessViolation;
  if (count > 64 || (count != 0 && parameters == 0)) [[unlikely]] return kStatusInvalidParameter;
  uint64_t lowest = 0, highest = 0, alignment = 0;
  uint32_t seen = 0;      // (the types given so far: each may come once)
  for (uint64_t i = 0; i < count; ++i) {
    uint8_t entry[16];
    if (!process.read_user(parameters + i * 16, ByteView(entry))) [[unlikely]] return kStatusAccessViolation;
    const uint8_t kind = entry[0];
    uint64_t value = 0;
    for (int k = 0; k < 8; ++k) value |= uint64_t(entry[8 + k]) << (8 * k);
    if (kind == 0 || kind > 5 || (seen & (1u << kind))) [[unlikely]] return kStatusInvalidParameter;
    seen |= 1u << kind;
    if (kind == 1) {
      uint64_t fields[3] = {};
      if (!process.read_user_u64(value, &fields[0]) || !process.read_user_u64(value + 8, &fields[1]) || !process.read_user_u64(value + 16, &fields[2])) [[unlikely]] return kStatusAccessViolation;
      lowest = fields[0]; highest = fields[1]; alignment = fields[2];
      const uint64_t user_max = kUserLimit64 - 1;      // (lpMaximumApplicationAddress)
      if (alignment != 0 && ((alignment & (alignment - 1)) != 0 || alignment < kAllocationGranularity)) [[unlikely]] return kStatusInvalidParameter;
      if ((lowest & (kAllocationGranularity - 1)) != 0 || lowest > user_max) [[unlikely]] return kStatusInvalidParameter;
      if (highest != 0 && (((highest + 1) & (AddressSpace::kPageSize - 1)) != 0 || highest > user_max || highest < lowest)) [[unlikely]] return kStatusInvalidParameter;
    } else if (kind == 4) {
      return 0xC00000BBu;      // STATUS_NOT_SUPPORTED (user physical pages)
    } else if (kind == 5) {
      // MEM_EXTENDED_PARAMETER_EC_CODE (0x40) marks ARM64EC code in an x64 process, which exists only on an ARM64 host: this x64 machine has no EC code map, so it is refused as
      // x64 Windows refuses it (STATUS_INVALID_PARAMETER) instead of being accepted and then not being EC code to RtlIsEcCode and the unwinder.
      if (value & 0x40u) [[unlikely]] return kStatusInvalidParameter;
    }
  }
  if (base != 0 && (lowest != 0 || highest != 0 || alignment != 0)) [[unlikely]] return kStatusInvalidParameter;      // (the caller chose the place)
  const uint32_t status = allocate_in(process, remote, pid, &base, &size, uint32_t(r.args[3]), uint32_t(protect), highest != 0 ? highest + 1 : 0, lowest, alignment);
  if (status != kStatusSuccess) return status;
  return process.write_user_u64(r.args[1], base) && process.write_user_u64(r.args[2], size) ? kStatusSuccess : kStatusAccessViolation;
}

// NtSetInformationVirtualMemory(Process, VmInformationClass, NumberOfEntries, PMEMORY_RANGE_ENTRY Entries, PVOID Info, ULONG InfoLength) (PrefetchVirtualMemory,
// SetProcessValidCallTargets, the page priorities): prefetching and page priorities are hints to a machine with one kind of memory whose pages stay resident, so after the
// checks Windows makes (in its order: the class, the information - a ULONG, flags 0 for a prefetch, a priority up to MEMORY_PRIORITY_NORMAL - the entries: none is
// STATUS_INVALID_PARAMETER_3, an empty one STATUS_INVALID_PARAMETER_4) there is nothing left to do; a range that is not mapped is no error. The call-target, dirty-state and
// hot-patch classes take their entries as they are (this machine has no control-flow guard bitmap).
uint32_t nt_set_information_virtual_memory(Process& process, const SyscallRequest& r) {
  constexpr uint32_t kStatusInvalidParameter2 = 0xC00000F0u, kStatusInvalidParameter5 = 0xC00000F3u, kStatusInvalidParameter6 = 0xC00000F4u;
  uint64_t info = 0, length = 0, pid = 0;
  bool remote = false;
  if (!argument(process, r, 4, &info) || !argument(process, r, 5, &length)) [[unlikely]] return kStatusAccessViolation;
  length = uint32_t(length);
  const uint32_t klass = uint32_t(r.args[1]);
  const uint64_t entries = r.args[2];
  if (klass > 4) [[unlikely]] return kStatusInvalidParameter2;      // (VmPrefetchInformation 0 .. VmImageHotPatchInformation 4)
  if (klass <= 1) {      // VmPrefetchInformation: ULONG flags (0); VmPagePriorityInformation: ULONG priority (MEMORY_PRIORITY_VERY_LOW 1 .. MEMORY_PRIORITY_NORMAL 5)
    if (info == 0) [[unlikely]] return kStatusInvalidParameter5;
    if (length != 4) [[unlikely]] return kStatusInvalidParameter6;
    if (entries == 0) [[unlikely]] return kStatusInvalidParameter3;
    uint8_t raw[4];
    if (!process.read_user(info, ByteView(raw, 4))) [[unlikely]] return kStatusAccessViolation;
    const uint32_t value = raw[0] | (uint32_t{raw[1]} << 8) | (uint32_t{raw[2]} << 16) | (uint32_t{raw[3]} << 24);
    if (klass == 0 && value != 0) [[unlikely]] return kStatusInvalidParameter5;
    if (klass == 1 && value > 5) [[unlikely]] return kStatusInvalidParameter;
  } else if (entries == 0) [[unlikely]] {
    return kStatusInvalidParameter3;
  }
  const uint32_t resolved = resolve(process, r.args[0], &remote, &pid, 0x8);      // PROCESS_VM_OPERATION
  if (resolved != kStatusSuccess) [[unlikely]] return resolved;
  if (entries > 4096) [[unlikely]] return kStatusInvalidParameter3;
  for (uint64_t i = 0; i < entries; ++i) {
    uint64_t at = 0, bytes = 0;
    if (!process.read_user_u64(r.args[3] + i * 16, &at) || !process.read_user_u64(r.args[3] + i * 16 + 8, &bytes)) [[unlikely]] return kStatusAccessViolation;
    if (bytes == 0 || at >= 0x800000000000ull || bytes > 0x800000000000ull - at) [[unlikely]] return kStatusInvalidParameter4;      // (empty, or beyond the user half)
  }
  return kStatusSuccess;
}

// NtFreeVirtualMemory(Process, PVOID* Base, PSIZE_T Size, ULONG FreeType)
uint32_t nt_free_virtual_memory(Process& process, const SyscallRequest& r) {
  uint64_t base = 0, size = 0, pid = 0;
  bool remote = false;
  const uint32_t resolved = resolve(process, r.args[0], &remote, &pid, 0x8);      // PROCESS_VM_OPERATION
  if (resolved != kStatusSuccess) return resolved;
  if (!process.read_user_u64(r.args[1], &base) || !process.read_user_u64(r.args[2], &size)) return kStatusAccessViolation;
  uint32_t status;
  if (remote) {
    IProcessRuntime::RemoteOp op;
    op.kind = IProcessRuntime::RemoteOp::Free;
    op.address = base; op.size = size; op.type = uint32_t(r.args[3]);
    status = process.runtime()->remote_operation(pid, op);
    base = op.address; size = op.size;
  } else {
    status = vm_free(process, &base, &size, uint32_t(r.args[3]));
  }
  if (status != kStatusSuccess) return status;
  return process.write_user_u64(r.args[1], base) && process.write_user_u64(r.args[2], size) ? kStatusSuccess : kStatusAccessViolation;
}

// NtProtectVirtualMemory(Process, PVOID* Base, PSIZE_T Size, ULONG NewProtect, PULONG OldProtect)
uint32_t nt_protect_virtual_memory(Process& process, const SyscallRequest& r) {
  uint64_t old_pointer = 0, base = 0, size = 0, pid = 0;
  bool remote = false;
  if (!argument(process, r, 4, &old_pointer)) return kStatusAccessViolation;
  const uint32_t resolved = resolve(process, r.args[0], &remote, &pid, 0x8);      // PROCESS_VM_OPERATION
  if (resolved != kStatusSuccess) return resolved;
  if (!process.read_user_u64(r.args[1], &base) || !process.read_user_u64(r.args[2], &size) || old_pointer == 0) return kStatusAccessViolation;
  uint32_t old = 0, status;
  if (remote) {
    IProcessRuntime::RemoteOp op;
    op.kind = IProcessRuntime::RemoteOp::Protect;
    op.address = base; op.size = size; op.protect = uint32_t(r.args[3]);
    status = process.runtime()->remote_operation(pid, op);
    base = op.address; size = op.size; old = op.old_protect;
  } else {
    // (the old protection is written before the change, so that a bad pointer changes nothing)
    uint8_t probe = 0;
    AddressSpace* space = process.address_space();
    if (space && space->protection_at(AddressSpace::round_down(base), &probe)) {
      uint8_t bytes[4] = {};
      const uint32_t value = effective_protect(*space, AddressSpace::round_down(base));
      for (uint32_t i = 0; i < 4; ++i) bytes[i] = uint8_t(value >> (8 * i));
      if (!process.write_user(old_pointer, ConstByteView(bytes, 4))) return kStatusAccessViolation;
    }
    status = vm_protect(process, &base, &size, uint32_t(r.args[3]), &old);
    if (status == kStatusSuccess && (r.args[3] & 0x100)) guard_set_in_own_stack(process, base, size);
  }
  uint8_t bytes[4] = {uint8_t(old), uint8_t(old >> 8), uint8_t(old >> 16), uint8_t(old >> 24)};
  if (status != kStatusSuccess) {      // (a range that is not there or not committed still reports its old protection, PAGE_NOACCESS)
    if (old != 0) process.write_user(old_pointer, ConstByteView(bytes, 4));
    return status;
  }
  if (!process.write_user(old_pointer, ConstByteView(bytes, 4))) return kStatusAccessViolation;
  return process.write_user_u64(r.args[1], base) && process.write_user_u64(r.args[2], size) ? kStatusSuccess : kStatusAccessViolation;
}

namespace {
constexpr uint64_t kHighestUserAddress = 0x7FFFFFFEFFFFull;      // SYSTEM_BASIC_INFORMATION.MaximumUserModeAddress: the 64 KiB below the limit are not the program's

// MemoryMappedFilenameInformation: a MEMORY_SECTION_NAME (a UNICODE_STRING, its characters right after it and a terminator). Memory that is not a view of a file is
// STATUS_INVALID_ADDRESS whatever the buffer; then a buffer shorter than the UNICODE_STRING is STATUS_INFO_LENGTH_MISMATCH, one too short for the name
// STATUS_BUFFER_OVERFLOW, both with the size it needs in ReturnLength (and nothing written to the buffer).
uint32_t query_mapped_file_name(Process& process, const SyscallRequest& r, bool remote, uint64_t pid, uint64_t length, uint64_t returned) {
  if (r.args[1] > kHighestUserAddress) [[unlikely]] return kStatusInvalidParameter;
  ByteBuffer name(process.files().allocator());
  uint32_t status;
  if (remote) {
    uint8_t text[2 * 1024];
    IProcessRuntime::RemoteOp op;
    op.kind = IProcessRuntime::RemoteOp::Query;
    op.address = r.args[1];
    op.type = kMemoryMappedFilenameInformation;
    op.out = ByteView(text, sizeof(text));
    status = process.runtime()->remote_operation(pid, op);
    if (status == kStatusSuccess && (op.done > sizeof(text) || !name.append(ConstByteView(text, op.done)))) [[unlikely]] status = kStatusNoMemory;
  } else {
    status = vm_mapped_file_name(process, r.args[1], &name);
  }
  if (status != kStatusSuccess) return status;
  if (name.size() > 0xFFFC) [[unlikely]] return kStatusNameTooLong;
  const uint64_t maximum = name.size() + 2, needed = 16 + maximum;
  if (length < needed) {      // (both report the size it takes)
    if (returned != 0 && !process.write_user_u64(returned, needed)) [[unlikely]] return kStatusAccessViolation;
    return length < 16 ? kStatusInfoLengthMismatch : kStatusBufferOverflow;
  }
  const uint64_t buffer = r.args[3];
  uint8_t header[16] = {uint8_t(name.size()), uint8_t(name.size() >> 8), uint8_t(maximum), uint8_t(maximum >> 8)};
  for (uint32_t i = 0; i < 8; ++i) header[8 + i] = uint8_t((buffer + 16) >> (8 * i));
  static const uint8_t kTerminator[2] = {};
  if (!process.write_user(buffer, ConstByteView(header, 16)) || !process.write_user(buffer + 16, name.view()) ||
      !process.write_user(buffer + 16 + name.size(), ConstByteView(kTerminator, 2))) [[unlikely]] return kStatusAccessViolation;
  if (returned != 0 && !process.write_user_u64(returned, needed)) [[unlikely]] return kStatusAccessViolation;
  return kStatusSuccess;
}
}  // namespace

// NtQueryVirtualMemory(Process, BaseAddress, Class, Buffer, Length, ReturnLength): MemoryBasicInformation (MEMORY_BASIC_INFORMATION, 48 bytes), MemoryRegionInformation
// (MEMORY_REGION_INFORMATION, 48 bytes; a buffer that ends after RegionSize gets that much) and MemoryImageInformation (MEMORY_IMAGE_INFORMATION, 24 bytes) for the page.
uint32_t nt_query_virtual_memory(Process& process, const SyscallRequest& r) {
  uint64_t length = 0, returned = 0, pid = 0;
  bool remote = false;
  if (!argument(process, r, 4, &length) || !argument(process, r, 5, &returned)) return kStatusAccessViolation;
  const uint32_t resolved = resolve(process, r.args[0], &remote, &pid, 0x400 | 0x1000, true);      // PROCESS_QUERY_INFORMATION or PROCESS_QUERY_LIMITED_INFORMATION
  if (resolved != kStatusSuccess) return resolved;
  const uint32_t klass = uint32_t(r.args[2]);      // (a ULONG: mask the undefined upper half)
  if (klass == kMemoryMappedFilenameInformation) return query_mapped_file_name(process, r, remote, pid, length, returned);
  uint64_t least = 0, full = 0;      // the smallest buffer the class takes, and its whole structure
  switch (klass) {
    case kMemoryBasicInformation: least = 48; full = 48; break;
    case kMemoryRegionInformation: least = 24; full = 48; break;      // (up to RegionSize: older Windows' structure)
    case kMemoryImageInformation: least = 24; full = 24; break;
    default: return kStatusInvalidInfoClass;
  }
  if (length < least) [[unlikely]] return kStatusInfoLengthMismatch;
  if (r.args[1] > kHighestUserAddress) [[unlikely]] return kStatusInvalidParameter;
  uint8_t out[48];
  uint32_t status;
  if (remote) {
    IProcessRuntime::RemoteOp op;
    op.kind = IProcessRuntime::RemoteOp::Query;
    op.address = r.args[1];
    op.type = klass;
    status = process.runtime()->remote_operation(pid, op);
    for (uint32_t i = 0; i < 48; ++i) out[i] = op.info[i];
  } else {
    if (!process.address_space()) [[unlikely]] return kStatusNoMemory;
    status = vm_query_class(process, r.args[1], klass, out);
  }
  if (status != kStatusSuccess) return status;
  const uint64_t written = length < full ? length : full;
  if (!process.write_user(r.args[3], ConstByteView(out, written))) [[unlikely]] return kStatusAccessViolation;
  if (returned != 0 && !process.write_user_u64(returned, written)) [[unlikely]] return kStatusAccessViolation;
  return kStatusSuccess;
}

namespace {
// NtReadVirtualMemory / NtWriteVirtualMemory: the bytes move through a small buffer, a chunk at a time.
uint32_t move_memory(Process& process, const SyscallRequest& r, bool write) {
  uint64_t pid = 0, copied = 0;
  bool remote = false;
  const uint32_t resolved = resolve(process, r.args[0], &remote, &pid, write ? (0x20 | 0x8) : 0x10);      // PROCESS_VM_WRITE and PROCESS_VM_OPERATION, or PROCESS_VM_READ
  if (resolved != kStatusSuccess) return resolved;
  uint64_t done_pointer = 0;
  if (!argument(process, r, 4, &done_pointer)) return kStatusAccessViolation;
  const uint64_t remote_address = r.args[1], local_address = r.args[2], size = r.args[3];
  uint32_t status = kStatusSuccess;
  uint8_t buffer[kChunk];
  if (!write && size > 0) {      // memory that cannot be read in full is not read at all
    uint64_t at = remote_address;
    const uint64_t end = remote_address + size;
    if (end < remote_address) status = kStatusPartialCopy;
    while (status == kStatusSuccess && at < end) {
      uint8_t info[48];
      if (remote) {
        IProcessRuntime::RemoteOp op;
        op.kind = IProcessRuntime::RemoteOp::Query;
        op.address = at;
        if (process.runtime()->remote_operation(pid, op) != kStatusSuccess) { status = kStatusPartialCopy; break; }
        for (uint32_t i = 0; i < 48; ++i) info[i] = op.info[i];
      } else {
        vm_query(process, at, info);
      }
      uint64_t region = 0, base = 0;
      uint32_t state = 0, protect = 0;
      for (uint32_t i = 0; i < 8; ++i) { region |= uint64_t{info[24 + i]} << (8 * i); base |= uint64_t{info[i]} << (8 * i); }
      for (uint32_t i = 0; i < 4; ++i) { state |= uint32_t{info[32 + i]} << (8 * i); protect |= uint32_t{info[36 + i]} << (8 * i); }
      if (state != 0x1000 || protect == 0 || (protect & 0x101) != 0 || region == 0) { status = kStatusPartialCopy; break; }
      at = base + region;
    }
  }
  if (write && status == kStatusSuccess) {      // a buffer that cannot be read in full is not written at all
    for (uint64_t at = 0; at < size; at += kChunk) {
      const uint64_t n = size - at < kChunk ? size - at : kChunk;
      if (!process.read_user(local_address + at, ByteView(buffer, n))) { status = kStatusPartialCopy; break; }
    }
  }
  while (status == kStatusSuccess && copied < size && status == kStatusSuccess) {
    const uint64_t n = size - copied < kChunk ? size - copied : kChunk;
    if (remote_address + copied < remote_address) { status = kStatusPartialCopy; break; }
    uint64_t done = 0;
    if (write) {
      if (!process.read_user(local_address + copied, ByteView(buffer, n))) { status = kStatusAccessViolation; break; }
      if (remote) {
        IProcessRuntime::RemoteOp op;
        op.kind = IProcessRuntime::RemoteOp::Write;
        op.address = remote_address + copied; op.in = ConstByteView(buffer, n);
        status = process.runtime()->remote_operation(pid, op);
        done = op.done;
      } else {
        status = vm_write(process, remote_address + copied, ConstByteView(buffer, n), &done);
      }
    } else {
      if (remote) {
        IProcessRuntime::RemoteOp op;
        op.kind = IProcessRuntime::RemoteOp::Read;
        op.address = remote_address + copied; op.out = ByteView(buffer, n);
        status = process.runtime()->remote_operation(pid, op);
        done = op.done;
      } else {
        status = vm_read(process, remote_address + copied, ByteView(buffer, n), &done);
      }
      if (done > 0 && !process.write_user(local_address + copied, ConstByteView(buffer, done))) {      // the local buffer ends in unwritable pages: what fits in the pages before them is delivered
        uint64_t fits = 0;
        while (fits < done) {
          const uint64_t at = local_address + copied + fits;
          const uint64_t to_page_end = AddressSpace::kPageSize - (at & (AddressSpace::kPageSize - 1));
          const uint64_t part = to_page_end < done - fits ? to_page_end : done - fits;
          if (!process.write_user(at, ConstByteView(buffer + fits, part))) break;
          fits += part;
        }
        done = fits;
        status = kStatusPartialCopy;
      }
    }
    copied += done;
    if (status == kStatusPartialCopy || done < n) break;
  }
  if (done_pointer != 0 && !process.write_user_u64(done_pointer, copied)) return kStatusAccessViolation;
  if (status == kStatusSuccess && copied < size) status = kStatusPartialCopy;
  return status;
}
}  // namespace

// NtGetWriteWatch(Process, ULONG Flags, PVOID Base, SIZE_T Size, PVOID* Addresses, PULONG_PTR Count, PULONG Granularity) (GetWriteWatch): the pages of the range - which
// has to lie in one allocation made with MEM_WRITE_WATCH - written to since the watch was last reset, lowest first, at most *Count of them; *Count says how many there are,
// *Granularity the page size. WRITE_WATCH_FLAG_RESET (1) forgets the writes to the pages scanned (all of the range unless *Count stopped the scan earlier).
uint32_t nt_get_write_watch(Process& process, const SyscallRequest& r) {
  constexpr uint64_t kChunk = 128;      // (addresses found at once, before they are copied out)
  uint64_t addresses = 0, count_at = 0, granularity_at = 0, count = 0, pid = 0;
  bool remote = false;
  if (!argument(process, r, 4, &addresses) || !argument(process, r, 5, &count_at) || !argument(process, r, 6, &granularity_at)) [[unlikely]] return kStatusAccessViolation;
  if (count_at == 0 || granularity_at == 0 || !process.read_user_u64(count_at, &count)) [[unlikely]] return kStatusAccessViolation;
  const uint32_t flags = uint32_t(r.args[1]);
  const uint64_t from = AddressSpace::round_down(r.args[2]);
  uint64_t end = 0;
  if (r.args[3] > ~uint64_t{0} - r.args[2] || !AddressSpace::round_up(r.args[2] + r.args[3], &end)) [[unlikely]] return kStatusInvalidParameter;
  if (count == 0 || r.args[3] == 0 || (flags & ~1u)) [[unlikely]] return kStatusInvalidParameter;
  if (addresses == 0 || count > (~uint64_t{0} - addresses) / 8) [[unlikely]] return kStatusAccessViolation;      // (the array has to be there for all of *Count)
  const uint32_t resolved = resolve(process, r.args[0], &remote, &pid, 0x8);      // PROCESS_VM_OPERATION
  if (resolved != kStatusSuccess) [[unlikely]] return resolved;
  uint8_t chunk[kChunk * 8];
  uint64_t total = 0, at = from;
  while (total < count && at < end) {
    const uint64_t room = count - total < kChunk ? count - total : kChunk;
    uint64_t found = 0, next = at;
    uint32_t status;
    if (remote) {
      IProcessRuntime::RemoteOp op;
      op.kind = IProcessRuntime::RemoteOp::GetWriteWatch;
      op.address = at; op.size = end; op.type = flags & 1u; op.out = ByteView(chunk, room * 8);
      status = process.runtime()->remote_operation(pid, op);
      found = op.done; next = op.argument;
    } else {
      status = vm_write_watch_step(process, at, end, (flags & 1u) != 0, ByteView(chunk, room * 8), &found, &next);
    }
    if (status != kStatusSuccess) [[unlikely]] return status;
    if (found > room || next < at) [[unlikely]] return kStatusInvalidParameter;      // (a step always moves on)
    if (found != 0 && !process.write_user(addresses + total * 8, ConstByteView(chunk, found * 8))) [[unlikely]] return kStatusAccessViolation;
    total += found;
    if (next == at) break;
    at = next;
  }
  return process.write_user_u64(count_at, total) && process.write_user_u32(granularity_at, uint32_t(AddressSpace::kPageSize)) ? kStatusSuccess : kStatusAccessViolation;
}

// NtReadFile(File, Event, ApcRoutine, ApcContext, IoStatusBlock, Buffer, Length, ...) on a valid handle: Windows probes the whole buffer for writing before the read (which
// may wait), so the pages of a watched buffer count as written however many bytes the read brings.
void note_read_buffer(Process& process, const SyscallRequest& r) {
  uint64_t buffer = 0, length = 0;
  AddressSpace* space = process.address_space();
  if (!space || !argument(process, r, 5, &buffer) || !argument(process, r, 6, &length)) return;
  const uint64_t handle = r.args[0] & ~uint64_t{3};      // (only a handle that names something gets that far: an invalid one fails first)
  if (handle == 0 || handle / 4 > Process::kMaxDescriptors || process.files().kind(handle / 4 - 1) == DescriptorKind::Closed) return;
  length = uint32_t(length);
  if (buffer != 0 && length != 0) (void)space->record_watched_writes(buffer, length);
}

// NtResetWriteWatch(Process, PVOID Base, SIZE_T Size) (ResetWriteWatch): the writes to the pages of the range, which has to lie in one allocation made with MEM_WRITE_WATCH, are
// forgotten.
uint32_t nt_reset_write_watch(Process& process, const SyscallRequest& r) {
  uint64_t pid = 0;
  bool remote = false;
  const uint64_t from = AddressSpace::round_down(r.args[1]);
  uint64_t end = 0;
  if (r.args[2] == 0 || r.args[2] > ~uint64_t{0} - r.args[1] || !AddressSpace::round_up(r.args[1] + r.args[2], &end)) [[unlikely]] return kStatusInvalidParameter;
  const uint32_t resolved = resolve(process, r.args[0], &remote, &pid, 0x8);      // PROCESS_VM_OPERATION
  if (resolved != kStatusSuccess) [[unlikely]] return resolved;
  if (!remote) return vm_reset_write_watch(process, from, end);
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::ResetWriteWatch;
  op.address = from; op.size = end;
  return process.runtime()->remote_operation(pid, op);
}

uint32_t nt_read_virtual_memory(Process& process, const SyscallRequest& r) { return move_memory(process, r, false); }
uint32_t nt_write_virtual_memory(Process& process, const SyscallRequest& r) { return move_memory(process, r, true); }

uint64_t allocate_user_memory(Process& p, uint64_t size) {
  uint64_t base = 0, bytes = size;
  return vm_allocate(p, &base, &bytes, kMemCommit | kMemReserve, 0x04 /*PAGE_READWRITE*/) == kStatusSuccess ? base : 0;
}

void free_user_memory(Process& p, uint64_t address) {
  uint64_t base = address, size = 0;
  vm_free(p, &base, &size, kMemRelease);
}

uint32_t reserve_user_memory(Process& p, uint64_t size, uint64_t zero_bits, uint64_t* base) {
  uint64_t at = 0, bytes = size;
  const uint32_t status = vm_allocate(p, &at, &bytes, kMemReserve, 0x04 /*PAGE_READWRITE*/);
  if (status != kStatusSuccess) [[unlikely]] return status;
  // ZeroBits (as NtAllocateVirtualMemory has it): below 32, how many of the top bits of a 32-bit address must be clear; from 32 up, a mask of the bits that may be set.
  uint64_t limit = ~uint64_t{0};
  if (zero_bits != 0 && zero_bits < 32) limit = ~uint64_t{0} >> (32 + zero_bits);
  else if (zero_bits >= 32) limit = ~uint64_t{0} >> __builtin_clzll(zero_bits);
  if (at + bytes - 1 > limit) [[unlikely]] {      // (the allocator found room above the limit: nothing is moved, the request fails)
    uint64_t release = at, none = 0;
    vm_free(p, &release, &none, kMemRelease);
    return 0xC0000017u;      // STATUS_NO_MEMORY
  }
  *base = at;
  return kStatusSuccess;
}

}  // namespace process::windowsabi
