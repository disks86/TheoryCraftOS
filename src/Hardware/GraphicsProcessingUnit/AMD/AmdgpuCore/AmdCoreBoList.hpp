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

// Buffer lists of one render-node file (docs/Hardware/AMD/AmdgpuCore.md 17.1 BO_LIST; AmdgpuCore.Uapi.md `drm_amdgpu_bo_list`,
// `drm_amdgpu_bo_list_entry`): the buffers a submission references, named once and used by CS through a list handle.
//
// CREATE and UPDATE read bo_number entries of bo_info_size bytes from bo_info_ptr (more than 128 Ki entries or an entry size other
// than 8: EINVAL; an unreadable array: EFAULT), look every GEM handle up (ENOENT at the first unknown one; a user-pointer buffer of
// another process: EPERM; nothing is kept on an error), cap each priority at 32, and order the list: the ordinary buffers by priority
// (equal priorities in the caller's order), then the user-pointer buffers, last given first. The list also remembers its GDS, GWS
// and OA buffers (a buffer whose preferred domain is exactly that one) and its total size. CREATE stores it under the lowest free
// handle from 1; UPDATE replaces the list of an existing handle (ENOENT otherwise); DESTROY drops a handle (an unknown one is not an
// error). Every other operation is EINVAL. On success the whole argument is cleared and out.list_handle set (0 for DESTROY).
//
// A list stays alive while a submission holds it (SharedPointer), even after DESTROY or UPDATE replaced it; its buffer references
// go when the last holder lets it go.
//
// Locking: one kernel::Mutex guards the handles; lists are immutable once built.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::amd_core {

inline constexpr uint32_t kBoListMaxPriority = 32;
inline constexpr uint32_t kBoListMaxEntries = 128 * 1024;

// A GEM object as the list needs it.
struct AmdBoRef {
  uint64_t bo = 0;                 // the memory manager's object (a reference is held)
  uint32_t preferred_domains = 0;  // AMDGPU_GEM_DOMAIN_*
  uint64_t size = 0;
  bool userptr = false;            // wraps user memory (GEM_USERPTR)
  bool userptr_of_caller = false;  // ... of the calling process's address space
};

class IAmdBoFile {
 public:
  [[nodiscard]] virtual bool copy_from_user(uint64_t address, ByteView out) = 0;
  // The file's GEM object of `handle` with a new reference; empty for an unknown handle.
  [[nodiscard]] virtual Optional<AmdBoRef> get_bo(uint32_t handle) = 0;
  virtual void put_bo(uint64_t bo) = 0;

 protected:
  constexpr IAmdBoFile() = default;
  ~IAmdBoFile() = default;
};

struct AmdBoListEntry {
  uint64_t bo = 0;
  uint32_t priority = 0;
};

class AmdCoreBoList {
 public:
  AmdCoreBoList(allocators::IAllocator& allocator, IAmdBoFile& file) : file_(file), entries_(allocator) {}
  ~AmdCoreBoList();
  AmdCoreBoList(const AmdCoreBoList&) = delete;
  AmdCoreBoList& operator=(const AmdCoreBoList&) = delete;

  // Builds a list from the caller's entries (`info`: count * 8 bytes). 0, kEnoent, kEperm or kEnomem.
  [[nodiscard]] static int create(allocators::IAllocator& allocator, IAmdBoFile& file, ConstByteView info,
                                  SharedPointer<AmdCoreBoList>* out);
  // Builds a list from a struct drm_amdgpu_bo_list_in (BO_LIST's CREATE/UPDATE and CS's BO_HANDLES chunk): more than 128 Ki entries
  // or an entry size other than 8 EINVAL, an unreadable array EFAULT, then create().
  [[nodiscard]] static int create_from_user(allocators::IAllocator& allocator, IAmdBoFile& file, ConstByteView list_in,
                                            SharedPointer<AmdCoreBoList>* out);

  ArrayView<const AmdBoListEntry> entries() const { return entries_.view(); }
  // Entries from here on are user-pointer buffers.
  uint32_t first_userptr() const { return first_userptr_; }
  uint64_t gds() const { return gds_; }
  uint64_t gws() const { return gws_; }
  uint64_t oa() const { return oa_; }
  uint64_t total_size() const { return total_size_; }

 private:
  IAmdBoFile& file_;
  List<AmdBoListEntry> entries_;
  uint32_t first_userptr_ = 0;
  uint32_t referenced_ = 0;   // the entries [0, referenced_) and [first_userptr_, count) hold references while building
  uint64_t gds_ = 0, gws_ = 0, oa_ = 0;
  uint64_t total_size_ = 0;
};

class AmdCoreBoListManager {
 public:
  AmdCoreBoListManager(allocators::IAllocator& allocator, IAmdBoFile& file) : allocator_(allocator), file_(file), lists_(allocator) {}
  AmdCoreBoListManager(const AmdCoreBoListManager&) = delete;
  AmdCoreBoListManager& operator=(const AmdCoreBoListManager&) = delete;

  // BO_LIST on the kernel's copy of union drm_amdgpu_bo_list. 0 or a negative errno.
  [[nodiscard]] int ioctl(ByteView args);
  // The list of a handle for CS (null: ENOENT).
  SharedPointer<AmdCoreBoList> get(uint32_t handle) const;
  uint32_t count() const;

 private:
  struct Slot {
    uint32_t handle = 0;
    SharedPointer<AmdCoreBoList> list;
  };
  Slot* find(uint32_t handle);
  const Slot* find(uint32_t handle) const;

  allocators::IAllocator& allocator_;
  IAmdBoFile& file_;
  mutable kernel::Mutex lock_;
  Hive<Slot> lists_;
  uint32_t free_hint_ = 1;
};

}  // namespace hardware::amd_core
