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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuBlobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

namespace hardware::virtio_gpu {

using namespace wire;

namespace {
constexpr uint32_t kKnownFlags = kBlobFlagUseMappable | kBlobFlagUseShareable | kBlobFlagUseCrossDevice;
constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
}  // namespace

VgpuCaching VgpuBlobs::caching_of(uint32_t map_info) {
  switch (map_info & kMapCacheMask) {
    case kMapCacheUncached: return VgpuCaching::Uncached;
    case kMapCacheWc: return VgpuCaching::WriteCombined;
    default: return VgpuCaching::Cached;   // CACHED, and NONE (section 9: the Linux driver maps it cached)
  }
}

bool VgpuBlobs::initialize() {
  kernel::ScopedMutex guard(lock_);
  window_base_ = window_bytes_ = 0;
  const uint32_t blob_alignment = device_.blob_alignment();
  alignment_ = blob_alignment > kPageBytes ? blob_alignment : kPageBytes;
  VgpuSharedMemory window;
  if (!device_.host_visible(&window) || window.length == 0) return true;   // no window: blobs without MAP_BLOB (section 4)
  if (!power_of_two(alignment_)) [[unlikely]] return false;
  if (!window_.reset(0, window.length)) [[unlikely]] return false;
  window_base_ = window.base;
  window_bytes_ = window.length;
  return true;
}

VgpuBlobs::Record* VgpuBlobs::find_locked(uint32_t id) {
  ObjectCursor cursor;
  for (bool more = records_.first(&cursor); more; more = records_.next(&cursor)) {
    Record* record = records_.element(cursor);
    if (record->id == id) return record;
  }
  return nullptr;
}

void VgpuBlobs::erase_locked(Record* record) {
  if (record->mapped && !record->map_lost) (void)window_.release(record->offset);
  (void)records_.erase(record);
}

void VgpuBlobs::clear() {
  kernel::ScopedMutex guard(lock_);
  records_.clear();
}

bool VgpuBlobs::exists(uint32_t id) {
  kernel::ScopedMutex guard(lock_);
  return find_locked(id) != nullptr;
}

bool VgpuBlobs::mapped(uint32_t id) {
  kernel::ScopedMutex guard(lock_);
  const Record* record = find_locked(id);
  return record && record->mapped;
}

uint32_t VgpuBlobs::count() {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(records_.count());
}

uint32_t VgpuBlobs::host_blob_count() {
  kernel::ScopedMutex guard(lock_);
  uint32_t n = 0;
  ObjectCursor cursor;
  for (bool more = records_.first(&cursor); more; more = records_.next(&cursor)) n += records_.element(cursor)->mem != kBlobMemGuest;
  return n;
}

VgpuStatus VgpuBlobs::check(const VgpuBlobDesc& d) {
  if (!device_.running()) [[unlikely]] return VgpuStatus::NotRunning;
  if (!device_.has(feature::kResourceBlob) || d.id == 0 || d.size == 0) [[unlikely]] return VgpuStatus::BadRequest;
  if (d.mem < kBlobMemGuest || d.mem > kBlobMemHost3dGuest || (d.flags & ~kKnownFlags) != 0) [[unlikely]] return VgpuStatus::BadRequest;
  if ((d.flags & kBlobFlagUseCrossDevice) != 0 && !device_.has(feature::kResourceUuid)) [[unlikely]] return VgpuStatus::BadRequest;
  const uint32_t blob_alignment = device_.blob_alignment();
  if (blob_alignment != 0 && d.size % blob_alignment != 0) [[unlikely]] return VgpuStatus::BadRequest;
  uint64_t covered = 0;
  for (const VgpuMemoryEntry& e : d.entries) {
    if (e.length == 0) [[unlikely]] return VgpuStatus::BadRequest;
    covered += e.length;   // (at most 16384 entries of 4 GiB: cannot wrap)
  }
  if (d.entries.size() > VgpuResources::kMaxEntries) [[unlikely]] return VgpuStatus::BadRequest;
  const bool guest_pages = d.mem == kBlobMemGuest || d.mem == kBlobMemHost3dGuest;
  if (guest_pages ? covered < d.size : !d.entries.empty()) [[unlikely]] return VgpuStatus::BadRequest;
  if (d.mem == kBlobMemGuest) {
    if (d.blob_id != 0) [[unlikely]] return VgpuStatus::BadRequest;   // section 9: GUEST blobs have blob_id 0
    return VgpuStatus::Ok;
  }
  // Host blobs: VIRGL and a live context (section 9, 17).
  if (!device_.has(feature::kVirgl) || !contexts_.exists(d.ctx)) [[unlikely]] return VgpuStatus::BadRequest;
  return VgpuStatus::Ok;
}

VgpuStatus VgpuBlobs::send_create(const VgpuBlobDesc& d) {
  VgpuCommandBuffer<ResourceCreateBlob::kBytes> command(kCmdResourceCreateBlob, d.mem == kBlobMemGuest ? 0 : d.ctx);
  command.out().le32(d.id);
  command.out().le32(d.mem);
  command.out().le32(d.flags);
  command.out().le32(static_cast<uint32_t>(d.entries.size()));
  command.out().le64(d.blob_id);
  command.out().le64(d.size);
  VgpuRequest request;
  request.command = command.view();
  VgpuResources::EntryTable storage;
  if (!d.entries.empty()) {
    const VgpuStatus built = resources_.prepare_entries(d.entries, storage, request);
    if (built != VgpuStatus::Ok) [[unlikely]] return built;
  }
  const VgpuResult result = device_.control().execute(request);
  resources_.settle_entries(storage, result.status);
  return result.status;
}

VgpuStatus VgpuBlobs::create(const VgpuBlobDesc& d) {
  const VgpuStatus checked = check(d);
  if (checked != VgpuStatus::Ok) [[unlikely]] return checked;
  {
    kernel::ScopedMutex guard(lock_);
    if (find_locked(d.id)) [[unlikely]] return VgpuStatus::BadRequest;   // an ID in use
    Record* record = records_.emplace(allocator_);
    if (!record) [[unlikely]] return VgpuStatus::OutOfMemory;
    record->id = d.id;
    record->ctx = d.ctx;
    record->mem = d.mem;
    record->flags = d.flags;
    record->blob_id = d.blob_id;
    record->size = d.size;
    if (d.mem == kBlobMemGuest && !record->entries.append(d.entries)) [[unlikely]] {
      (void)records_.erase(record);
      return VgpuStatus::OutOfMemory;
    }
  }
  const VgpuStatus status = send_create(d);
  if (status != VgpuStatus::Ok) [[unlikely]] {
    kernel::ScopedMutex guard(lock_);
    if (Record* record = find_locked(d.id)) erase_locked(record);
    return status;
  }
  if ((d.flags & kBlobFlagUseCrossDevice) != 0) {   // section 9: a CROSS_DEVICE blob's UUID is asked for at creation
    uint8_t uuid[16] = {};
    const VgpuStatus assigned = resources_.assign_uuid(d.id, uuid);
    if (assigned != VgpuStatus::Ok) [[unlikely]] {
      (void)destroy(d.id);
      return assigned;
    }
    kernel::ScopedMutex guard(lock_);
    if (Record* record = find_locked(d.id)) {
      ByteView(record->uuid, sizeof(record->uuid)).copy_from(ConstByteView(uuid, sizeof(uuid)));
      record->has_uuid = true;
    }
  }
  return VgpuStatus::Ok;
}

VgpuStatus VgpuBlobs::map(uint32_t id, VgpuBlobMapping* out) {
  uint64_t offset = 0, range = 0;
  {
    kernel::ScopedMutex guard(lock_);
    Record* record = find_locked(id);
    if (!record || record->mapped || record->mem == kBlobMemGuest || (record->flags & kBlobFlagUseMappable) == 0) [[unlikely]]
      return VgpuStatus::BadRequest;
    if (window_bytes_ == 0) [[unlikely]] return VgpuStatus::BadRequest;   // no host-visible window (section 4): no MAP_BLOB
    if (record->size > ~uint64_t{0} - (alignment_ - 1)) [[unlikely]] return VgpuStatus::BadRequest;
    range = (record->size + alignment_ - 1) & ~(alignment_ - 1);
    const Optional<uint64_t> at = window_.allocate(range, alignment_);
    if (!at.has_value()) return VgpuStatus::OutOfMemory;   // the window is full: an ordinary outcome
    offset = at.value();
    record->mapped = true;   // reserved for this blob while MAP_BLOB is in flight
    record->offset = offset;
    record->range = range;
  }
  VgpuCommandBuffer<ResourceMapBlob::kBytes> command(kCmdResourceMapBlob);
  command.out().le32(id);
  command.out().le32(0);
  command.out().le64(offset);
  VgpuRequest request;
  request.command = command.view();
  request.response_bytes = RespMapInfo::kBytes;
  request.expect = kRespOkMapInfo;
  uint8_t response[RespMapInfo::kBytes] = {};
  const VgpuResult result = device_.control().execute(request, ByteView(response, sizeof(response)));
  kernel::ScopedMutex guard(lock_);
  Record* record = find_locked(id);
  if (result.status != VgpuStatus::Ok) [[unlikely]] {
    if (record) {
      record->mapped = false;
      // An unanswered MAP may still be carried out by the device: the range stays reserved until the reset.
      if (result.status != VgpuStatus::Timeout) (void)window_.release(offset);
    }
    return result.status;
  }
  if (!record) [[unlikely]] return VgpuStatus::BadRequest;
  ByteReader in(ConstByteView(response, sizeof(response)));
  (void)in.skip(RespMapInfo::kMapInfo);
  record->map_info = in.le32();
  out->physical = window_base_ + offset;
  out->bytes = range;
  out->map_info = record->map_info;
  out->caching = caching_of(record->map_info);
  return VgpuStatus::Ok;
}

VgpuStatus VgpuBlobs::unmap(uint32_t id) {
  {
    kernel::ScopedMutex guard(lock_);
    const Record* record = find_locked(id);
    if (!record || !record->mapped) [[unlikely]] return VgpuStatus::BadRequest;
  }
  VgpuCommandBuffer<ResourceUnmapBlob::kBytes> command(kCmdResourceUnmapBlob);
  command.out().le32(id);
  command.out().le32(0);
  VgpuRequest request;
  request.command = command.view();
  const VgpuResult result = device_.control().execute(request);
  kernel::ScopedMutex guard(lock_);
  Record* record = find_locked(id);
  if (!record) [[unlikely]] return VgpuStatus::BadRequest;
  if (result.status == VgpuStatus::Ok) {
    (void)window_.release(record->offset);
    record->mapped = false;
    return VgpuStatus::Ok;
  }
  // Not answered: the host may still map the range there. It stays reserved (map_lost) until the device is reset.
  if (result.status == VgpuStatus::Timeout || result.status == VgpuStatus::NotRunning) record->map_lost = true;
  return result.status;
}

VgpuStatus VgpuBlobs::destroy(uint32_t id) {
  bool was_mapped = false;
  {
    kernel::ScopedMutex guard(lock_);
    const Record* record = find_locked(id);
    if (!record) [[unlikely]] return VgpuStatus::BadRequest;
    was_mapped = record->mapped && !record->map_lost;
  }
  // Section 9 step 5: UNMAP_BLOB, then UNREF, then the window range.
  if (was_mapped) {
    const VgpuStatus unmapped = unmap(id);
    if (unmapped != VgpuStatus::Ok) [[unlikely]] return unmapped;
  }
  const VgpuStatus status = resources_.unref(id);
  if (status == VgpuStatus::Timeout || status == VgpuStatus::QueueFull || status == VgpuStatus::NotRunning) [[unlikely]] return status;
  kernel::ScopedMutex guard(lock_);
  if (Record* record = find_locked(id)) erase_locked(record);
  return status;
}

VgpuStatus VgpuBlobs::uuid(uint32_t id, uint8_t (&out)[16]) {
  kernel::ScopedMutex guard(lock_);
  const Record* record = find_locked(id);
  if (!record || !record->has_uuid) [[unlikely]] return VgpuStatus::BadRequest;
  ByteView(out, sizeof(out)).copy_from(ConstByteView(record->uuid, sizeof(record->uuid)));
  return VgpuStatus::Ok;
}

void VgpuBlobs::device_reset(bool keep_guest) {
  kernel::ScopedMutex guard(lock_);
  ObjectCursor cursor;
  bool more = records_.first(&cursor);
  while (more) {
    Record* record = records_.element(cursor);
    if (keep_guest && record->mem == kBlobMemGuest) {
      record->mapped = record->map_lost = false;
      record->has_uuid = false;   // the restarted device assigns it anew
      record->pending_restore = true;
      more = records_.next(&cursor);
      continue;
    }
    more = records_.erase(&cursor);   // (moves the cursor to the next element)
  }
  window_base_ = window_bytes_ = 0;   // initialize() takes the window again from the restarted device
}

VgpuStatus VgpuBlobs::restore() {
  VgpuStatus first_failure = VgpuStatus::Ok;
  // One blob at a time: its description is copied out under the lock and sent without it.
  for (;;) {
    VgpuBlobDesc desc;
    List<VgpuMemoryEntry> entries(allocator_);
    bool found = false, dropped = false;
    {
      kernel::ScopedMutex guard(lock_);
      ObjectCursor cursor;
      for (bool more = records_.first(&cursor); more; more = records_.next(&cursor)) {
        Record* record = records_.element(cursor);
        if (!record->pending_restore) continue;
        record->pending_restore = false;
        if (!entries.append(record->entries.view())) [[unlikely]] {
          if (first_failure == VgpuStatus::Ok) first_failure = VgpuStatus::OutOfMemory;
          erase_locked(record);
          dropped = true;
          break;
        }
        desc.id = record->id;
        desc.mem = record->mem;
        desc.flags = record->flags;
        desc.size = record->size;
        found = true;
        break;
      }
    }
    if (!found) {
      if (dropped) continue;   // one was dropped (its pending mark is gone): look for the rest
      break;
    }
    desc.entries = entries.view();
    VgpuStatus status = send_create(desc);
    uint8_t uuid[16] = {};
    const bool cross_device = (desc.flags & kBlobFlagUseCrossDevice) != 0;
    if (status == VgpuStatus::Ok && cross_device) {
      status = resources_.assign_uuid(desc.id, uuid);
      if (status != VgpuStatus::Ok) [[unlikely]] (void)resources_.unref(desc.id);   // created but unusable as before: take it away again
    }
    kernel::ScopedMutex guard(lock_);
    Record* record = find_locked(desc.id);
    if (!record) [[unlikely]] continue;
    if (status != VgpuStatus::Ok) [[unlikely]] {
      if (first_failure == VgpuStatus::Ok) first_failure = status;
      erase_locked(record);
      continue;
    }
    if (cross_device) {
      ByteView(record->uuid, sizeof(record->uuid)).copy_from(ConstByteView(uuid, sizeof(uuid)));
      record->has_uuid = true;
    }
  }
  return first_failure;
}

}  // namespace hardware::virtio_gpu
