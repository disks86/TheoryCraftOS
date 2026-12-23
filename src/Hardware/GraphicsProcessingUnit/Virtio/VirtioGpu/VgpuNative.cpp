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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuNative.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuShared.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::virtio_gpu {

using namespace wire::native;

const char* vgpu_native_status_name(VgpuNativeStatus status) {
  switch (status) {
    case VgpuNativeStatus::Ok: return "ok";
    case VgpuNativeStatus::OtherDriver: return "capset names another driver";
    case VgpuNativeStatus::Unsupported: return "native contexts not supported by the device";
    case VgpuNativeStatus::BadRequest: return "bad request";
    case VgpuNativeStatus::NotOpen: return "not open";
    case VgpuNativeStatus::OutOfMemory: return "out of memory";
    case VgpuNativeStatus::DeviceError: return "device command failed";
    case VgpuNativeStatus::BadHost: return "control page not as the protocol says";
    case VgpuNativeStatus::Timeout: return "fence timed out";
    case VgpuNativeStatus::RequestFailed: return "the host refused the request";
    case VgpuNativeStatus::Lost: return "context lost";
    case VgpuNativeStatus::Busy: return "staging buffer still in use";
  }
  return "?";
}

VgpuNativeStatus VgpuNativeContext::fail_device(VgpuStatus status) {
  device_status_ = status;
  switch (status) {
    case VgpuStatus::Ok: return VgpuNativeStatus::Ok;
    case VgpuStatus::Timeout: return VgpuNativeStatus::Timeout;
    case VgpuStatus::OutOfMemory: return VgpuNativeStatus::OutOfMemory;
    case VgpuStatus::BadRequest: return VgpuNativeStatus::BadRequest;
    default: return VgpuNativeStatus::DeviceError;
  }
}

// ---------------------------------------------------------------- open / close

VgpuNativeStatus VgpuNativeContext::open(VgpuNativeDriver which, StringView debug_name) {
  if (open_) [[unlikely]] return VgpuNativeStatus::BadRequest;
  if (!device_.has(feature::kVirgl) || !device_.has(feature::kContextInit) || !device_.has(feature::kResourceBlob) || !blobs_.has_window())
    [[unlikely]]
    return VgpuNativeStatus::Unsupported;
  if (!vgpu_native_driver_info(static_cast<uint32_t>(which), &info_)) [[unlikely]] return VgpuNativeStatus::Unsupported;
  // Step 1.
  switch (vgpu_read_drm_capset(capsets_, capset_)) {
    case VgpuCapsets::Result::Ok: break;
    case VgpuCapsets::Result::NoCapsets:
    case VgpuCapsets::Result::Unknown: return VgpuNativeStatus::Unsupported;
    case VgpuCapsets::Result::Timeout: return VgpuNativeStatus::Timeout;
    case VgpuCapsets::Result::OutOfMemory: return VgpuNativeStatus::OutOfMemory;
    case VgpuCapsets::Result::DeviceError: return VgpuNativeStatus::BadHost;
    default: return VgpuNativeStatus::DeviceError;
  }
  if (capset_.received() < VgpuDrmCapset::kHeadBytes) [[unlikely]] return VgpuNativeStatus::BadHost;
  if (capset_.context_type() != info_.context_type) return VgpuNativeStatus::OtherDriver;   // an ordinary answer: another driver's device
  device_status_ = VgpuStatus::Ok;
  // Step 2.
  VgpuContextParams params;
  params.capset_id = wire::kCapsetDrm;
  params.num_rings = kRings;
  params.debug_name = debug_name;
  const VgpuStatus created = contexts_.create(params, &ctx_);
  if (created != VgpuStatus::Ok) [[unlikely]] {
    ctx_ = 0;
    return fail_device(created);
  }
  // Step 3: the control page.
  for (driver::DmaBuffer& b : staging_) {
    if (!b.allocate(allocator_, kBufferBytes, 4096)) [[unlikely]] {
      teardown();
      return VgpuNativeStatus::OutOfMemory;
    }
  }
  const uint64_t alignment = device_.blob_alignment() > 1 ? device_.blob_alignment() : 1;
  const uint64_t size = (uint64_t{kSharedBytes} + alignment - 1) / alignment * alignment;
  shared_id_ = device_.resource_ids().allocate();
  if (shared_id_ == 0) [[unlikely]] {
    teardown();
    return VgpuNativeStatus::OutOfMemory;
  }
  VgpuBlobDesc desc;
  desc.id = shared_id_;
  desc.ctx = ctx_;
  desc.mem = wire::kBlobMemHost3d;
  desc.flags = wire::kBlobFlagUseMappable;   // host check 7: exactly MAPPABLE
  desc.blob_id = 0;
  desc.size = size;
  const VgpuStatus blob = blobs_.create(desc);
  if (blob != VgpuStatus::Ok) [[unlikely]] {
    shared_id_ = 0;
    teardown();
    return fail_device(blob);
  }
  const VgpuStatus attached = contexts_.attach_resource(ctx_, shared_id_);
  VgpuBlobMapping mapping;
  const VgpuStatus mapped = attached == VgpuStatus::Ok ? blobs_.map(shared_id_, &mapping) : attached;
  if (mapped != VgpuStatus::Ok) [[unlikely]] {
    teardown();
    return fail_device(mapped);
  }
  if (!shared_.map(mapper_, mapping, kSharedBytes)) [[unlikely]] {
    teardown();
    return VgpuNativeStatus::Unsupported;   // the memory cannot be mapped with the caching the host asked for
  }
  rsp_mem_offset_ = shared::load32_acquire(shared_.view(), VdrmShmem::kRspMemOffset);
  // The response area must exist and hold at least one 8-byte response; the shared structure lies below it.
  if (rsp_mem_offset_ < VdrmShmem::kBytes || rsp_mem_offset_ > kSharedBytes - 16 || (rsp_mem_offset_ & 3u) != 0) [[unlikely]] {
    teardown();
    return VgpuNativeStatus::BadHost;
  }
  if (info_.async_error_offset >= 0 && static_cast<uint32_t>(info_.async_error_offset) + 4 <= rsp_mem_offset_)
    async_error_at_open_ = shared::load32_acquire(shared_.view(), static_cast<uint32_t>(info_.async_error_offset));
  seqno_ = shared::load32_acquire(shared_.view(), VdrmShmem::kSeqno);
  blob_ids_ = 0;
  rsp_next_ = 0;
  reserved_ = Reserved();
  used_ = 0;
  current_ = 0;
  open_ = true;
  return VgpuNativeStatus::Ok;
}

void VgpuNativeContext::teardown() {
  // Nothing of the device may still read the staging and one-off buffers once they are freed: wait for their fences, retire the rest.
  for (uint32_t i = 0; i < kStagingBuffers; ++i) {
    if (staging_fence_[i] != 0 && contexts_.wait(staging_fence_[i], kWaitUs) != VgpuStatus::Ok) [[unlikely]]
      (void)render_.retire(static_cast<driver::DmaBuffer&&>(staging_[i]));
    staging_fence_[i] = 0;
    staging_[i].release();
  }
  for (Inflight& f : inflight_) {
    if (f.fence != 0 && contexts_.wait(f.fence, kWaitUs) != VgpuStatus::Ok) [[unlikely]]
      (void)render_.retire(static_cast<driver::DmaBuffer&&>(f.memory));
    f.fence = 0;
    f.memory.release();
  }
  shared_.drop();
  if (shared_id_ != 0) {
    (void)blobs_.destroy(shared_id_);   // UNMAP_BLOB (if mapped), then UNREF
    shared_id_ = 0;
  }
  if (ctx_ != 0) {
    (void)contexts_.destroy(ctx_);
    ctx_ = 0;
  }
  rsp_mem_offset_ = 0;
  used_ = 0;
}

void VgpuNativeContext::close() {
  if (!open_) return;
  {
    kernel::ScopedMutex guard(lock_);
    (void)flush_locked(nullptr);
  }
  while (bos_.count() != 0) {
    const uint32_t id = bos_[bos_.count() - 1].resource;
    (void)contexts_.detach_resource(ctx_, id);
    (void)blobs_.destroy(id);
    (void)bos_.remove_at(bos_.count() - 1);
  }
  open_ = false;
  teardown();
}

// ---------------------------------------------------------------- the shared page

Optional<uint32_t> VgpuNativeContext::shared_u32(uint32_t offset) const {
  if (!shared_.valid() || (offset & 3u) != 0 || offset < VdrmShmem::kBytes || offset > rsp_mem_offset_ - 4) return Optional<uint32_t>();
  return Optional<uint32_t>(shared::load32_acquire(shared_.view(), offset));
}

Optional<uint64_t> VgpuNativeContext::shared_u64(uint32_t offset) const {
  if (!shared_.valid() || (offset & 3u) != 0 || offset < VdrmShmem::kBytes || rsp_mem_offset_ < 8 || offset > rsp_mem_offset_ - 8)
    return Optional<uint64_t>();
  // As two words (the host updates statistics word by word): low, then high.
  const uint64_t low = shared::load32_acquire(shared_.view(), offset);
  const uint64_t high = shared::load32_acquire(shared_.view(), offset + 4);
  return Optional<uint64_t>(low | (high << 32));
}

uint32_t VgpuNativeContext::host_seqno() const {
  if (!shared_.valid()) return 0;
  return shared::load32_acquire(shared_.view(), VdrmShmem::kSeqno);
}

bool VgpuNativeContext::lost() const {
  if (info_.async_error_offset < 0) return false;
  const Optional<uint32_t> now = shared_u32(static_cast<uint32_t>(info_.async_error_offset));
  return now.has_value() && now.value() != async_error_at_open_;
}

uint32_t VgpuNativeContext::next_blob_id() {
  kernel::ScopedMutex guard(lock_);
  if (++blob_ids_ == 0) blob_ids_ = 1;   // (after four billion BOs: 0 stays the control page's)
  return blob_ids_;
}

// ---------------------------------------------------------------- requests

namespace {
// The len the request's header says (a request built by hand may disagree with its size).
uint32_t rd_len(const VgpuNativeRequest& r) {
  ByteReader in(r.bytes());
  (void)in.skip(VdrmCcmdReq::kLen);
  return in.le32();
}
}  // namespace

VgpuNativeStatus VgpuNativeContext::check_request(const VgpuNativeRequest& r) const {
  if (!open_) [[unlikely]] return VgpuNativeStatus::NotOpen;
  const uint32_t len = r.length();
  // Host checks 2 and 3 (and the companion: i915 EXECBUFFER2_V2 / _V3 have no documented layout).
  if (!r.built() || len < VgpuNativeRequest::kHeaderBytes || (len & (info_.request_alignment - 1)) != 0 || r.command() == 0 ||
      r.command() >= info_.command_count || rd_len(r) != len) [[unlikely]]
    return VgpuNativeStatus::BadRequest;
  if (info_.context_type == kDrmContextI915 && (r.command() == kI915CcmdGemExecbuffer2V2 || r.command() == kI915CcmdGemExecbuffer2V3)) [[unlikely]]
    return VgpuNativeStatus::BadRequest;
  if (r.response_bytes() >= kSharedBytes - rsp_mem_offset_) [[unlikely]] return VgpuNativeStatus::BadRequest;
  return VgpuNativeStatus::Ok;
}

bool VgpuNativeContext::place_response_locked(uint32_t bytes, uint32_t* rsp_off) {
  const uint32_t area = kSharedBytes - rsp_mem_offset_;
  bytes = vgpu_native_response_size(bytes);
  if (bytes == 0 || bytes >= area) [[unlikely]] return false;
  // Step 5: round robin, wrapping to 0 when the end would be reached or passed. The slot a synchronous request still reads is skipped.
  auto overlaps = [&](uint32_t at) { return reserved_.bytes != 0 && at < reserved_.offset + reserved_.bytes && reserved_.offset < at + bytes; };
  uint32_t at = rsp_next_;
  if (at + bytes >= area) at = 0;
  if (overlaps(at)) {
    at = reserved_.offset + reserved_.bytes;
    if (at + bytes >= area) at = 0;
    if (overlaps(at)) [[unlikely]] return false;
  }
  // The alignment of rsp_off is the driver's (host check 2); sizes are multiples of 8, so every offset is.
  shared::store32(shared_.view(), rsp_mem_offset_ + at, bytes);   // len pre-written: the host copies at most this much
  rsp_next_ = at + bytes;
  *rsp_off = at;
  return true;
}

VgpuNativeStatus VgpuNativeContext::take_staging_locked(uint32_t index) {
  const uint64_t fence = staging_fence_[index];
  if (fence == 0) return VgpuNativeStatus::Ok;
  if (!contexts_.done(fence) && contexts_.wait(fence, kWaitUs) != VgpuStatus::Ok) [[unlikely]] return VgpuNativeStatus::Busy;
  staging_fence_[index] = 0;
  return VgpuNativeStatus::Ok;
}

VgpuNativeStatus VgpuNativeContext::reap_inflight_locked(bool room) {
  Inflight* oldest = nullptr;
  bool free_place = false;
  for (Inflight& f : inflight_) {
    if (f.fence != 0 && contexts_.done(f.fence)) {
      f.fence = 0;
      f.memory.release();
    }
    if (f.fence == 0) free_place = true;
    else if (!oldest || f.fence < oldest->fence) oldest = &f;
  }
  if (!room || free_place) return VgpuNativeStatus::Ok;
  if (contexts_.wait(oldest->fence, kWaitUs) != VgpuStatus::Ok) [[unlikely]] return VgpuNativeStatus::Busy;
  oldest->fence = 0;
  oldest->memory.release();
  return VgpuNativeStatus::Ok;
}

VgpuNativeStatus VgpuNativeContext::send_locked(ConstByteView stream, int32_t ring, uint64_t* fence) {
  VgpuStatus status = VgpuStatus::Ok;
  uint64_t sent = 0;
  if (stream.size() <= VgpuContexts::kInlineStream) {
    sent = contexts_.submit(ctx_, stream, ring, &status);   // copied into the request slot
  } else {
    const VgpuNativeStatus room = reap_inflight_locked(true);
    if (room != VgpuNativeStatus::Ok) [[unlikely]] return room;
    Inflight* place = nullptr;
    for (Inflight& f : inflight_) {
      if (f.fence == 0) {
        place = &f;
        break;
      }
    }
    if (!place || !place->memory.allocate(allocator_, stream.size(), 4096)) [[unlikely]] return VgpuNativeStatus::OutOfMemory;
    (void)place->memory.view().copy_from(stream);
    const ConstByteView data = ConstByteView(place->memory.view()).first(stream.size());
    driver::dma_clean(data);
    const VgpuVirtqueue::Segment segment{place->memory.bus(), static_cast<uint32_t>(stream.size()), false};
    sent = contexts_.submit_segments(ctx_, ArrayView<const VgpuVirtqueue::Segment>(&segment, 1), ring, &status);
    if (sent == 0) [[unlikely]] place->memory.release();   // never queued: the device does not hold it
    else place->fence = sent;
  }
  if (sent == 0) [[unlikely]] return fail_device(status);
  if (fence) *fence = sent;
  return VgpuNativeStatus::Ok;
}

VgpuNativeStatus VgpuNativeContext::flush_locked(uint64_t* fence) {
  if (fence) *fence = 0;
  if (used_ == 0) return VgpuNativeStatus::Ok;
  driver::DmaBuffer& b = staging_[current_];
  const ConstByteView stream = ConstByteView(b.view()).first(used_);
  VgpuStatus status = VgpuStatus::Ok;
  uint64_t sent = 0;
  const bool inline_copy = used_ <= VgpuContexts::kInlineStream;
  if (inline_copy) {
    sent = contexts_.submit(ctx_, stream, 0, &status);
  } else {
    driver::dma_clean(stream);
    const VgpuVirtqueue::Segment segment{b.bus(), used_, false};
    sent = contexts_.submit_segments(ctx_, ArrayView<const VgpuVirtqueue::Segment>(&segment, 1), 0, &status);
  }
  if (sent == 0) [[unlikely]] return fail_device(status);   // the requests stay buffered: a later flush sends them
  used_ = 0;
  if (fence) *fence = sent;
  if (!inline_copy) {
    staging_fence_[current_] = sent;
    current_ = (current_ + 1) % kStagingBuffers;
  }
  return VgpuNativeStatus::Ok;
}

VgpuNativeStatus VgpuNativeContext::queue_locked(VgpuNativeRequest& request, uint64_t* alone) {
  *alone = 0;
  const uint32_t len = request.length();
  uint32_t rsp_off = 0;
  if (request.response_bytes() != 0 && !place_response_locked(request.response_bytes(), &rsp_off)) [[unlikely]]
    return VgpuNativeStatus::BadRequest;
  if (len > kBufferBytes) {
    // Too large for the buffer: everything before it first, then it alone.
    const VgpuNativeStatus flushed = flush_locked(nullptr);
    if (flushed != VgpuNativeStatus::Ok) [[unlikely]] return flushed;
    request.stamp(++seqno_, rsp_off);
    return send_locked(request.bytes(), 0, alone);
  }
  if (len > kBufferBytes - used_) {
    const VgpuNativeStatus flushed = flush_locked(nullptr);
    if (flushed != VgpuNativeStatus::Ok) [[unlikely]] return flushed;
  }
  if (used_ == 0) {
    const VgpuNativeStatus taken = take_staging_locked(current_);
    if (taken != VgpuNativeStatus::Ok) [[unlikely]] return taken;
  }
  request.stamp(++seqno_, rsp_off);
  (void)staging_[current_].view().subview(used_, len).copy_from(request.bytes());
  used_ += len;
  return VgpuNativeStatus::Ok;
}

VgpuNativeStatus VgpuNativeContext::enqueue(VgpuNativeRequest& request) {
  const VgpuNativeStatus checked = check_request(request);
  if (checked != VgpuNativeStatus::Ok) [[unlikely]] return checked;
  if (request.is_submit()) [[unlikely]] return VgpuNativeStatus::BadRequest;   // step 8: submissions go alone, through submit()
  kernel::ScopedMutex guard(lock_);
  uint64_t alone = 0;
  return queue_locked(request, &alone);
}

VgpuNativeStatus VgpuNativeContext::flush(uint64_t* fence) {
  if (!open_) [[unlikely]] return VgpuNativeStatus::NotOpen;
  kernel::ScopedMutex guard(lock_);
  return flush_locked(fence);
}

VgpuNativeStatus VgpuNativeContext::wait_seqno(uint32_t seqno) {
  driver::ITimeSource& time = device_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    if (static_cast<int32_t>(host_seqno() - seqno) >= 0) return VgpuNativeStatus::Ok;
    if (time.now_us() - start >= kWaitUs) [[unlikely]] return VgpuNativeStatus::RequestFailed;
    device_.poll();
    time.delay_us(kPollUs);
  }
}

