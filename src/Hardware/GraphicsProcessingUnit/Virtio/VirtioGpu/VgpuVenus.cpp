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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVenus.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuShared.hpp"

namespace hardware::virtio_gpu {

using namespace wire::venus;

const char* vgpu_venus_status_name(VgpuVenusStatus status) {
  switch (status) {
    case VgpuVenusStatus::Ok: return "ok";
    case VgpuVenusStatus::Unsupported: return "Venus not supported by the device";
    case VgpuVenusStatus::BadRequest: return "bad request";
    case VgpuVenusStatus::NotOpen: return "not open";
    case VgpuVenusStatus::OutOfMemory: return "out of memory";
    case VgpuVenusStatus::DeviceError: return "device command failed";
    case VgpuVenusStatus::Timeout: return "the host did not advance";
    case VgpuVenusStatus::Fatal: return "the host gave up on the context";
    case VgpuVenusStatus::Lost: return "the ring monitor stopped reporting";
    case VgpuVenusStatus::Busy: return "no free ring";
  }
  return "?";
}

namespace {
// Commands the host accepts only from a SUBMIT_3D stream (companion "Ring checks": found in a ring they make the context fatal).
bool submit_3d_only(uint32_t type) {
  return type == kVkCreateRingMESA || type == kVkDestroyRingMESA || type == kVkNotifyRingMESA || type == kVkWriteRingExtraMESA ||
         type == kVkSubmitVirtqueueSeqnoMESA;
}
uint32_t first_type(ConstByteView commands) {
  ByteReader in(commands);
  return in.le32();
}
uint64_t round_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }
}  // namespace

// ================================================================ context

VgpuVenusStatus VgpuVenusContext::fail_device(VgpuStatus status) {
  device_status_ = status;
  switch (status) {
    case VgpuStatus::Ok: return VgpuVenusStatus::Ok;
    case VgpuStatus::Timeout: return VgpuVenusStatus::Timeout;
    case VgpuStatus::OutOfMemory: return VgpuVenusStatus::OutOfMemory;
    case VgpuStatus::BadRequest: return VgpuVenusStatus::BadRequest;
    default: return VgpuVenusStatus::DeviceError;
  }
}

VgpuVenusStatus VgpuVenusContext::open(StringView debug_name) {
  if (open_) [[unlikely]] return VgpuVenusStatus::BadRequest;
  // Step 1: 3D_FEATURES (VIRGL), RESOURCE_BLOB, CONTEXT_INIT and HOST_VISIBLE (the window).
  if (!device_.has(feature::kVirgl) || !device_.has(feature::kContextInit) || !device_.has(feature::kResourceBlob) || !blobs_.has_window())
    [[unlikely]]
    return VgpuVenusStatus::Unsupported;
  // Step 2.
  switch (vgpu_read_venus_capset(capsets_, capset_)) {
    case VgpuCapsets::Result::Ok: break;
    case VgpuCapsets::Result::Timeout: return VgpuVenusStatus::Timeout;
    case VgpuCapsets::Result::OutOfMemory: return VgpuVenusStatus::OutOfMemory;
    default: return VgpuVenusStatus::Unsupported;
  }
  if (!capset_.usable()) [[unlikely]] return VgpuVenusStatus::Unsupported;
  // Step 3.
  device_status_ = VgpuStatus::Ok;
  VgpuContextParams params;
  params.capset_id = wire::kCapsetVenus;
  params.num_rings = kVirtioRings;
  params.debug_name = debug_name;
  const VgpuStatus created = contexts_.create(params, &ctx_);
  if (created != VgpuStatus::Ok) [[unlikely]] {
    ctx_ = 0;
    return fail_device(created);
  }
  __atomic_store_n(&fatal_, false, __ATOMIC_RELEASE);
  queue_rings_ = 1;   // ring 0: CPU fences
  open_ = true;
  return VgpuVenusStatus::Ok;
}

void VgpuVenusContext::close() {
  if (!open_) return;
  for (;;) {
    VgpuVenusRing* ring = nullptr;
    {
      kernel::ScopedMutex guard(lock_);
      for (VgpuVenusRing* r : rings_) {
        if (r) {
          ring = r;
          break;
        }
      }
    }
    if (!ring) break;
    (void)ring->destroy();   // unregisters it (also when the host no longer answers)
  }
  for (;;) {
    uint32_t id = 0;
    {
      kernel::ScopedMutex guard(lock_);
      if (memory_.count() == 0) break;
      id = memory_[memory_.count() - 1].resource;
    }
    (void)destroy_memory_blob(id);
    kernel::ScopedMutex guard(lock_);
    const int64_t at = find_memory_locked(id);
    if (at >= 0) (void)memory_.remove_at(static_cast<uint64_t>(at));   // (a destroy the device refused: the record goes anyway)
  }
  (void)contexts_.destroy(ctx_);
  ctx_ = 0;
  open_ = false;
}

