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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirtGpuHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Utility/StringView.hpp"

namespace hardware::virtio_gpu {

using graphics::virtgpu::Box;
using graphics::virtgpu::GuestRun;
using graphics::virtgpu::Resource3d;

namespace {
constexpr uint32_t kTarget2d = 2;   // PIPE_TEXTURE_2D (section 10): the only target RESOURCE_CREATE takes without VIRGL (section 17)
constexpr uint32_t kNoRing = ~0u;

// The CPU's view of one run of guest memory (the kernel maps device addresses 1:1, DmaMemory.hpp).
ConstByteView run_bytes(const VgpuMemoryEntry& run) { return ConstByteView(driver::dma_pointer(run.address), run.length); }
}  // namespace

VgpuVirtGpuHost::VgpuVirtGpuHost(VgpuDevice& device, VgpuCapsets& capsets, VgpuContexts* contexts, VgpuBlobs* blobs, allocators::IAllocator& allocator)
    : device_(device),
      capsets_(capsets),
      contexts_(contexts),
      blobs_(blobs),
      allocator_(allocator),
      records_(allocator),
      attachments_(allocator),
      readbacks_(allocator),
      resources_(device.control(), allocator, &device.resource_ids()) {}

// --- GETPARAM and GET_CAPS (section 17)

bool VgpuVirtGpuHost::has_3d() const { return contexts_ != nullptr && device_.has(feature::kVirgl); }
bool VgpuVirtGpuHost::has_blob() const { return blobs_ != nullptr && device_.has(feature::kResourceBlob); }
bool VgpuVirtGpuHost::has_host_visible() const { return blobs_ != nullptr && blobs_->has_window(); }
bool VgpuVirtGpuHost::has_context_init() const { return device_.has(feature::kContextInit); }
bool VgpuVirtGpuHost::has_resource_uuid() const { return device_.has(feature::kResourceUuid); }
uint64_t VgpuVirtGpuHost::capset_mask() const { return device_.capset_mask(); }

bool VgpuVirtGpuHost::blob_alignment(uint32_t* alignment) const {
  if (!device_.has(feature::kBlobAlignment)) return false;   // (a normal answer: the device does not need one)
  *alignment = device_.blob_alignment();
  return true;
}

bool VgpuVirtGpuHost::capset_info(uint32_t id, uint32_t* max_version, uint32_t* max_size) const {
  VgpuCapsetInfo info;
  if (!capsets_.info(id, &info)) return false;
  *max_version = info.max_version;
  *max_size = info.max_size;
  return true;
}

uint32_t VgpuVirtGpuHost::read_capset(uint32_t id, uint32_t version, ByteView out) {
  uint32_t copied = 0;
  if (capsets_.get(id, version, out, &copied) != VgpuCapsets::Result::Ok) [[unlikely]] return 0;
  return copied;
}

// --- Contexts

uint32_t VgpuVirtGpuHost::create_context(uint32_t capset_id, ConstByteView name) {
  if (!has_3d()) [[unlikely]] return 0;
  VgpuContextParams params;
  params.capset_id = capset_id;
  // (rings are a CONTEXT_INIT parameter that never goes on the wire: with the feature every ring is allowed, the Session keeps NUM_RINGS)
  params.num_rings = has_context_init() ? VgpuContexts::kMaxRings : 0;
  params.debug_name = StringView(name.first(name.size() < kMaxNameBytes ? name.size() : kMaxNameBytes));
  uint32_t id = 0;
  if (contexts_->create(params, &id) != VgpuStatus::Ok) [[unlikely]] return 0;
  return id;
}

void VgpuVirtGpuHost::destroy_context(uint32_t context) {
  if (!contexts_) [[unlikely]] return;
  {
    // The host drops a context's attachments with it.
    kernel::ScopedMutex guard(lock_);
    for (uint64_t i = attachments_.count(); i-- > 0;)
      if (attachments_[i].context == context) (void)attachments_.remove_at(i);
  }
  (void)contexts_->destroy(context);
}

// --- Records

VgpuVirtGpuHost::Record* VgpuVirtGpuHost::find_locked(uint32_t id) {
  ObjectCursor cursor;
  for (bool more = records_.first(&cursor); more; more = records_.next(&cursor)) {
    Record* record = records_.element(cursor);
    if (record->id == id) return record;
  }
  return nullptr;
}

bool VgpuVirtGpuHost::add_record(uint32_t id, Kind kind, uint32_t blob_mem, ArrayView<const VgpuMemoryEntry> runs) {
  kernel::ScopedMutex guard(lock_);
  Record* record = records_.emplace(allocator_);
  if (!record) [[unlikely]] return false;
  record->id = id;
  record->kind = kind;
  record->blob_mem = blob_mem;
  if (!record->runs.append(runs)) [[unlikely]] {
    (void)records_.erase(record);
    return false;
  }
  return true;
}

void VgpuVirtGpuHost::forget_record(uint32_t id) {
  kernel::ScopedMutex guard(lock_);
  if (Record* record = find_locked(id)) (void)records_.erase(record);
  for (uint64_t i = readbacks_.count(); i-- > 0;)
    if (readbacks_[i].resource == id) (void)readbacks_.remove_at(i);
}

bool VgpuVirtGpuHost::entries_of(ArrayView<const GuestRun> pages, List<VgpuMemoryEntry>& out) {
  if (pages.empty() || pages.size() > VgpuResources::kMaxEntries) [[unlikely]] return false;
  if (!out.reserve(pages.size())) [[unlikely]] return false;
  for (const GuestRun& run : pages) {
    if (run.length == 0) [[unlikely]] return false;
    if (!out.push_back(VgpuMemoryEntry{run.address, run.length})) [[unlikely]] return false;
  }
  return true;
}

void VgpuVirtGpuHost::clean_backing(uint32_t resource) {
  kernel::ScopedMutex guard(lock_);
  if (const Record* record = find_locked(resource))
    for (const VgpuMemoryEntry& run : record->runs) driver::dma_clean(run_bytes(run));
}

void VgpuVirtGpuHost::invalidate_backing(uint32_t resource) {
  kernel::ScopedMutex guard(lock_);
  if (const Record* record = find_locked(resource))
    for (const VgpuMemoryEntry& run : record->runs) driver::dma_invalidate(run_bytes(run));
}

// --- Attachments (section 10 CTX_ATTACH_RESOURCE / CTX_DETACH_RESOURCE)

bool VgpuVirtGpuHost::attach(uint32_t context, uint32_t resource) {
  if (contexts_->attach_resource(context, resource) != VgpuStatus::Ok) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  for (const Attachment& a : attachments_)
    if (a.context == context && a.resource == resource) return true;   // (attached again: the host keeps one attachment)
  // Without memory for the record the resource stays attached but is not detached before its UNREF, which takes it off every context on
  // the host anyway (section 9): the attach itself succeeded.
  (void)attachments_.push_back(Attachment{resource, context});
  return true;
}

void VgpuVirtGpuHost::detach_everywhere(uint32_t resource) {
  if (!contexts_) return;
  for (;;) {
    uint32_t context = 0;
    {
      kernel::ScopedMutex guard(lock_);
      for (uint64_t i = 0; i < attachments_.count(); ++i)
        if (attachments_[i].resource == resource) {
          context = attachments_[i].context;
          (void)attachments_.remove_at(i);
          break;
        }
    }
    if (context == 0) return;
    (void)contexts_->detach_resource(context, resource);   // (a context destroyed meanwhile answers BadRequest: nothing to detach)
  }
}

bool VgpuVirtGpuHost::attach_resource(uint32_t context, uint32_t resource) {
  if (!has_3d()) [[unlikely]] return false;
  {
    kernel::ScopedMutex guard(lock_);
    if (!find_locked(resource)) [[unlikely]] return false;
  }
  return attach(context, resource);
}

void VgpuVirtGpuHost::undo_create(uint32_t id, Kind kind) {
  detach_everywhere(id);
  if (kind == Kind::Blob) {
    (void)blobs_->destroy(id);
  } else {
    kernel::ScopedMutex guard(resources_lock_);
    (void)resources_.unref(id);
  }
  forget_record(id);
}

// --- Resources

uint32_t VgpuVirtGpuHost::create_blob(uint32_t context, uint32_t blob_mem, uint32_t flags, uint64_t blob_id, uint64_t size,
                                      ArrayView<const GuestRun> pages) {
  if (!has_blob()) [[unlikely]] return 0;
  List<VgpuMemoryEntry> entries(allocator_);
  if (!pages.empty() && !entries_of(pages, entries)) [[unlikely]] return 0;
  const uint32_t id = device_.resource_ids().allocate();
  if (id == 0) [[unlikely]] return 0;
  VgpuBlobDesc desc;
  desc.id = id;
  desc.ctx = context;
  desc.mem = blob_mem;
  desc.flags = flags;
  desc.blob_id = blob_id;
  desc.size = size;
  desc.entries = entries.view();
  if (blobs_->create(desc) != VgpuStatus::Ok) [[unlikely]] return 0;   // (VgpuBlobs checks section 9's and 17's rules first)
  if (!add_record(id, Kind::Blob, blob_mem, entries.view())) [[unlikely]] {
    (void)blobs_->destroy(id);
    return 0;
  }
  // Section 10: the blob is visible to the context's stream once attached (Linux attaches it when its handle is opened).
  if (context != 0 && has_3d() && !attach(context, id)) [[unlikely]] {
    undo_create(id, Kind::Blob);
    return 0;
  }
  return id;
}

uint32_t VgpuVirtGpuHost::create_resource_3d(uint32_t context, const Resource3d& d, ArrayView<const GuestRun> pages) {
  List<VgpuMemoryEntry> entries(allocator_);
  if (!entries_of(pages, entries)) [[unlikely]] return 0;   // (section 17: RESOURCE_CREATE always has its backing, at least one page)
  const bool virgl = has_3d();
  // Section 17: without VIRGL only what RESOURCE_CREATE_2D can describe.
  if (!virgl && (d.target != kTarget2d || d.depth > 1 || d.samples > 1 || d.last_level > 1 || d.array_size > 1 ||
                 !VgpuResources::format_known(d.format))) [[unlikely]]
    return 0;
  if (virgl && context != 0 && !contexts_->exists(context)) [[unlikely]] return 0;
  const uint32_t id = device_.resource_ids().allocate();
  if (id == 0) [[unlikely]] return 0;
  const Kind kind = virgl ? Kind::Resource3d : Kind::Resource2d;
  // Recorded before the commands go, so that a failure below finds it.
  if (!add_record(id, kind, 0, entries.view())) [[unlikely]] return 0;
  for (const VgpuMemoryEntry& run : entries) driver::dma_clean(run_bytes(run));
  VgpuStatus status = VgpuStatus::Ok;
  {
    kernel::ScopedMutex guard(resources_lock_);
    if (virgl) {
      VgpuResources::Create3d c;
      c.id = id;
      c.ctx = context;
      c.target = d.target, c.format = d.format, c.bind = d.bind, c.width = d.width, c.height = d.height, c.depth = d.depth;
      c.array_size = d.array_size, c.last_level = d.last_level, c.nr_samples = d.samples, c.flags = d.flags;
      status = resources_.create_3d_backed(c, entries.view());
    } else {
      status = resources_.create_2d_backed(id, d.format, d.width, d.height, entries.view());
    }
  }
  if (status != VgpuStatus::Ok) [[unlikely]] {
    forget_record(id);   // (a failed attach after the create was unreferenced by VgpuResources already)
    return 0;
  }
  if (virgl && context != 0 && !attach(context, id)) [[unlikely]] {
    undo_create(id, kind);
    return 0;
  }
  return id;
}

bool VgpuVirtGpuHost::unref_resource(uint32_t resource) {
  Kind kind = Kind::Resource3d;
  {
    kernel::ScopedMutex guard(lock_);
    const Record* record = find_locked(resource);
    if (!record) [[unlikely]] return false;
    kind = record->kind;
  }
  detach_everywhere(resource);
  VgpuStatus status = VgpuStatus::Ok;
  if (kind == Kind::Blob) {
    status = blobs_->destroy(resource);   // (UNMAP_BLOB first when still mapped, section 9 step 5)
  } else {
    kernel::ScopedMutex guard(resources_lock_);
    status = resources_.unref(resource);
  }
  forget_record(resource);
  return status == VgpuStatus::Ok;
}

bool VgpuVirtGpuHost::map_blob(uint32_t context, uint32_t resource, uint64_t size, uint64_t* physical, uint32_t* map_info) {
  (void)context;   // (MAP_BLOB names the resource only; the context is the one the blob was made on)
  if (!blobs_) [[unlikely]] return false;
  {
    kernel::ScopedMutex guard(lock_);
    const Record* record = find_locked(resource);
    if (!record || record->kind != Kind::Blob) [[unlikely]] return false;
  }
  VgpuBlobMapping mapping;
  if (blobs_->map(resource, &mapping) != VgpuStatus::Ok) [[unlikely]] return false;
  if (size > mapping.bytes) [[unlikely]] {   // (more than the blob: the caller would map beyond its range)
    (void)blobs_->unmap(resource);
    return false;
  }
  {
    kernel::ScopedMutex guard(lock_);
    if (Record* record = find_locked(resource)) record->mapped_physical = mapping.physical;
  }
  *physical = mapping.physical;
  *map_info = mapping.map_info;
  return true;
}

bool VgpuVirtGpuHost::unmap_blob(uint32_t context, uint32_t resource, uint64_t physical) {
  (void)context;
  if (!blobs_) [[unlikely]] return false;
  {
    kernel::ScopedMutex guard(lock_);
    Record* record = find_locked(resource);
    if (!record || record->kind != Kind::Blob || record->mapped_physical == 0 || record->mapped_physical != physical) [[unlikely]] return false;
    record->mapped_physical = 0;
  }
  return blobs_->unmap(resource) == VgpuStatus::Ok;
}

// --- Transfers

void VgpuVirtGpuHost::settle_readbacks() {
  for (;;) {
    uint32_t resource = 0;
    {
      kernel::ScopedMutex guard(lock_);
      for (uint64_t i = 0; i < readbacks_.count(); ++i)
        if (device_.control().fence_done(readbacks_[i].fence)) {
          resource = readbacks_[i].resource;
          (void)readbacks_.remove_at(i);
          break;
        }
    }
    if (resource == 0) return;
    invalidate_backing(resource);   // (the device's writes made visible to the CPU before the Session's WAIT lets anyone read)
  }
}

uint64_t VgpuVirtGpuHost::transfer(uint32_t context, uint32_t resource, bool to_host, const Box& box, uint32_t level, uint64_t offset,
                                   uint32_t stride, uint32_t layer_stride) {
  Kind kind = Kind::Resource3d;
  {
    kernel::ScopedMutex guard(lock_);
    const Record* record = find_locked(resource);
    if (!record) [[unlikely]] return 0;
    kind = record->kind;
  }
  if (to_host) clean_backing(resource);
  VgpuStatus status = VgpuStatus::Ok;
  if (kind == Kind::Resource2d) {
    // Section 17: without VIRGL a transfer to the host is TRANSFER_TO_HOST_2D of the box's rectangle; there is no way back.
    if (!to_host || box.z != 0 || box.d > 1 || level != 0) [[unlikely]] return 0;
    const VgpuRect rect{box.x, box.y, box.w, box.h};
    kernel::ScopedMutex guard(resources_lock_);
    return resources_.transfer_to_host_2d_async(resource, rect, offset, &status);
  }
  if (!has_3d()) [[unlikely]] return 0;
  VgpuTransfer3d t;
  t.ctx = context;
  t.resource = resource;
  t.level = level;
  t.box = VgpuBox{box.x, box.y, box.z, box.w, box.h, box.d};
  t.offset = offset;
  t.stride = stride;
  t.layer_stride = layer_stride;
  if (!to_host) {
    // Room for its readback first: with every place taken the oldest are waited for (they are done long before 256 more transfers).
    settle_readbacks();
    bool room = false;
    {
      kernel::ScopedMutex guard(lock_);
      room = readbacks_.count() < kMaxReadbacks;
    }
    if (!room) [[unlikely]] {
      uint64_t oldest = 0;
      {
        kernel::ScopedMutex guard(lock_);
        if (readbacks_.count() > 0) oldest = readbacks_[0].fence;
      }
      if (oldest) (void)device_.control().wait_fence(oldest, kBufferWaitUs);
      settle_readbacks();
      kernel::ScopedMutex guard(lock_);
      if (readbacks_.count() >= kMaxReadbacks) [[unlikely]] return 0;
    }
  }
  const uint64_t fence = contexts_->transfer_async(to_host, t, &status);
  if (fence == 0 || to_host) return fence;
  bool remembered = false;
  {
    kernel::ScopedMutex guard(lock_);
    remembered = readbacks_.push_back(Readback{fence, resource});
  }
  if (!remembered) [[unlikely]] {
    // No memory to remember it: the transfer is waited for here and the backing invalidated at once.
    const VgpuStatus waited = device_.control().wait_fence(fence, kBufferWaitUs);
    if (waited != VgpuStatus::Ok && waited != VgpuStatus::DeviceError) [[unlikely]] return 0;
    invalidate_backing(resource);
  }
  return fence;
}

// --- Submissions

void VgpuVirtGpuHost::reap_buffers_locked() {
  for (SubmitBuffer& b : buffers_)
    if (b.state == BufferState::InFlight && device_.control().fence_done(b.fence)) {
      b.state = BufferState::Free;
      b.fence = 0;
    }
}

int32_t VgpuVirtGpuHost::reserve_buffer(uint64_t bytes) {
  const uint64_t start = device_.time().now_us();
  for (;;) {
    uint64_t oldest = 0;
    {
      kernel::ScopedMutex guard(buffers_lock_);
      reap_buffers_locked();
      int32_t pick = -1;
      // The smallest free buffer that is large enough, otherwise any free one (it grows).
      for (uint32_t i = 0; i < kSubmitBuffers; ++i) {
        const SubmitBuffer& b = buffers_[i];
        if (b.state != BufferState::Free) {
          if (b.state == BufferState::InFlight && (oldest == 0 || b.fence < oldest)) oldest = b.fence;
          continue;
        }
        const bool fits = b.memory.size() >= bytes;
        if (pick < 0) {
          pick = static_cast<int32_t>(i);
          continue;
        }
        const SubmitBuffer& p = buffers_[pick];
        const bool pick_fits = p.memory.size() >= bytes;
        if ((fits && !pick_fits) || (fits && pick_fits && b.memory.size() < p.memory.size())) pick = static_cast<int32_t>(i);
      }
      if (pick >= 0) {
        SubmitBuffer& b = buffers_[pick];
        if (b.memory.size() < bytes && !b.memory.allocate(allocator_, bytes)) [[unlikely]] return -1;
        b.state = BufferState::Reserved;
        return pick;
      }
    }
    // Every buffer holds a stream the device has not finished: wait for the oldest (outside the lock).
    if (device_.time().now_us() - start >= kBufferWaitUs) [[unlikely]] return -1;
    if (oldest == 0 || device_.control().wait_fence(oldest, kBufferWaitUs) == VgpuStatus::NotRunning) [[unlikely]] return -1;
  }
}

uint64_t VgpuVirtGpuHost::submit(uint32_t context, ConstByteView commands, uint32_t ring) {
  if (!has_3d() || commands.size() > VgpuContexts::kMaxSubmitBytes) [[unlikely]] return 0;
  if (ring != kNoRing && ring >= VgpuContexts::kMaxRings) [[unlikely]] return 0;
  const int32_t ring_index = ring == kNoRing ? -1 : static_cast<int32_t>(ring);
  VgpuStatus status = VgpuStatus::Ok;
  if (commands.size() <= VgpuContexts::kInlineStream) return contexts_->submit(context, commands, ring_index, &status);
  const int32_t index = reserve_buffer(commands.size());
  if (index < 0) [[unlikely]] return 0;
  SubmitBuffer& b = buffers_[index];   // (Reserved: no other caller touches it until it is released below)
  const ByteView into = b.memory.view();
  (void)into.copy_from(commands);      // (the buffer is at least commands.size() bytes: reserve_buffer)
  driver::dma_clean(into.first(commands.size()));
  const VgpuVirtqueue::Segment segment{b.memory.bus(), static_cast<uint32_t>(commands.size()), false};
  const uint64_t fence = contexts_->submit_segments(context, ArrayView<const VgpuVirtqueue::Segment>(&segment, 1), ring_index, &status);
  kernel::ScopedMutex guard(buffers_lock_);
  // A stream that was not sent frees its buffer; one that was is kept until the fence is done, also when it is never answered.
  b.state = fence ? BufferState::InFlight : BufferState::Free;
  b.fence = fence;
  return fence;
}

// --- Fences

bool VgpuVirtGpuHost::fence_signaled(uint64_t fence) {
  const bool done = device_.control().fence_done(fence);
  if (done) settle_readbacks();
  return done;
}

bool VgpuVirtGpuHost::wait_fence(uint64_t fence, uint64_t timeout_us) {
  const VgpuStatus status = device_.control().wait_fence(fence, timeout_us);
  // An error answer completes the fence too (Linux signals it whatever the response).
  const bool done = status == VgpuStatus::Ok || status == VgpuStatus::DeviceError;
  if (done) settle_readbacks();
  return done;
}

// --- Reset and introspection

void VgpuVirtGpuHost::device_reset(bool keep_guest_blobs) {
  {
    kernel::ScopedMutex guard(lock_);
    ObjectCursor cursor;
    bool more = records_.first(&cursor);
    while (more) {
      Record* record = records_.element(cursor);
      const bool keep = keep_guest_blobs && record->kind == Kind::Blob && record->blob_mem == wire::kBlobMemGuest;
      if (keep) {
        record->mapped_physical = 0;
        more = records_.next(&cursor);
      } else {
        more = records_.erase(&cursor);
      }
    }
    attachments_.clear();
    readbacks_.clear();
  }
  {
    kernel::ScopedMutex guard(resources_lock_);
    resources_.device_reset();
  }
  kernel::ScopedMutex guard(buffers_lock_);
  for (SubmitBuffer& b : buffers_) {   // (the device reads none of them any more)
    b.memory.release();
    b.fence = 0;
    b.state = BufferState::Free;
  }
}

uint32_t VgpuVirtGpuHost::resource_count() {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(records_.count());
}

uint32_t VgpuVirtGpuHost::attachment_count() {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(attachments_.count());
}

uint32_t VgpuVirtGpuHost::buffers_in_flight() {
  kernel::ScopedMutex guard(buffers_lock_);
  reap_buffers_locked();
  uint32_t n = 0;
  for (const SubmitBuffer& b : buffers_) n += b.state != BufferState::Free;
  return n;
}

uint32_t VgpuVirtGpuHost::pending_readbacks() {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(readbacks_.count());
}

}  // namespace hardware::virtio_gpu