VgpuNativeStatus VgpuNativeContext::execute(VgpuNativeRequest& request, ByteView response, uint32_t* copied) {
  if (copied) *copied = 0;
  const VgpuNativeStatus checked = check_request(request);
  if (checked != VgpuNativeStatus::Ok) [[unlikely]] return checked;
  if (request.is_submit()) [[unlikely]] return VgpuNativeStatus::BadRequest;
  kernel::ScopedMutex sync(sync_lock_);
  uint64_t fence = 0;
  {
    kernel::ScopedMutex guard(lock_);
    uint64_t alone = 0;
    const VgpuNativeStatus queued = queue_locked(request, &alone);
    if (queued != VgpuNativeStatus::Ok) [[unlikely]] return queued;
    if (request.response_bytes() != 0) reserved_ = Reserved{request.rsp_off(), request.response_bytes()};
    if (alone != 0) {
      fence = alone;
    } else {
      const VgpuNativeStatus flushed = flush_locked(&fence);
      if (flushed != VgpuNativeStatus::Ok) [[unlikely]] {
        reserved_ = Reserved();
        return flushed;
      }
    }
  }
  // Step 6: the fence, then the shared seqno, then the response.
  VgpuNativeStatus result = VgpuNativeStatus::Ok;
  const VgpuStatus waited = contexts_.wait(fence, kWaitUs);
  if (waited != VgpuStatus::Ok) [[unlikely]] result = fail_device(waited);
  if (result == VgpuNativeStatus::Ok) result = wait_seqno(request.seqno());
  if (result == VgpuNativeStatus::Ok && request.response_bytes() != 0) {
    const uint32_t n = request.response_bytes() < response.size() ? request.response_bytes() : static_cast<uint32_t>(response.size());
    if (!shared_.read(rsp_mem_offset_ + request.rsp_off(), response.first(n))) [[unlikely]] result = VgpuNativeStatus::BadHost;
    else if (copied) *copied = n;
  }
  kernel::ScopedMutex guard(lock_);
  reserved_ = Reserved();
  return result;
}