bool VgpuVenusContext::register_ring(VgpuVenusRing* ring) {
  kernel::ScopedMutex guard(lock_);
  for (VgpuVenusRing*& slot : rings_) {
    if (!slot) {
      slot = ring;
      return true;
    }
  }
  return false;
}

void VgpuVenusContext::unregister_ring(VgpuVenusRing* ring) {
  kernel::ScopedMutex guard(lock_);
  for (VgpuVenusRing*& slot : rings_)
    if (slot == ring) slot = nullptr;
}

VgpuVenusStatus VgpuVenusContext::create_shmem(uint64_t bytes, VgpuVenusShmem* out) {
  if (!open_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  const uint64_t alignment = blobs_.alignment();
  if (bytes == 0 || bytes > ~uint64_t{0} - alignment) [[unlikely]] return VgpuVenusStatus::BadRequest;
  const uint64_t size = round_up(bytes, alignment);
  const uint32_t id = device_.resource_ids().allocate();
  if (id == 0) [[unlikely]] return VgpuVenusStatus::OutOfMemory;
  VgpuBlobDesc desc;
  desc.id = id;
  desc.ctx = ctx_;
  desc.mem = wire::kBlobMemHost3d;
  desc.flags = wire::kBlobFlagUseMappable;
  desc.blob_id = 0;   // plain host shared memory (supports_blob_id_0)
  desc.size = size;
  const VgpuStatus created = blobs_.create(desc);
  if (created != VgpuStatus::Ok) [[unlikely]] return fail_device(created);
  const VgpuStatus attached = contexts_.attach_resource(ctx_, id);
  VgpuBlobMapping mapping;
  const VgpuStatus mapped = attached == VgpuStatus::Ok ? blobs_.map(id, &mapping) : attached;
  if (mapped != VgpuStatus::Ok) [[unlikely]] {
    if (attached == VgpuStatus::Ok) (void)contexts_.detach_resource(ctx_, id);
    (void)blobs_.destroy(id);
    return fail_device(mapped);
  }
  out->resource = id;
  out->size = size;
  if (!out->memory.map(mapper_, mapping, size)) [[unlikely]] {
    VgpuVenusShmem undo = *out;
    destroy_shmem(undo);
    *out = VgpuVenusShmem();
    return VgpuVenusStatus::Unsupported;
  }
  return VgpuVenusStatus::Ok;
}

void VgpuVenusContext::destroy_shmem(VgpuVenusShmem& shmem) {
  if (shmem.resource == 0) return;
  shmem.memory.drop();
  (void)contexts_.detach_resource(ctx_, shmem.resource);
  (void)blobs_.destroy(shmem.resource);   // UNMAP_BLOB, then UNREF
  shmem = VgpuVenusShmem();
}

VgpuVenusStatus VgpuVenusContext::submit_stream(ConstByteView stream, int32_t ring, uint64_t* fence) {
  if (fence) *fence = 0;
  if (!open_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  if (fatal()) [[unlikely]] return VgpuVenusStatus::Fatal;   // every SUBMIT_3D of a fatal context fails on the host
  if (stream.empty() || (stream.size() & 3u) != 0 || stream.size() > VgpuContexts::kMaxSubmitBytes) [[unlikely]] return VgpuVenusStatus::BadRequest;
  VgpuStatus status = VgpuStatus::Ok;
  uint64_t sent = 0;
  if (stream.size() <= VgpuContexts::kInlineStream) {
    sent = contexts_.submit(ctx_, stream, ring, &status);
  } else {
    // A long stream from a DMA buffer of its own, kept until the host consumed it (the fence on its timeline).
    if (!render_.can_retire(1)) [[unlikely]] return VgpuVenusStatus::Busy;   // a buffer the device keeps must have somewhere to go
    driver::DmaBuffer buffer;
    if (!buffer.allocate(allocator_, stream.size(), 4096)) [[unlikely]] return VgpuVenusStatus::OutOfMemory;
    (void)buffer.view().copy_from(stream);
    buffer.clean();
    const VgpuVirtqueue::Segment segment{buffer.bus(), static_cast<uint32_t>(stream.size()), false};
    sent = contexts_.submit_segments(ctx_, ArrayView<const VgpuVirtqueue::Segment>(&segment, 1), ring, &status);
    if (sent != 0 && contexts_.wait(sent, kWaitUs) != VgpuStatus::Ok) [[unlikely]] {
      (void)render_.retire(static_cast<driver::DmaBuffer&&>(buffer));   // the device may still read it: freed at the next reset
      return VgpuVenusStatus::Timeout;
    }
  }
  if (sent == 0) [[unlikely]] return fail_device(status);
  if (fence) *fence = sent;
  return VgpuVenusStatus::Ok;
}

VgpuVenusStatus VgpuVenusContext::submit_cpu(ConstByteView stream, uint64_t* fence) { return submit_stream(stream, 0, fence); }

VgpuVenusStatus VgpuVenusContext::execute_cpu(ConstByteView stream) {
  uint64_t fence = 0;
  const VgpuVenusStatus sent = submit_cpu(stream, &fence);
  if (sent != VgpuVenusStatus::Ok) [[unlikely]] return sent;
  const VgpuStatus waited = contexts_.wait(fence, kWaitUs);
  return waited == VgpuStatus::Ok ? VgpuVenusStatus::Ok : fail_device(waited);
}

uint32_t VgpuVenusContext::bind_queue_ring() {
  kernel::ScopedMutex guard(lock_);
  const uint64_t free = ~queue_rings_;
  if (free == 0) return 0;   // all 63 queue rings bound
  const uint32_t ring = static_cast<uint32_t>(__builtin_ctzll(free));
  queue_rings_ |= uint64_t{1} << ring;
  return ring;
}

void VgpuVenusContext::release_queue_ring(uint32_t ring) {
  if (ring == 0 || ring >= kVirtioRings) [[unlikely]] return;
  kernel::ScopedMutex guard(lock_);
  queue_rings_ &= ~(uint64_t{1} << ring);
}

bool VgpuVenusContext::queue_ring_bound(uint32_t ring) {
  if (ring == 0 || ring >= kVirtioRings) return false;
  kernel::ScopedMutex guard(lock_);
  return (queue_rings_ >> ring) & 1u;
}

int64_t VgpuVenusContext::find_memory_locked(uint32_t resource) const {
  for (uint64_t i = 0; i < memory_.count(); ++i)
    if (memory_[i].resource == resource) return static_cast<int64_t>(i);
  return -1;
}

VgpuVenusStatus VgpuVenusContext::create_memory_blob(uint64_t memory_id, ConstByteView command_stream, uint64_t size, uint32_t blob_flags,
                                                     VgpuVenusMemoryBlob* out) {
  *out = VgpuVenusMemoryBlob();
  if (!open_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  if (fatal()) [[unlikely]] return VgpuVenusStatus::Fatal;
  constexpr uint32_t kAllowed = wire::kBlobFlagUseMappable | wire::kBlobFlagUseShareable | wire::kBlobFlagUseCrossDevice;
  if (memory_id == 0 || size == 0 || (blob_flags & ~kAllowed) != 0) [[unlikely]] return VgpuVenusStatus::BadRequest;
  const uint64_t alignment = device_.blob_alignment() > 1 ? device_.blob_alignment() : 1;
  if (size > ~uint64_t{0} - (alignment - 1)) [[unlikely]] return VgpuVenusStatus::BadRequest;
  {
    kernel::ScopedMutex guard(lock_);
    if (memory_.count() >= kMaxMemoryBlobs) [[unlikely]] return VgpuVenusStatus::OutOfMemory;
  }
  if (!command_stream.empty()) {
    const VgpuVenusStatus sent = submit_stream(command_stream, -1, nullptr);   // section 17: the SUBMIT_3D right before CREATE_BLOB
    if (sent != VgpuVenusStatus::Ok) [[unlikely]] return sent;
  }
  const uint32_t id = device_.resource_ids().allocate();
  if (id == 0) [[unlikely]] return VgpuVenusStatus::OutOfMemory;
  VgpuBlobDesc desc;
  desc.id = id;
  desc.ctx = ctx_;
  desc.mem = wire::kBlobMemHost3d;
  desc.flags = blob_flags;
  desc.blob_id = memory_id;
  desc.size = round_up(size, alignment);
  const VgpuStatus created = blobs_.create(desc);
  if (created != VgpuStatus::Ok) [[unlikely]] return fail_device(created);
  const VgpuStatus attached = contexts_.attach_resource(ctx_, id);
  if (attached != VgpuStatus::Ok) [[unlikely]] {
    (void)blobs_.destroy(id);
    return fail_device(attached);
  }
  const VgpuVenusMemoryBlob blob{id, memory_id, desc.size};
  kernel::ScopedMutex guard(lock_);
  if (!memory_.push_back(blob)) [[unlikely]] {
    (void)contexts_.detach_resource(ctx_, id);
    (void)blobs_.destroy(id);
    return VgpuVenusStatus::OutOfMemory;
  }
  *out = blob;
  return VgpuVenusStatus::Ok;
}

VgpuVenusStatus VgpuVenusContext::destroy_memory_blob(uint32_t resource) {
  if (!open_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  {
    kernel::ScopedMutex guard(lock_);
    const int64_t at = find_memory_locked(resource);
    if (at < 0) [[unlikely]] return VgpuVenusStatus::BadRequest;
    (void)memory_.remove_at(static_cast<uint64_t>(at));
  }
  const VgpuStatus detached = contexts_.detach_resource(ctx_, resource);
  const VgpuStatus destroyed = blobs_.destroy(resource);
  if (detached != VgpuStatus::Ok) [[unlikely]] return fail_device(detached);
  if (destroyed != VgpuStatus::Ok) [[unlikely]] return fail_device(destroyed);
  return VgpuVenusStatus::Ok;
}

VgpuVenusStatus VgpuVenusContext::map_memory_blob(uint32_t resource, VgpuBlobMapping* out) {
  if (!open_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  {
    kernel::ScopedMutex guard(lock_);
    if (find_memory_locked(resource) < 0) [[unlikely]] return VgpuVenusStatus::BadRequest;
  }
  const VgpuStatus mapped = blobs_.map(resource, out);
  return mapped == VgpuStatus::Ok ? VgpuVenusStatus::Ok : fail_device(mapped);
}

uint32_t VgpuVenusContext::memory_blob_count() {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(memory_.count());
}

// ================================================================ ring

uint32_t VgpuVenusRing::head() const {
  if (!shmem_.memory.valid()) return 0;
  return shared::load32_acquire(shmem_.memory.view(), kRingHeadOffset);
}

uint32_t VgpuVenusRing::status() const {
  if (!shmem_.memory.valid()) return 0;
  return shared::load32_acquire(shmem_.memory.view(), kRingStatusOffset);
}

bool VgpuVenusRing::done(uint32_t seqno) const { return created_ && at_or_after(head(), seqno); }

VgpuVenusStatus VgpuVenusRing::create(const Params& p) {
  if (created_) [[unlikely]] return VgpuVenusStatus::BadRequest;
  if (!context_.is_open()) [[unlikely]] return VgpuVenusStatus::NotOpen;
  if (context_.fatal()) [[unlikely]] return VgpuVenusStatus::Fatal;
  if (p.buffer_size < 64 || (p.buffer_size & (p.buffer_size - 1)) != 0 || p.buffer_size > kVgpuVenusMaxRingBuffer || p.direct_order > 16 ||
      p.idle_timeout_ns == 0) [[unlikely]]
    return VgpuVenusStatus::BadRequest;
  if (p.has_priority && context_.capset().vk_mesa_venus_protocol_spec_version() < 2) [[unlikely]] return VgpuVenusStatus::Unsupported;
  const uint64_t bytes = uint64_t{kRingBufferOffset} + p.buffer_size + kExtraBytes;
  VgpuVenusStatus made = context_.create_shmem(bytes, &shmem_);
  if (made != VgpuVenusStatus::Ok) [[unlikely]] return made;
  // The monitor's ALIVE bit is cleared by the guest: only a cacheable mapping allows that read-modify-write.
  if (p.monitor_period_us != 0 && shmem_.memory.caching() != VgpuCaching::Cached) [[unlikely]] {
    context_.destroy_shmem(shmem_);
    return VgpuVenusStatus::Unsupported;
  }
  if (!context_.register_ring(this)) [[unlikely]] {
    context_.destroy_shmem(shmem_);
    return VgpuVenusStatus::Busy;
  }
  const ByteView mem = shmem_.memory.view();
  // Check 5: head and status read 0 at creation (the host owns them afterwards); tail and the extra area start at 0 too.
  shared::store32(mem, kRingHeadOffset, 0);
  shared::store32(mem, kRingTailOffset, 0);
  shared::store32(mem, kRingStatusOffset, 0);
  shared::store32(mem, uint64_t{kRingBufferOffset} + p.buffer_size, 0);
  shared::full_barrier();
  id_ = context_.next_ring_id();
  VgpuVenusRingInfo info;
  info.resource = shmem_.resource;
  info.offset = 0;
  info.size = bytes;
  info.idle_timeout_ns = p.idle_timeout_ns;
  info.head = kRingHeadOffset;
  info.tail = kRingTailOffset;
  info.status = kRingStatusOffset;
  info.buffer = kRingBufferOffset;
  info.buffer_size = p.buffer_size;
  info.extra = uint64_t{kRingBufferOffset} + p.buffer_size;
  info.extra_size = kExtraBytes;
  info.monitor_period_us = p.monitor_period_us;
  info.has_priority = p.has_priority;
  info.priority = p.priority;
  uint8_t command[160];
  VgpuVenusEncoder enc{ByteView(command)};
  enc.create_ring(id_, info);
  made = enc.ok() ? context_.execute_cpu(enc.bytes()) : VgpuVenusStatus::BadRequest;   // step 1, on ring 0
  if (made != VgpuVenusStatus::Ok) [[unlikely]] {
    context_.unregister_ring(this);
    context_.destroy_shmem(shmem_);
    return made;
  }
  buffer_size_ = p.buffer_size;
  direct_limit_ = p.buffer_size >> p.direct_order;
  idle_timeout_us_ = (p.idle_timeout_ns + 999) / 1000;
  monitor_ = p.monitor_period_us != 0;
  __atomic_store_n(&tail_, 0u, __ATOMIC_RELAXED);
  roundtrip_ = 0;
  notified_ = false;
  notifications_ = 0;
  created_ = true;
  return VgpuVenusStatus::Ok;
}

VgpuVenusStatus VgpuVenusRing::destroy() {
  if (!created_) return VgpuVenusStatus::Ok;
  kernel::ScopedMutex reply(reply_lock_);
  kernel::ScopedMutex guard(lock_);
  VgpuVenusStatus result = VgpuVenusStatus::Ok;
  if (context_.is_open() && !context_.fatal()) {
    uint8_t command[16];
    VgpuVenusEncoder enc{ByteView(command)};
    enc.destroy_ring(id_);
    result = context_.execute_cpu(enc.bytes());   // step 9: answered before the memory is reused
  }
  for (Pending& p : pending_) context_.destroy_shmem(p.shmem);
  pending_.clear();
  context_.destroy_shmem(reply_);
  context_.destroy_shmem(shmem_);
  context_.unregister_ring(this);
  created_ = false;
  return result;
}

void VgpuVenusRing::reap_locked() {
  const uint32_t h = head();
  for (uint64_t i = pending_.count(); i-- > 0;) {
    if (at_or_after(h, pending_[i].seqno)) {
      context_.destroy_shmem(pending_[i].shmem);
      (void)pending_.remove_at(i);
    }
  }
}

uint32_t VgpuVenusRing::pending_blobs() {
  kernel::ScopedMutex guard(lock_);
  reap_locked();
  return static_cast<uint32_t>(pending_.count());
}

VgpuVenusStatus VgpuVenusRing::notify_if_idle_locked(uint32_t status) {
  if ((status & kRingStatusIdle) == 0) return VgpuVenusStatus::Ok;
  const uint64_t now = context_.device().time().now_us();
  if (notified_ && now - last_notify_us_ < idle_timeout_us_) return VgpuVenusStatus::Ok;   // at most once per idle timeout
  uint8_t command[32];
  VgpuVenusEncoder enc{ByteView(command)};
  enc.notify_ring(id_, tail_);
  const VgpuVenusStatus sent = context_.submit_cpu(enc.bytes());
  if (sent != VgpuVenusStatus::Ok) [[unlikely]] return sent;
  notified_ = true;
  last_notify_us_ = now;
  ++notifications_;
  return VgpuVenusStatus::Ok;
}

VgpuVenusStatus VgpuVenusRing::sleep_step(uint64_t* sleep_us, uint64_t* slept_us, uint64_t* since_warning_us) {
  driver::ITimeSource& time = context_.device().time();
  context_.device().poll();
  time.delay_us(*sleep_us);
  *slept_us += *sleep_us;
  *since_warning_us += *sleep_us;
  *sleep_us = *sleep_us * 2 > kMaxSleepUs ? kMaxSleepUs : *sleep_us * 2;
  const uint32_t s = status();
  if (s & kRingStatusFatal) [[unlikely]] {
    context_.mark_fatal();
    return VgpuVenusStatus::Fatal;
  }
  if (monitor_ && *since_warning_us >= kWarningUs) {
    *since_warning_us = 0;
    // A warning point: ALIVE must have been set again since the guest last cleared it.
    if ((s & kRingStatusAlive) == 0) [[unlikely]] return VgpuVenusStatus::Lost;
    (void)shared::fetch_and32(shmem_.memory.view(), kRingStatusOffset, ~kRingStatusAlive);
  }
  return VgpuVenusStatus::Ok;
}

VgpuVenusStatus VgpuVenusRing::wait_room_locked(uint32_t bytes) {
  uint64_t sleep = kFirstSleepUs, slept = 0, since_warning = 0;
  if (monitor_) (void)shared::fetch_and32(shmem_.memory.view(), kRingStatusOffset, ~kRingStatusAlive);
  for (;;) {
    // Step 2: tail + size - head <= buffer_size (32-bit positions: the difference is what the host has not consumed).
    const uint32_t used = tail_ - head();
    if (used <= buffer_size_ && bytes <= buffer_size_ - used) return VgpuVenusStatus::Ok;
    if (used > buffer_size_) [[unlikely]] {
      context_.mark_fatal();   // a head beyond the tail: the host's state is broken
      return VgpuVenusStatus::Fatal;
    }
    const VgpuVenusStatus idle = notify_if_idle_locked(status());
    if (idle != VgpuVenusStatus::Ok) [[unlikely]] return idle;
    if (slept >= VgpuVenusContext::kWaitUs) [[unlikely]] return VgpuVenusStatus::Timeout;
    const VgpuVenusStatus step = sleep_step(&sleep, &slept, &since_warning);
    if (step != VgpuVenusStatus::Ok) [[unlikely]] return step;
  }
}

VgpuVenusStatus VgpuVenusRing::write_locked(ConstByteView a, ConstByteView b, uint32_t* seqno) {
  const uint64_t total = a.size() + b.size();
  if (total == 0 || total > buffer_size_) [[unlikely]] return VgpuVenusStatus::BadRequest;
  const VgpuVenusStatus room = wait_room_locked(static_cast<uint32_t>(total));
  if (room != VgpuVenusStatus::Ok) [[unlikely]] return room;
  // Copy at tail, wrapping at the end of the buffer.
  uint32_t at = tail_;
  const ConstByteView parts[2] = {a, b};
  for (ConstByteView part : parts) {
    while (!part.empty()) {
      const uint32_t index = at & (buffer_size_ - 1);
      const uint64_t run = part.size() < buffer_size_ - index ? part.size() : buffer_size_ - index;
      if (!shmem_.memory.write(uint64_t{kRingBufferOffset} + index, part.first(run))) [[unlikely]] return VgpuVenusStatus::BadRequest;
      part = part.subview(run);
      at += static_cast<uint32_t>(run);
    }
  }
  __atomic_store_n(&tail_, at, __ATOMIC_RELAXED);
  // Step 2: the new tail, sequentially consistent with the status read of step 3.
  shared::store32_seq_cst(shmem_.memory.view(), kRingTailOffset, tail_);
  shared::full_barrier();
  *seqno = tail_;
  const uint32_t s = status();
  if (s & kRingStatusFatal) [[unlikely]] {
    context_.mark_fatal();
    return VgpuVenusStatus::Fatal;
  }
  return notify_if_idle_locked(s);
}

VgpuVenusStatus VgpuVenusRing::submit_locked(ConstByteView a, ConstByteView b, uint32_t* seqno) {
  if (context_.fatal()) [[unlikely]] return VgpuVenusStatus::Fatal;
  const uint64_t total = a.size() + b.size();
  if (total == 0 || (a.size() & 3u) != 0 || (b.size() & 3u) != 0) [[unlikely]] return VgpuVenusStatus::BadRequest;
  reap_locked();
  if (total <= direct_limit_) return write_locked(a, b, seqno);
  // Step 5: a blob of its own, and only vkExecuteCommandStreamsMESA in the ring.
  if (pending_.count() >= kMaxPending) {
    const VgpuVenusStatus waited = wait_room_locked(buffer_size_);   // everything consumed: every pending blob can go
    if (waited != VgpuVenusStatus::Ok) [[unlikely]] return waited;
    reap_locked();
  }
  Pending* p = pending_.emplace_back();
  if (!p) [[unlikely]] return VgpuVenusStatus::OutOfMemory;
  VgpuVenusStatus made = context_.create_shmem(total, &p->shmem);
  if (made == VgpuVenusStatus::Ok && (!p->shmem.memory.write(0, a) || !p->shmem.memory.write(a.size(), b))) [[unlikely]]
    made = VgpuVenusStatus::BadRequest;
  if (made != VgpuVenusStatus::Ok) [[unlikely]] {
    context_.destroy_shmem(p->shmem);
    (void)pending_.remove_at(pending_.count() - 1);
    return made;
  }
  shared::full_barrier();   // the stream is in memory before the ring names it
  const VgpuVenusStream stream{p->shmem.resource, 0, total};
  uint8_t command[96];
  VgpuVenusEncoder enc{ByteView(command)};
  enc.execute_command_streams(ArrayView<const VgpuVenusStream>(&stream, 1), ArrayView<const uint64_t>(),
                              ArrayView<const VgpuVenusStreamDependency>());
  made = enc.ok() ? write_locked(enc.bytes(), ConstByteView(), seqno) : VgpuVenusStatus::BadRequest;
  // (the record is found again by position: the list may not have moved, nothing was added since)
  Pending& last = pending_[pending_.count() - 1];
  if (made != VgpuVenusStatus::Ok && made != VgpuVenusStatus::Fatal) [[unlikely]] {
    if (made != VgpuVenusStatus::Timeout) {   // never written into the ring: the host does not know it
      context_.destroy_shmem(last.shmem);
      (void)pending_.remove_at(pending_.count() - 1);
    } else {
      last.seqno = tail_;   // (not in the ring either; freed once head reaches the current tail)
    }
    return made;
  }
  last.seqno = *seqno;
  return made;
}

VgpuVenusStatus VgpuVenusRing::submit(ConstByteView commands, uint32_t* seqno) {
  *seqno = 0;
  if (!created_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  if (commands.size() < 8 || submit_3d_only(first_type(commands))) [[unlikely]] return VgpuVenusStatus::BadRequest;
  kernel::ScopedMutex guard(lock_);
  return submit_locked(commands, ConstByteView(), seqno);
}

VgpuVenusStatus VgpuVenusRing::wait(uint32_t seqno, uint64_t timeout_us) {
  if (!created_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  uint64_t sleep = kFirstSleepUs, slept = 0, since_warning = 0;
  if (monitor_) (void)shared::fetch_and32(shmem_.memory.view(), kRingStatusOffset, ~kRingStatusAlive);
  for (;;) {
    if (done(seqno)) {
      kernel::ScopedMutex guard(lock_);
      reap_locked();
      return VgpuVenusStatus::Ok;
    }
    if (context_.fatal()) [[unlikely]] return VgpuVenusStatus::Fatal;
    {
      kernel::ScopedMutex guard(lock_);
      const VgpuVenusStatus idle = notify_if_idle_locked(status());
      if (idle != VgpuVenusStatus::Ok) [[unlikely]] return idle;
    }
    if (slept >= timeout_us) [[unlikely]] return VgpuVenusStatus::Timeout;
    const VgpuVenusStatus step = sleep_step(&sleep, &slept, &since_warning);
    if (step != VgpuVenusStatus::Ok) [[unlikely]] return step;
  }
}

VgpuVenusStatus VgpuVenusRing::ensure_reply_locked(uint64_t bytes) {
  if (reply_.resource != 0 && reply_.size >= bytes) return VgpuVenusStatus::Ok;
  // The old blob may go only once the host is past the last command that names it (a call whose wait timed out may still be running).
  if (reply_.resource != 0 && !at_or_after(head(), reply_seqno_)) [[unlikely]] return VgpuVenusStatus::Busy;
  context_.destroy_shmem(reply_);
  return context_.create_shmem(bytes, &reply_);
}

VgpuVenusStatus VgpuVenusRing::call(ConstByteView command, ByteView reply) {
  if (!created_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  ByteReader head(command);
  const uint32_t type = head.le32();
  const uint32_t flags = head.le32();
  if (!head.ok() || submit_3d_only(type) || (flags & kCommandFlagGenerateReply) == 0 || reply.empty() || (reply.size() & 3u) != 0 ||
      reply.size() > kVgpuVenusMaxRingBuffer) [[unlikely]]
    return VgpuVenusStatus::BadRequest;
  kernel::ScopedMutex serial(reply_lock_);
  uint32_t seqno = 0;
  {
    kernel::ScopedMutex guard(lock_);
    const VgpuVenusStatus ready = ensure_reply_locked(reply.size());
    if (ready != VgpuVenusStatus::Ok) [[unlikely]] return ready;
    uint8_t prefix[48];
    VgpuVenusEncoder enc{ByteView(prefix)};
    enc.set_reply_command_stream(VgpuVenusStream{reply_.resource, 0, reply.size()});
    if (!enc.ok()) [[unlikely]] return VgpuVenusStatus::BadRequest;
    const VgpuVenusStatus sent = submit_locked(enc.bytes(), command, &seqno);
    if (sent != VgpuVenusStatus::Ok) [[unlikely]] return sent;
    reply_seqno_ = seqno;
  }
  const VgpuVenusStatus waited = wait(seqno);
  if (waited != VgpuVenusStatus::Ok) [[unlikely]] return waited;
  shared::full_barrier();
  return reply_.memory.read(0, reply) ? VgpuVenusStatus::Ok : VgpuVenusStatus::BadRequest;
}

VgpuVenusStatus VgpuVenusRing::order_after_virtqueue(uint32_t* seqno) {
  if (!created_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  kernel::ScopedMutex guard(lock_);
  const uint64_t number = ++roundtrip_;
  uint8_t command[32];
  VgpuVenusEncoder enc{ByteView(command)};
  enc.submit_virtqueue_seqno(id_, number);
  VgpuVenusStatus sent = context_.submit_cpu(enc.bytes());
  if (sent != VgpuVenusStatus::Ok) [[unlikely]] return sent;
  uint8_t wait[24];
  VgpuVenusEncoder in_ring{ByteView(wait)};
  in_ring.wait_virtqueue_seqno(number);
  uint32_t position = 0;
  sent = submit_locked(in_ring.bytes(), ConstByteView(), &position);
  if (seqno) *seqno = position;
  return sent;
}

VgpuVenusStatus VgpuVenusRing::wait_stream(uint32_t seqno, ByteView out, uint64_t* bytes) const {
  *bytes = 0;
  if (!created_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  if (done(seqno)) return VgpuVenusStatus::Ok;   // head has passed it: nothing to wait for
  VgpuVenusEncoder enc{out};
  enc.wait_ring_seqno(id_, seqno);
  if (!enc.ok()) [[unlikely]] return VgpuVenusStatus::BadRequest;
  *bytes = enc.size();
  return VgpuVenusStatus::Ok;
}

VgpuVenusStatus VgpuVenusRing::submit_to_queue(ConstByteView queue_submit, uint32_t virtio_ring, uint64_t* fence) {
  *fence = 0;
  if (!created_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  const uint32_t type = first_type(queue_submit);
  if (queue_submit.size() < 8 || (type != kVkQueueSubmit && type != kVkQueueSubmit2) || !context_.queue_ring_bound(virtio_ring)) [[unlikely]]
    return VgpuVenusStatus::BadRequest;
  uint32_t seqno = 0;
  {
    kernel::ScopedMutex guard(lock_);
    const VgpuVenusStatus written = submit_locked(queue_submit, ConstByteView(), &seqno);
    if (written != VgpuVenusStatus::Ok) [[unlikely]] return written;
  }
  // The fence must cover the ring command, so the wait is sent even when head has passed it already.
  uint8_t wait[24];
  VgpuVenusEncoder enc{ByteView(wait)};
  enc.wait_ring_seqno(id_, seqno);
  return context_.submit_stream(enc.bytes(), static_cast<int32_t>(virtio_ring), fence);
}

VgpuVenusStatus VgpuVenusRing::write_extra(uint32_t offset, uint32_t value) {
  if (!created_) [[unlikely]] return VgpuVenusStatus::NotOpen;
  if (offset > kExtraBytes - 4 || (offset & 3u) != 0) [[unlikely]] return VgpuVenusStatus::BadRequest;
  uint8_t command[32];
  VgpuVenusEncoder enc{ByteView(command)};
  enc.write_ring_extra(id_, offset, value);
  return context_.execute_cpu(enc.bytes());
}

Optional<uint32_t> VgpuVenusRing::read_extra(uint32_t offset) const {
  if (!created_ || offset > kExtraBytes - 4 || (offset & 3u) != 0) return Optional<uint32_t>();
  return Optional<uint32_t>(shared::load32_acquire(shmem_.memory.view(), uint64_t{kRingBufferOffset} + buffer_size_ + offset));
}

}  // namespace hardware::virtio_gpu
