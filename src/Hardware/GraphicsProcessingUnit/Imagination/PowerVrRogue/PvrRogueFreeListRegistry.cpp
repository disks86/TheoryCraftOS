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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFreeListRegistry.hpp"

namespace hardware::pvr_rogue {
namespace {

using Grow = fwif::RogueFwifFwccbCmdFreelistGsData;
using Rec = fwif::RogueFwifFwccbCmdFreelistsReconstructionData;
constexpr uint32_t kFwccbMaxIds = Rec::freelist_ids.bytes / 4;

}  // namespace

uint32_t PvrRogueFreeListRegistry::allocate_id() {
  kernel::ScopedMutex hold(mutex_);
  for (;;) {
    const uint32_t id = next_id_++;
    if (next_id_ == 0) next_id_ = 1;
    bool taken = id == 0;
    for (const SharedPointer<PvrRogueFreeList>& list : lists_) taken |= list->id() == id;
    if (!taken) return id;
  }
}

bool PvrRogueFreeListRegistry::add(const SharedPointer<PvrRogueFreeList>& list) {
  if (!list || !list->ready()) [[unlikely]] return false;
  kernel::ScopedMutex hold(mutex_);
  for (const SharedPointer<PvrRogueFreeList>& other : lists_) {
    if (other->id() == list->id() || other.get() == list.get()) [[unlikely]] return false;
  }
  return lists_.push_back(list);
}

void PvrRogueFreeListRegistry::clear() {
  // Taken one at a time, so that no list's destructor runs under the lock.
  for (;;) {
    SharedPointer<PvrRogueFreeList> last;
    {
      kernel::ScopedMutex hold(mutex_);
      if (lists_.count() == 0) return;
      last = lists_[lists_.count() - 1];
      (void)lists_.remove_at(lists_.count() - 1);
    }
  }
}

void PvrRogueFreeListRegistry::remove(const PvrRogueFreeList* list) {
  SharedPointer<PvrRogueFreeList> last;   // the reference dropped after the lock (a destructor must not run under it)
  {
    kernel::ScopedMutex hold(mutex_);
    for (uint64_t i = 0; i < lists_.count(); ++i) {
      if (lists_[i].get() == list) {
        last = lists_[i];
        (void)lists_.remove_at(i);
        break;
      }
    }
  }
}

SharedPointer<PvrRogueFreeList> PvrRogueFreeListRegistry::find(uint32_t id) {
  kernel::ScopedMutex hold(mutex_);
  for (const SharedPointer<PvrRogueFreeList>& list : lists_) {
    if (list->id() == id) return list;
  }
  return {};
}

uint32_t PvrRogueFreeListRegistry::count() {
  kernel::ScopedMutex hold(mutex_);
  return static_cast<uint32_t>(lists_.count());
}

void PvrRogueFreeListRegistry::write_objects() {
  for (uint32_t i = 0;; ++i) {
    SharedPointer<PvrRogueFreeList> list;
    {
      kernel::ScopedMutex hold(mutex_);
      if (i >= lists_.count()) return;
      list = lists_[i];
    }
    list->write_object();
  }
}

bool PvrRogueFreeListRegistry::on_grow(const FwCommand& command, IKccbSender& kccb) {
  SharedPointer<PvrRogueFreeList> list = find(command.payload32(Grow::freelist_id));
  if (!list) [[unlikely]] return false;
  return kccb.send_kccb(list->grow_request()) == FwStatus::Ok;
}

bool PvrRogueFreeListRegistry::on_reconstruct(const FwCommand& command, IKccbSender& kccb) {
  const uint32_t requested = command.payload32(Rec::freelist_count);
  const uint32_t count = requested < kFwccbMaxIds ? requested : kFwccbMaxIds;
  uint32_t done[kFwccbMaxIds] = {};
  uint32_t reconstructed = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t id = command.get32(FwCommand::kPayload + Rec::freelist_ids.offset + 4 * i);
    SharedPointer<PvrRogueFreeList> list = find(id);
    if (!list) [[unlikely]] continue;
    list->reconstruct();
    done[reconstructed++] = id;
  }
  return kccb.send_kccb(make_freelists_reconstruction_update(ArrayView<const uint32_t>(done, reconstructed))) == FwStatus::Ok;
}

}  // namespace hardware::pvr_rogue