// ---------------------------------------------------------------- BOs and submissions

int64_t VgpuNativeContext::find_bo_locked(uint32_t resource) const {
  for (uint64_t i = 0; i < bos_.count(); ++i)
    if (bos_[i].resource == resource) return static_cast<int64_t>(i);
  return -1;
}

VgpuNativeStatus VgpuNativeContext::create_bo(VgpuNativeRequest& new_bo, uint64_t size, uint32_t blob_flags, VgpuNativeBo* out) {
  const VgpuNativeStatus checked = check_request(new_bo);
  if (checked != VgpuNativeStatus::Ok) [[unlikely]] return checked;
  if (new_bo.blob_id() == 0 || new_bo.response_bytes() != 0 || new_bo.is_submit() || new_bo.length() > VgpuContexts::kInlineStream || size == 0)
    [[unlikely]]
    return VgpuNativeStatus::BadRequest;
  const uint64_t alignment = device_.blob_alignment() > 1 ? device_.blob_alignment() : 1;
  if (size > ~uint64_t{0} - (alignment - 1)) [[unlikely]] return VgpuNativeStatus::BadRequest;
  const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
  const uint32_t id = device_.resource_ids().allocate();
  if (id == 0) [[unlikely]] return VgpuNativeStatus::OutOfMemory;
  {
    kernel::ScopedMutex guard(lock_);
    if (bos_.count() >= kMaxBos) [[unlikely]] return VgpuNativeStatus::OutOfMemory;
    VgpuNativeStatus sent = flush_locked(nullptr);   // step 7: what was buffered goes first
    if (sent != VgpuNativeStatus::Ok) [[unlikely]] return sent;
    new_bo.stamp(++seqno_, 0);
    sent = send_locked(new_bo.bytes(), -1, nullptr);   // the blob's command stream (section 17: a SUBMIT_3D right before CREATE_BLOB)
    if (sent != VgpuNativeStatus::Ok) [[unlikely]] return sent;
  }
  VgpuBlobDesc desc;
  desc.id = id;
  desc.ctx = ctx_;
  desc.mem = wire::kBlobMemHost3d;
  desc.flags = blob_flags;
  desc.blob_id = new_bo.blob_id();
  desc.size = rounded;
  const VgpuStatus created = blobs_.create(desc);
  if (created != VgpuStatus::Ok) [[unlikely]] return fail_device(created);
  const VgpuStatus attached = contexts_.attach_resource(ctx_, id);
  if (attached != VgpuStatus::Ok) [[unlikely]] {
    (void)blobs_.destroy(id);
    return fail_device(attached);
  }
  VgpuNativeBo bo{id, new_bo.blob_id(), rounded};
  kernel::ScopedMutex guard(lock_);
  VgpuNativeBo* record = bos_.emplace_back();
  if (!record) [[unlikely]] {
    (void)contexts_.detach_resource(ctx_, id);
    (void)blobs_.destroy(id);
    return VgpuNativeStatus::OutOfMemory;
  }
  *record = bo;
  *out = bo;
  return VgpuNativeStatus::Ok;
}

