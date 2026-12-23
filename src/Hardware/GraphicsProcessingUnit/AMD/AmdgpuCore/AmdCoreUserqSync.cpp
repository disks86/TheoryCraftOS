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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserqSync.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_core {

using namespace uapi_err;
using namespace userq_sync;
namespace d = uapi::drm;

namespace {

uint64_t get(ConstByteView bytes, const uapi::UapiField& field) { return uapi_get(bytes, field).value_or(0); }

// The fences WAIT gathers, in the order it gathers them, in room for `room` of them; a fence beyond the room is waited for at once.
class Collector {
 public:
  Collector(allocators::IAllocator& allocator, IAmdUserqSyncPlatform& platform, uint32_t room)
      : fences_(allocator), platform_(platform), room_(room) {}
  [[nodiscard]] int add(const AmdFenceRef& fence) {
    if (fences_.count() >= room_) return fence->signaled() ? 0 : platform_.wait_interruptible(*fence);
    if (!fences_.push_back(fence)) [[unlikely]] return kEnomem;
    return 0;
  }
  List<AmdFenceRef>& fences() { return fences_; }

 private:
  List<AmdFenceRef> fences_;
  IAmdUserqSyncPlatform& platform_;
  uint32_t room_;
};

// A user-queue fence of WAIT's answer.
struct UserqEntry {
  uint64_t context = 0;
  uint64_t value = 0;
  uint32_t fence = 0;   // its index in the collected list
};

// Orders `order` (indices into `entries`) by context, the newest value of a context first (dma_fence_dedup_array's order). A heap
// sort: no allocation, O(n log n) for the 65535 entries WAIT may collect.
bool entry_before(const UserqEntry& a, const UserqEntry& b) { return a.context != b.context ? a.context < b.context : a.value > b.value; }

void sift_down(ArrayView<uint32_t> order, ArrayView<const UserqEntry> entries, uint64_t root, uint64_t end) {
  for (;;) {
    uint64_t child = 2 * root + 1;
    if (child >= end) return;
    if (child + 1 < end && entry_before(entries[order[child]], entries[order[child + 1]])) ++child;
    if (!entry_before(entries[order[root]], entries[order[child]])) return;
    const uint32_t swap = order[root];
    order[root] = order[child];
    order[child] = swap;
    root = child;
  }
}

void sort_entries(ArrayView<uint32_t> order, ArrayView<const UserqEntry> entries) {
  const uint64_t n = order.size();
  for (uint64_t i = n / 2; i-- > 0;) sift_down(order, entries, i, n);
  for (uint64_t end = n; end > 1; --end) {
    const uint32_t swap = order[0];
    order[0] = order[end - 1];
    order[end - 1] = swap;
    sift_down(order, entries, 0, end - 1);
  }
}

}  // namespace

int AmdCoreUserqSync::copy_handles(uint64_t address, uint32_t count, List<uint32_t>& out) {
  if (!out.resize(count)) [[unlikely]] return kEnomem;
  if (count == 0) return 0;
  ByteBuffer bytes(allocator_);
  if (!bytes.put_zeros(uint64_t{count} * 4)) [[unlikely]] return kEnomem;
  if (!platform_.copy_from_user(address, bytes.writable_view())) [[unlikely]] return kEfault;
  ByteReader reader(bytes.view());
  for (uint32_t& handle : out.view()) handle = reader.le32();
  return 0;
}

int AmdCoreUserqSync::copy_points(uint64_t address, uint32_t count, List<uint64_t>& out) {
  if (!out.resize(count)) [[unlikely]] return kEnomem;
  if (count == 0) return 0;
  ByteBuffer bytes(allocator_);
  if (!bytes.put_zeros(uint64_t{count} * 8)) [[unlikely]] return kEnomem;
  if (!platform_.copy_from_user(address, bytes.writable_view())) [[unlikely]] return kEfault;
  ByteReader reader(bytes.view());
  for (uint64_t& point : out.view()) point = reader.le64();
  return 0;
}

// drm_gem_objects_lookup: nothing for a count of 0; else the handles copied (EFAULT) and each looked up (ENOENT).
int AmdCoreUserqSync::lookup_buffers(uint64_t address, uint32_t count, List<AmdGemRef>& out) {
  if (count == 0) return 0;
  if (!out.resize(count)) [[unlikely]] return kEnomem;
  List<uint32_t> handles(allocator_);
  const int copied = copy_handles(address, count, handles);
  if (copied != 0) [[unlikely]] return copied;
  for (uint32_t i = 0; i < count; ++i) {
    out[i] = gem_.lookup(handles[i]);
    if (!out[i]) [[unlikely]] {
      out.clear();
      return kEnoent;
    }
  }
  return 0;
}

int AmdCoreUserqSync::find_for_submit(uint32_t handle, uint64_t point, AmdFenceRef* out) {
  IAmdSyncObjects* sync = platform_.sync_objects();
  if (sync == nullptr) [[unlikely]] return kEnoent;
  const int found = sync->find_fence_for_submit(handle, point, out);
  if (found != 0) [[unlikely]] return found;
  if (!*out) [[unlikely]] return kEinval;   // (a layer that reports success must give a fence)
  return 0;
}

// --- USERQ_SIGNAL -------------------------------------------------------------------------------------------------------------------------

int AmdCoreUserqSync::signal_ioctl(ByteView args) {
  namespace f = d::drm_amdgpu_userq_signal;
  if (!enabled_) [[unlikely]] return kEnotsupp;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t read_count = static_cast<uint32_t>(get(args, f::num_bo_read_handles));
  const uint32_t write_count = static_cast<uint32_t>(get(args, f::num_bo_write_handles));
  if (write_count > kMaxHandles || read_count > kMaxHandles) [[unlikely]] return kEinval;

  const uint32_t sync_count = static_cast<uint32_t>(get(args, f::num_syncobj_handles));
  List<uint32_t> syncobjs(allocator_);
  int r = copy_handles(get(args, f::syncobj_handles), sync_count, syncobjs);
  if (r != 0) [[unlikely]] return r;
  const uint64_t points_address = get(args, f::syncobj_points);
  List<uint64_t> points(allocator_);
  if (points_address != 0) {
    r = copy_points(points_address, sync_count, points);
    if (r != 0) [[unlikely]] return r;
  }
  IAmdSyncObjects* sync = platform_.sync_objects();
  for (const uint32_t handle : syncobjs.view()) {
    if (sync == nullptr || !sync->exists(handle)) [[unlikely]] return kEnoent;
  }

  List<AmdGemRef> reads(allocator_), writes(allocator_);
  r = lookup_buffers(get(args, f::bo_read_handles), read_count, reads);
  if (r != 0) [[unlikely]] return r;
  r = lookup_buffers(get(args, f::bo_write_handles), write_count, writes);
  if (r != 0) [[unlikely]] return r;

  // The fence (ENOENT for an unknown queue, the write pointer's read error).
  AmdFenceRef fence;
  r = queues_.signal(static_cast<uint32_t>(get(args, f::queue_id)), &fence, nullptr);
  if (r != 0) [[unlikely]] return r;

  // Published in the buffers and the sync objects. The fence exists from here on and signals whatever happens below; a buffer or
  // sync object that could not take it is reported.
  for (const AmdGemRef& bo : reads.view()) {
    if (!bo->reservation().add(fence, FenceUsage::kRead)) [[unlikely]] return kEnomem;
  }
  for (const AmdGemRef& bo : writes.view()) {
    if (!bo->reservation().add(fence, FenceUsage::kWrite)) [[unlikely]] return kEnomem;
  }
  for (uint32_t i = 0; i < sync_count; ++i) {
    const uint64_t point = points_address != 0 ? points[i] : 0;
    r = sync->signal(syncobjs[i], point, fence);
    if (r != 0) [[unlikely]] return r;
  }
  return 0;
}

// --- USERQ_WAIT ---------------------------------------------------------------------------------------------------------------------------

int AmdCoreUserqSync::wait_ioctl(ByteView args) {
  namespace f = d::drm_amdgpu_userq_wait;
  if (!enabled_) [[unlikely]] return kEnotsupp;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t read_count = static_cast<uint32_t>(get(args, f::num_bo_read_handles));
  const uint32_t write_count = static_cast<uint32_t>(get(args, f::num_bo_write_handles));
  if (write_count > kMaxHandles || read_count > kMaxHandles) [[unlikely]] return kEinval;

  List<uint32_t> syncobjs(allocator_), timelines(allocator_);
  List<uint64_t> points(allocator_);
  int r = copy_handles(get(args, f::syncobj_handles), static_cast<uint32_t>(get(args, f::num_syncobj_handles)), syncobjs);
  if (r != 0) [[unlikely]] return r;
  const uint32_t timeline_count = static_cast<uint32_t>(get(args, f::num_syncobj_timeline_handles));
  r = copy_handles(get(args, f::syncobj_timeline_handles), timeline_count, timelines);
  if (r != 0) [[unlikely]] return r;
  r = copy_points(get(args, f::syncobj_timeline_points), timeline_count, points);
  if (r != 0) [[unlikely]] return r;
  List<AmdGemRef> reads(allocator_), writes(allocator_);
  r = lookup_buffers(get(args, f::bo_read_handles), read_count, reads);
  if (r != 0) [[unlikely]] return r;
  r = lookup_buffers(get(args, f::bo_write_handles), write_count, writes);
  if (r != 0) [[unlikely]] return r;

  if (get(args, f::num_fences) != 0) return wait_return(args, syncobjs.view(), timelines.view(), points.view(), reads.view(), writes.view());

  // Count only: what the caller must make room for.
  uint64_t count = 0;
  for (uint32_t i = 0; i < timeline_count; ++i) {
    AmdFenceRef fence;
    r = find_for_submit(timelines[i], points[i], &fence);
    if (r != 0) [[unlikely]] return r;
    ++count;
  }
  for (const uint32_t handle : syncobjs.view()) {
    AmdFenceRef fence;
    r = find_for_submit(handle, 0, &fence);
    if (r != 0) [[unlikely]] return r;
    ++count;
  }
  List<AmdFenceRef> fences(allocator_);
  for (const AmdGemRef& bo : reads.view()) {
    if (!bo->reservation().collect(FenceUsage::kRead, fences)) [[unlikely]] return kEnomem;
  }
  for (const AmdGemRef& bo : writes.view()) {
    if (!bo->reservation().collect(FenceUsage::kWrite, fences)) [[unlikely]] return kEnomem;
  }
  count += fences.count();
  (void)uapi_put(args, f::num_fences, count < kMaxCount ? count : kMaxCount);
  return 0;
}

int AmdCoreUserqSync::wait_return(ByteView args, ArrayView<const uint32_t> syncobjs, ArrayView<const uint32_t> timelines,
                                  ArrayView<const uint64_t> points, ArrayView<const AmdGemRef> reads, ArrayView<const AmdGemRef> writes) {
  namespace f = d::drm_amdgpu_userq_wait;
  namespace info = d::drm_amdgpu_userq_fence_info;
  const uint32_t room = static_cast<uint32_t>(get(args, f::num_fences));
  ByteBuffer out(allocator_);
  if (!out.put_zeros(uint64_t{room} * info::kSize)) [[unlikely]] return kEnomem;
  Collector collector(allocator_, platform_, room);
  List<AmdFenceRef>& fences = collector.fences();
  if (!fences.reserve(room)) [[unlikely]] return kEnomem;

  // Timeline points, then sync objects, then the buffers' fences.
  int r = 0;
  for (uint64_t i = 0; i < timelines.size(); ++i) {
    AmdFenceRef fence;
    r = find_for_submit(timelines[i], points[i], &fence);
    if (r != 0) [[unlikely]] return r;
    r = collector.add(fence);
    if (r != 0) [[unlikely]] return r;
  }
  for (const uint32_t handle : syncobjs) {
    AmdFenceRef fence;
    r = find_for_submit(handle, 0, &fence);
    if (r != 0) [[unlikely]] return r;
    r = collector.add(fence);
    if (r != 0) [[unlikely]] return r;
  }
  List<AmdFenceRef> found(allocator_);
  for (const AmdGemRef& bo : reads) {
    found.clear();
    if (!bo->reservation().collect(FenceUsage::kRead, found)) [[unlikely]] return kEnomem;
    for (const AmdFenceRef& fence : found.view()) {
      r = collector.add(fence);
      if (r != 0) [[unlikely]] return r;
    }
  }
  for (const AmdGemRef& bo : writes) {
    found.clear();
    if (!bo->reservation().collect(FenceUsage::kWrite, found)) [[unlikely]] return kEnomem;
    for (const AmdFenceRef& fence : found.view()) {
      r = collector.add(fence);
      if (r != 0) [[unlikely]] return r;
    }
  }

  // The newest user-queue fence of each queue, in queue order; the others are waited for here.
  List<UserqEntry> entries(allocator_);
  List<uint32_t> order(allocator_);
  if (!entries.reserve(fences.count()) || !order.reserve(fences.count())) [[unlikely]] return kEnomem;
  for (uint64_t i = 0; i < fences.count(); ++i) {
    const AmdUserqSlotRef& slot = fences[i]->user_queue_slot();
    if (!slot) continue;
    UserqEntry entry;
    entry.context = slot->context();
    entry.value = fences[i]->user_queue_value();
    entry.fence = static_cast<uint32_t>(i);
    (void)order.push_back(static_cast<uint32_t>(entries.count()));   // (room reserved above)
    (void)entries.push_back(entry);
  }
  sort_entries(order.view(), entries.view());

  const uint32_t waitq = static_cast<uint32_t>(get(args, f::waitq_id));
  if (!queues_.exists(waitq)) [[unlikely]] return kEinval;
  for (const AmdFenceRef& fence : fences.view()) {
    if (fence->user_queue_slot() || fence->signaled()) continue;   // (a duplicate is signalled by its first wait)
    r = platform_.wait_interruptible(*fence);
    if (r != 0) [[unlikely]] return r;
  }
  List<AmdUserqSlotRef> slots(allocator_);
  if (!slots.reserve(order.count())) [[unlikely]] return kEnomem;
  uint32_t written = 0;
  bool first = true;
  uint64_t last_context = 0;
  for (const uint32_t index : order.view()) {
    const UserqEntry& entry = entries[index];
    if (!first && entry.context == last_context) continue;   // an older fence of the same queue
    first = false;
    last_context = entry.context;
    const AmdCoreFence& fence = *fences[entry.fence];
    const ByteView pair = out.writable_view().subview(uint64_t{written} * info::kSize, info::kSize);
    (void)uapi_put(pair, info::va, fence.user_queue_slot()->va());
    (void)uapi_put(pair, info::value, entry.value);
    (void)slots.push_back(fence.user_queue_slot());   // (room reserved above)
    ++written;
  }
  r = queues_.hold(waitq, slots.view());
  if (r != 0) [[unlikely]] return r;
  (void)uapi_put(args, f::num_fences, written);
  if (written == 0) return 0;   // (a copy of nothing never faults)
  if (!platform_.copy_to_user(get(args, f::out_fences), out.view().first(uint64_t{written} * info::kSize))) [[unlikely]] return kEfault;
  return 0;
}

}  // namespace hardware::amd_core
