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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBoList.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_core {

namespace d = uapi::drm;
using namespace uapi_err;

namespace {

constexpr uint32_t kEntryBytes = d::drm_amdgpu_bo_list_entry::kSize;

uint32_t le32(ConstByteView bytes, uint64_t offset) {
  return static_cast<uint32_t>(bytes[offset]) | static_cast<uint32_t>(bytes[offset + 1]) << 8 |
         static_cast<uint32_t>(bytes[offset + 2]) << 16 | static_cast<uint32_t>(bytes[offset + 3]) << 24;
}

}  // namespace

AmdCoreBoList::~AmdCoreBoList() {
  const ArrayView<const AmdBoListEntry> all = entries_.view();
  for (uint32_t i = 0; i < referenced_; ++i) file_.put_bo(all[i].bo);
  for (uint64_t i = first_userptr_; i < all.size(); ++i) file_.put_bo(all[i].bo);
}

int AmdCoreBoList::create(allocators::IAllocator& allocator, IAmdBoFile& file, ConstByteView info,
                          SharedPointer<AmdCoreBoList>* out) {
  const uint32_t count = static_cast<uint32_t>(info.size() / kEntryBytes);
  SharedPointer<AmdCoreBoList> list = SharedPointer<AmdCoreBoList>::make(allocator, allocator, file);
  if (!list) [[unlikely]] return kEnomem;
  // Both arrays before the first reference is taken, so that running out of memory needs no undo.
  List<AmdBoListEntry> unsorted(allocator);
  if (!list->entries_.resize(count)) [[unlikely]] return kEnomem;
  list->first_userptr_ = count;   // from here on the destructor reads the entries: none holds a reference yet
  if (!unsorted.resize(count)) [[unlikely]] return kEnomem;

  const ArrayView<AmdBoListEntry> sorted = list->entries_.view();
  const ArrayView<AmdBoListEntry> plain = unsorted.view();
  uint32_t last = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t at = uint64_t{i} * kEntryBytes;
    const Optional<AmdBoRef> bo = file.get_bo(le32(info, at));
    if (!bo.has_value()) [[unlikely]] return kEnoent;   // the list's destructor puts what was taken
    if (bo->userptr && !bo->userptr_of_caller) [[unlikely]] {
      file.put_bo(bo->bo);
      return kEperm;
    }
    const uint32_t priority = le32(info, at + 4);
    AmdBoListEntry entry;
    entry.bo = bo->bo;
    entry.priority = priority < kBoListMaxPriority ? priority : kBoListMaxPriority;
    if (bo->userptr) {
      sorted[--list->first_userptr_] = entry;
    } else {
      sorted[last++] = entry;
      list->referenced_ = last;
    }
    list->gds_ = bo->preferred_domains == d::kAmdgpuGemDomainGds ? bo->bo : list->gds_;
    list->gws_ = bo->preferred_domains == d::kAmdgpuGemDomainGws ? bo->bo : list->gws_;
    list->oa_ = bo->preferred_domains == d::kAmdgpuGemDomainOa ? bo->bo : list->oa_;
    list->total_size_ += bo->size;
  }

  // A stable counting sort of the ordinary entries by priority (0 to 32), through the copy in `plain`.
  (void)plain.first(last).copy_from(ArrayView<const AmdBoListEntry>(sorted.first(last)));
  uint32_t start[kBoListMaxPriority + 2] = {};
  for (uint32_t i = 0; i < last; ++i) ++start[plain[i].priority + 1];
  for (uint32_t p = 1; p < kBoListMaxPriority + 2; ++p) start[p] += start[p - 1];
  for (uint32_t i = 0; i < last; ++i) sorted[start[plain[i].priority]++] = plain[i];
  *out = list;
  return 0;
}

int AmdCoreBoList::create_from_user(allocators::IAllocator& allocator, IAmdBoFile& file, ConstByteView list_in,
                                    SharedPointer<AmdCoreBoList>* out) {
  namespace f = d::drm_amdgpu_bo_list_in;
  if (list_in.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t number = static_cast<uint32_t>(uapi_get(list_in, f::bo_number).value_or(0));
  if (number > kBoListMaxEntries) [[unlikely]] return kEinval;
  if (uapi_get(list_in, f::bo_info_size).value_or(0) != kEntryBytes) [[unlikely]] return kEinval;
  ByteBuffer info(allocator);
  if (!info.put_zeros(uint64_t{number} * kEntryBytes)) [[unlikely]] return kEnomem;
  if (number != 0 && !file.copy_from_user(uapi_get(list_in, f::bo_info_ptr).value_or(0), info.writable_view())) [[unlikely]] {
    return kEfault;
  }
  return create(allocator, file, info.view(), out);
}

// --- handles -------------------------------------------------------------------------------------------------------------------------

AmdCoreBoListManager::Slot* AmdCoreBoListManager::find(uint32_t handle) {
  for (Slot& s : lists_) {
    if (s.handle == handle) return &s;
  }
  return nullptr;
}

const AmdCoreBoListManager::Slot* AmdCoreBoListManager::find(uint32_t handle) const {
  for (const Slot& s : lists_) {
    if (s.handle == handle) return &s;
  }
  return nullptr;
}

int AmdCoreBoListManager::ioctl(ByteView args) {
  namespace f = d::drm_amdgpu_bo_list;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t op = static_cast<uint32_t>(uapi_get(args, f::in_operation).value_or(0));
  uint32_t handle = static_cast<uint32_t>(uapi_get(args, f::in_list_handle).value_or(0));
  SharedPointer<AmdCoreBoList> list;

  if (op == d::kAmdgpuBoListOpCreate || op == d::kAmdgpuBoListOpUpdate) {
    const int r = AmdCoreBoList::create_from_user(allocator_, file_, uapi_bytes(args, f::in), &list);
    if (r != 0) [[unlikely]] return r;
  } else if (op != d::kAmdgpuBoListOpDestroy) [[unlikely]] {
    return kEinval;
  }

  {
    kernel::ScopedMutex hold(lock_);
    if (op == d::kAmdgpuBoListOpCreate) {
      uint32_t id = free_hint_;
      while (id != 0 && find(id) != nullptr) ++id;
      if (id == 0) [[unlikely]] return kEbusy;   // every 32-bit handle taken
      Slot* slot = lists_.emplace();
      if (slot == nullptr) [[unlikely]] return kEnomem;
      slot->handle = id;
      slot->list = list;
      free_hint_ = id + 1 == 0 ? id : id + 1;
      handle = id;
    } else if (op == d::kAmdgpuBoListOpUpdate) {
      Slot* slot = find(handle);
      if (slot == nullptr) [[unlikely]] return kEnoent;
      slot->list = list;   // the old list goes when its last submission lets it go
    } else {
      if (Slot* slot = find(handle)) {
        if (slot->handle < free_hint_) free_hint_ = slot->handle;
        (void)lists_.erase(slot);
      }
      handle = 0;
    }
  }
  args.first(f::kSize).fill(0);
  (void)uapi_put(args, f::out_list_handle, handle);
  return 0;
}

SharedPointer<AmdCoreBoList> AmdCoreBoListManager::get(uint32_t handle) const {
  kernel::ScopedMutex hold(lock_);
  const Slot* slot = find(handle);
  return slot != nullptr ? slot->list : SharedPointer<AmdCoreBoList>();
}

uint32_t AmdCoreBoListManager::count() const {
  kernel::ScopedMutex hold(lock_);
  return static_cast<uint32_t>(lists_.count());
}

}  // namespace hardware::amd_core