VgpuNativeStatus VgpuNativeContext::close_bo(uint32_t resource) {
  if (!open_) [[unlikely]] return VgpuNativeStatus::NotOpen;
  {
    kernel::ScopedMutex guard(lock_);
    if (find_bo_locked(resource) < 0) [[unlikely]] return VgpuNativeStatus::BadRequest;
    const VgpuNativeStatus flushed = flush_locked(nullptr);   // so that the detach cannot overtake buffered requests naming the BO
    if (flushed != VgpuNativeStatus::Ok) [[unlikely]] return flushed;
    const int64_t at = find_bo_locked(resource);
    if (at < 0) [[unlikely]] return VgpuNativeStatus::BadRequest;   // closed by another thread meanwhile
    (void)bos_.remove_at(static_cast<uint64_t>(at));
  }
  const VgpuStatus detached = contexts_.detach_resource(ctx_, resource);
  const VgpuStatus destroyed = blobs_.destroy(resource);
  if (detached != VgpuStatus::Ok) [[unlikely]] return fail_device(detached);
  if (destroyed != VgpuStatus::Ok) [[unlikely]] return fail_device(destroyed);
  return VgpuNativeStatus::Ok;
}

VgpuNativeStatus VgpuNativeContext::map_bo(uint32_t resource, VgpuBlobMapping* out) {
  if (!open_) [[unlikely]] return VgpuNativeStatus::NotOpen;
  {
    kernel::ScopedMutex guard(lock_);
    if (find_bo_locked(resource) < 0) [[unlikely]] return VgpuNativeStatus::BadRequest;
  }
  const VgpuStatus mapped = blobs_.map(resource, out);
  return mapped == VgpuStatus::Ok ? VgpuNativeStatus::Ok : fail_device(mapped);
}

VgpuNativeStatus VgpuNativeContext::submit(VgpuNativeRequest& request, uint32_t ring, uint64_t* fence) {
  *fence = 0;
  const VgpuNativeStatus checked = check_request(request);
  if (checked != VgpuNativeStatus::Ok) [[unlikely]] return checked;
  if (!request.is_submit() || ring >= kRings) [[unlikely]] return VgpuNativeStatus::BadRequest;
  kernel::ScopedMutex guard(lock_);
  VgpuNativeStatus sent = flush_locked(nullptr);   // step 8
  if (sent != VgpuNativeStatus::Ok) [[unlikely]] return sent;
  uint32_t rsp_off = 0;
  // A submission's response (amdgpu's bare {len, ret}) is written by the host but read by nobody: the slot only keeps it off others.
  if (request.response_bytes() != 0 && !place_response_locked(request.response_bytes(), &rsp_off)) [[unlikely]] return VgpuNativeStatus::BadRequest;
  request.stamp(++seqno_, rsp_off);
  return send_locked(request.bytes(), static_cast<int32_t>(ring), fence);
}

}  // namespace hardware::virtio_gpu
