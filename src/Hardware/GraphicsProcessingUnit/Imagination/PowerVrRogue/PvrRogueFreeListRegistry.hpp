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

// The free lists of one PowerVR Rogue device by freelist_id (docs/Hardware/Imagination/PowerVrRogue.md section 10), and the host's answers to the
// firmware's free-list requests (section 11, FWCCB):
//
//   allocate_id()   a host-chosen ID, unique per device (never 0; IDs of destroyed lists are not reused until the counter wraps past every live one).
//   add/remove      a created list joins the registry; destruction removes it before CLEANUP.
//   on_grow         FREELIST_GROW: the list grown and the FREELIST_GROW_UPDATE reply sent on the KCCB. An unknown ID gets no reply (there is no list
//                   whose firmware address could be put in it).
//   on_reconstruct  FREELISTS_RECONSTRUCTION: every listed ID (at most the array size) that names a list is reconstructed; the reply
//                   FREELISTS_RECONSTRUCTION_UPDATE lists the IDs reconstructed.
//
// Locking: a mutex over the list of entries only; the lists are copied out (a SharedPointer each) and worked on outside it, so the FWCCB handler
// never holds the registry while it takes a list's own mutex.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFreeList.hpp"

namespace hardware::pvr_rogue {

// Where the replies go (the device's KCCB; a test's recorder).
class IKccbSender {
 public:
  [[nodiscard]] virtual FwStatus send_kccb(const FwCommand& command) = 0;

 protected:
  ~IKccbSender() = default;
};

class PvrRogueFreeListRegistry {
 public:
  explicit PvrRogueFreeListRegistry(allocators::IAllocator& allocator) : lists_(allocator) {}

  [[nodiscard]] uint32_t allocate_id();
  [[nodiscard]] bool add(const SharedPointer<PvrRogueFreeList>& list);   // false: out of memory, not created, or its ID is taken
  void remove(const PvrRogueFreeList* list);
  // The device stops: every list let go (each list's memory is the device's object list's to free).
  void clear();
  SharedPointer<PvrRogueFreeList> find(uint32_t id);
  uint32_t count();
  // Section 15, hard reset step 4: every list's firmware object written again.
  void write_objects();

  // The FWCCB commands; false when the command named no list (grow) or the reply could not be sent.
  [[nodiscard]] bool on_grow(const FwCommand& command, IKccbSender& kccb);
  [[nodiscard]] bool on_reconstruct(const FwCommand& command, IKccbSender& kccb);

 private:
  kernel::Mutex mutex_;
  List<SharedPointer<PvrRogueFreeList>> lists_;
  uint32_t next_id_ = 1;
};

}  // namespace hardware::pvr_rogue
