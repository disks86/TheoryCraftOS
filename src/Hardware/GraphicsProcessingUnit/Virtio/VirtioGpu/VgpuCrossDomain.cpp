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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCrossDomain.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

namespace hardware::virtio_gpu {

using namespace wire::cross_domain;

namespace {

// Little-endian fields of a command or message being built or read (every target is little-endian, VgpuShared.hpp).
void put32(ByteView b, uint32_t at, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
void put64(ByteView b, uint32_t at, uint64_t v) {
  put32(b, at, static_cast<uint32_t>(v));
  put32(b, at + 4, static_cast<uint32_t>(v >> 32));
}
uint32_t get32(ConstByteView b, uint32_t at) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) v |= uint32_t{b[at + i]} << (8 * i);
  return v;
}
uint64_t get64(ConstByteView b, uint32_t at) { return uint64_t{get32(b, at)} | (uint64_t{get32(b, at + 4)} << 32); }

constexpr uint32_t kKnownMapBits = kMapCachingMask | (0x3u << kMapAccessShift);

}  // namespace

const char* vgpu_cross_status_name(VgpuCrossStatus status) {
  switch (status) {
    case VgpuCrossStatus::Ok: return "ok";
    case VgpuCrossStatus::Unsupported: return "cross-domain not supported by the device";
    case VgpuCrossStatus::NoChannel: return "the host cannot connect to that channel";
    case VgpuCrossStatus::BadRequest: return "bad request";
    case VgpuCrossStatus::NotOpen: return "not open";
    case VgpuCrossStatus::OutOfMemory: return "out of memory";
    case VgpuCrossStatus::DeviceError: return "device command failed";
    case VgpuCrossStatus::BadHost: return "the host broke the protocol";
    case VgpuCrossStatus::Timeout: return "fence timed out";
    case VgpuCrossStatus::NotReady: return "no message yet";
  }
  return "?";
}

bool VgpuCrossCapset::parse(ConstByteView data) {
  *this = VgpuCrossCapset();
  if (data.size() < Capset::kBytes) [[unlikely]] return false;
  version = get32(data, Capset::kVersion);
  supported_channels = get32(data, Capset::kSupportedChannels);
  supports_dmabuf = get32(data, Capset::kSupportsDmabuf);
  supports_external_gpu_memory = get32(data, Capset::kSupportsExternalGpuMemory);
  use_shareable_ring_blob = get32(data, Capset::kUseShareableRingBlob);
  return true;
}

bool VgpuCrossCapset::channel(uint32_t type) const {
  if (type == kChannelNone || type == kChannelInternalSocket) return true;
  return type < 32 && (supported_channels & (1u << type)) != 0;
}

VgpuCrossStatus VgpuCrossDomain::fail_device(VgpuStatus status) {
  device_status_ = status;
  switch (status) {
    case VgpuStatus::Ok: return VgpuCrossStatus::Ok;
    case VgpuStatus::Timeout: return VgpuCrossStatus::Timeout;
    case VgpuStatus::OutOfMemory: return VgpuCrossStatus::OutOfMemory;
    case VgpuStatus::BadRequest: return VgpuCrossStatus::BadRequest;
    default: return VgpuCrossStatus::DeviceError;
  }
}

// ---------------------------------------------------------------- rings

VgpuCrossStatus VgpuCrossDomain::make_ring(Ring& ring) {
  const uint64_t alignment = device_.blob_alignment() > 1 ? device_.blob_alignment() : 1;
  const uint64_t size = (uint64_t{kRingBytes} + alignment - 1) / alignment * alignment;
  ring.resource = device_.resource_ids().allocate();
  if (ring.resource == 0) [[unlikely]] return VgpuCrossStatus::OutOfMemory;
  VgpuBlobDesc desc;
  desc.id = ring.resource;
  desc.ctx = ctx_;
  desc.size = size;
  VgpuMemoryEntry entry;
  if (shareable_) {
    // Step 3: HOST3D with blob_id 0, which the host backs with shared memory; MAPPABLE so that the guest can read what it writes.
    desc.mem = wire::kBlobMemHost3d;
    desc.flags = wire::kBlobFlagUseMappable;
  } else {
    // One contiguous block: the host writes every message at offset 0 of the first entry.
    if (size > UINT32_MAX || !ring.memory.allocate(allocator_, size, 4096)) [[unlikely]] {
      ring.resource = 0;
      return VgpuCrossStatus::OutOfMemory;
    }
    entry.address = ring.memory.bus();
    entry.length = static_cast<uint32_t>(size);
    desc.mem = wire::kBlobMemGuest;
    desc.entries = ArrayView<const VgpuMemoryEntry>(&entry, 1);
  }
  const VgpuStatus created = blobs_.create(desc);
  if (created != VgpuStatus::Ok) [[unlikely]] {
    ring.resource = 0;
    ring.memory.release();
    return fail_device(created);
  }
  const VgpuStatus attached = contexts_.attach_resource(ctx_, ring.resource);
  if (attached != VgpuStatus::Ok) [[unlikely]] return fail_device(attached);
  if (shareable_) {
    VgpuBlobMapping mapping;
    const VgpuStatus mapped = blobs_.map(ring.resource, &mapping);
    if (mapped != VgpuStatus::Ok) [[unlikely]] return fail_device(mapped);
    if (!ring.shared.map(mapper_, mapping, kRingBytes)) [[unlikely]] return VgpuCrossStatus::Unsupported;
  }
  return VgpuCrossStatus::Ok;
}

void VgpuCrossDomain::drop_ring(Ring& ring, bool device_may_write) {
  ring.shared.drop();
  if (ring.resource != 0) {
    (void)contexts_.detach_resource(ctx_, ring.resource);
    const VgpuStatus destroyed = blobs_.destroy(ring.resource);   // UNMAP_BLOB (if mapped), then UNREF
    // Guest memory the device may still write (an unanswered UNREF, a poll still outstanding) is kept until the device is reset.
    if ((destroyed != VgpuStatus::Ok || device_may_write) && ring.memory.valid()) [[unlikely]]
      (void)render_.retire(static_cast<driver::DmaBuffer&&>(ring.memory));
    ring.resource = 0;
  }
  ring.memory.release();
}

bool VgpuCrossDomain::read_ring(const Ring& ring, ByteView out) const {
  if (shareable_) return ring.shared.read(0, out);
  if (!ring.memory.valid() || out.size() > ring.memory.size()) [[unlikely]] return false;
  ring.memory.invalidate();   // the device wrote it
  out.copy_from(ConstByteView(ring.memory.view()).first(out.size()));
  return true;
}

// ---------------------------------------------------------------- open / close

VgpuCrossStatus VgpuCrossDomain::open(uint32_t channel_type, StringView debug_name, const uint8_t* socket_uuid) {
  if (open_) [[unlikely]] return VgpuCrossStatus::BadRequest;
  if ((channel_type == kChannelInternalSocket) != (socket_uuid != nullptr)) [[unlikely]] return VgpuCrossStatus::BadRequest;
  if (!device_.has(feature::kVirgl) || !device_.has(feature::kContextInit) || !device_.has(feature::kResourceBlob)) [[unlikely]]
    return VgpuCrossStatus::Unsupported;
  kernel::ScopedMutex query(query_lock_);
  // Step 1.
  ByteBuffer data(allocator_);
  if (!data.put_zeros(Capset::kBytes)) [[unlikely]] return VgpuCrossStatus::OutOfMemory;
  uint32_t copied = 0;
  switch (capsets_.get(wire::kCapsetCrossDomain, 0, data.writable_view(), &copied)) {
    case VgpuCapsets::Result::Ok: break;
    case VgpuCapsets::Result::NoCapsets:
    case VgpuCapsets::Result::Unknown: return VgpuCrossStatus::Unsupported;
    case VgpuCapsets::Result::Timeout: return VgpuCrossStatus::Timeout;
    case VgpuCapsets::Result::OutOfMemory: return VgpuCrossStatus::OutOfMemory;
    default: return VgpuCrossStatus::BadHost;
  }
  if (!capset_.parse(data.view().first(copied))) [[unlikely]] return VgpuCrossStatus::BadHost;
  if (capset_.version < kCapsetVersion) [[unlikely]] return VgpuCrossStatus::Unsupported;
  if (!capset_.channel(channel_type)) return VgpuCrossStatus::NoChannel;
  device_status_ = VgpuStatus::Ok;
  shareable_ = capset_.use_shareable_ring_blob == 1 && blobs_.has_window();
  // Step 2.
  VgpuContextParams params;
  params.capset_id = wire::kCapsetCrossDomain;
  params.num_rings = kRings;
  params.debug_name = debug_name;
  const VgpuStatus created = contexts_.create(params, &ctx_);
  if (created != VgpuStatus::Ok) [[unlikely]] {
    ctx_ = 0;
    return fail_device(created);
  }
  // Step 3.
  VgpuCrossStatus status = make_ring(query_);
  if (status == VgpuCrossStatus::Ok && channel_type != kChannelNone) status = make_ring(channel_ring_);
  if (status != VgpuCrossStatus::Ok) [[unlikely]] {
    teardown();
    return status;
  }
  // Step 4: INIT.
  uint8_t init[Init::kBytes] = {};
  const ByteView command(init);
  put32(command, Init::kQueryRingId, query_.resource);
  put32(command, Init::kChannelRingId, channel_type != kChannelNone ? channel_ring_.resource : 0);
  put32(command, Init::kChannelType, channel_type);
  if (socket_uuid) command.subview(Init::kInternalSocketUuid, 16).copy_from(ConstByteView(socket_uuid, 16));
  {
    kernel::ScopedMutex guard(lock_);
    uint64_t fence = 0;
    status = submit_locked(command, kCmdInit, static_cast<int32_t>(kQueryRing), true, &fence);
  }
  if (status != VgpuCrossStatus::Ok) [[unlikely]] {
    teardown();
    return status;
  }
  channel_ = channel_type;
  read_pipes_ = kFirstReadPipe - 1;
  poll_fence_ = 0;
  open_ = true;
  return VgpuCrossStatus::Ok;
}

void VgpuCrossDomain::teardown() {
  const bool polling = poll_fence_ != 0 && !contexts_.done(poll_fence_);
  if (staging_.valid()) staging_.release();   // (every staged command was waited for before the call returned)
  drop_ring(channel_ring_, polling);
  drop_ring(query_, false);
  if (ctx_ != 0) {
    (void)contexts_.destroy(ctx_);
    ctx_ = 0;
  }
  poll_fence_ = 0;
  shareable_ = false;
}

void VgpuCrossDomain::close() {
  if (!open_) return;
  {
    kernel::ScopedMutex guard(lock_);
    while (owned_.count() != 0) {
      const uint32_t id = owned_[owned_.count() - 1];
      (void)contexts_.detach_resource(ctx_, id);
      (void)blobs_.destroy(id);
      (void)owned_.remove_at(owned_.count() - 1);
    }
    fs_items_.clear();
  }
  open_ = false;
  teardown();
}

uint32_t VgpuCrossDomain::blob_count() const { return static_cast<uint32_t>(owned_.count()); }

bool VgpuCrossDomain::owns_locked(uint32_t resource) const {
  for (uint32_t id : owned_)
    if (id == resource) return true;
  return false;
}

// ---------------------------------------------------------------- submission

VgpuCrossStatus VgpuCrossDomain::submit_locked(ByteView command, uint32_t cmd, int32_t ring, bool wait, uint64_t* fence) {
  if (command.size() < Header::kBytes || command.size() > kMaxCommandBytes) [[unlikely]] return VgpuCrossStatus::BadRequest;
  command[Header::kCmd] = static_cast<uint8_t>(cmd);
  command[Header::kRingIdx] = static_cast<uint8_t>(ring);
  command[Header::kCmdSize] = static_cast<uint8_t>(command.size());
  command[Header::kCmdSize + 1] = static_cast<uint8_t>(command.size() >> 8);
  put32(command, Header::kPad, 0);
  VgpuStatus status = VgpuStatus::Ok;
  bool staged = false;
  if (command.size() <= VgpuContexts::kInlineStream) {
    *fence = contexts_.submit(ctx_, ConstByteView(command), ring, &status);
  } else {
    if (!staging_.valid() && !staging_.allocate(allocator_, kMaxCommandBytes + 1, 4096)) [[unlikely]] return VgpuCrossStatus::OutOfMemory;
    staging_.view().first(command.size()).copy_from(ConstByteView(command));
    staging_.clean();
    const VgpuVirtqueue::Segment segment{staging_.bus(), static_cast<uint32_t>(command.size()), false};
    *fence = contexts_.submit_segments(ctx_, ArrayView<const VgpuVirtqueue::Segment>(&segment, 1), ring, &status);
    staged = true;
  }
  if (*fence == 0) [[unlikely]] return fail_device(status);
  if (wait || staged) {
    const VgpuStatus waited = contexts_.wait(*fence, kWaitUs);
    if (waited != VgpuStatus::Ok) [[unlikely]] {
      // A staging buffer the device may still read is retired, never written again.
      if (staged && waited == VgpuStatus::Timeout) (void)render_.retire(static_cast<driver::DmaBuffer&&>(staging_));
      return fail_device(waited);
    }
  }
  return VgpuCrossStatus::Ok;
}

// ---------------------------------------------------------------- step 5: images

VgpuCrossStatus VgpuCrossDomain::image_requirements(uint32_t width, uint32_t height, uint32_t drm_format, uint32_t flags,
                                                    VgpuCrossImageRequirements* out) {
  if (!open_) [[unlikely]] return VgpuCrossStatus::NotOpen;
  if (width == 0 || height == 0 || out == nullptr) [[unlikely]] return VgpuCrossStatus::BadRequest;
  kernel::ScopedMutex query(query_lock_);
  uint8_t request[GetImageRequirements::kBytes] = {};
  const ByteView command(request);
  put32(command, GetImageRequirements::kWidth, width);
  put32(command, GetImageRequirements::kHeight, height);
  put32(command, GetImageRequirements::kDrmFormat, drm_format);
  put32(command, GetImageRequirements::kFlags, flags);
  {
    kernel::ScopedMutex guard(lock_);
    uint64_t fence = 0;
    const VgpuCrossStatus sent = submit_locked(command, kCmdGetImageRequirements, static_cast<int32_t>(kQueryRing), true, &fence);
    if (sent != VgpuCrossStatus::Ok) [[unlikely]] return sent;
  }
  uint8_t answer[ImageRequirements::kBytes] = {};
  if (!read_ring(query_, ByteView(answer))) [[unlikely]] return VgpuCrossStatus::BadHost;
  const ConstByteView a(answer);
  VgpuCrossImageRequirements r;
  for (uint32_t i = 0; i < 4; ++i) {
    r.strides[i] = get32(a, ImageRequirements::kStrides + 4 * i);
    r.offsets[i] = get32(a, ImageRequirements::kOffsets + 4 * i);
  }
  r.modifier = get64(a, ImageRequirements::kModifier);
  r.size = get64(a, ImageRequirements::kSize);
  r.blob_id = get32(a, ImageRequirements::kBlobId);
  r.map_info = get32(a, ImageRequirements::kMapInfo);
  r.memory_idx = static_cast<int32_t>(get32(a, ImageRequirements::kMemoryIdx));
  r.physical_device_idx = static_cast<int32_t>(get32(a, ImageRequirements::kPhysicalDeviceIdx));
  // The host's item IDs start at 2; a size is needed; map_info holds a caching of MAP_BLOB's (0 none, 1-3) and the two access bits.
  const uint32_t caching = r.map_info & kMapCachingMask;
  if (r.blob_id < kFirstHostItem || r.size == 0 || caching > 3 || (r.map_info & ~kKnownMapBits) != 0) [[unlikely]]
    return VgpuCrossStatus::BadHost;
  *out = r;
  return VgpuCrossStatus::Ok;
}

VgpuCrossStatus VgpuCrossDomain::make_blob(uint64_t blob_id, uint64_t size, uint32_t blob_flags, uint32_t* resource) {
  if (!open_) [[unlikely]] return VgpuCrossStatus::NotOpen;
  if (resource == nullptr || size == 0 || blob_id < kFirstHostItem) [[unlikely]] return VgpuCrossStatus::BadRequest;
  const uint64_t alignment = device_.blob_alignment() > 1 ? device_.blob_alignment() : 1;
  if (size > UINT64_MAX - (alignment - 1)) [[unlikely]] return VgpuCrossStatus::BadRequest;
  {
    kernel::ScopedMutex guard(lock_);
    if (owned_.count() >= kMaxBlobs) [[unlikely]] return VgpuCrossStatus::OutOfMemory;
  }
  const uint32_t id = device_.resource_ids().allocate();
  if (id == 0) [[unlikely]] return VgpuCrossStatus::OutOfMemory;
  VgpuBlobDesc desc;
  desc.id = id;
  desc.ctx = ctx_;
  desc.mem = wire::kBlobMemHost3d;
  desc.flags = blob_flags;
  desc.blob_id = blob_id;
  desc.size = (size + alignment - 1) / alignment * alignment;
  const VgpuStatus created = blobs_.create(desc);
  if (created != VgpuStatus::Ok) [[unlikely]] return fail_device(created);
  const VgpuStatus attached = contexts_.attach_resource(ctx_, id);
  if (attached != VgpuStatus::Ok) [[unlikely]] {
    (void)blobs_.destroy(id);
    return fail_device(attached);
  }
  kernel::ScopedMutex guard(lock_);
  if (!owned_.push_back(id)) [[unlikely]] {
    (void)contexts_.detach_resource(ctx_, id);
    (void)blobs_.destroy(id);
    return VgpuCrossStatus::OutOfMemory;
  }
  *resource = id;
  return VgpuCrossStatus::Ok;
}

VgpuCrossStatus VgpuCrossDomain::create_blob(const VgpuCrossImageRequirements& requirements, uint32_t blob_flags, uint32_t* resource) {
  return make_blob(requirements.blob_id, requirements.size, blob_flags, resource);
}

VgpuCrossStatus VgpuCrossDomain::create_received_blob(const VgpuCrossIdentifier& item, uint32_t blob_flags, uint32_t* resource) {
  if (item.type != kIdVirtgpuBlob) [[unlikely]] return VgpuCrossStatus::BadRequest;
  return make_blob(item.id, item.size, blob_flags, resource);
}

VgpuCrossStatus VgpuCrossDomain::destroy_blob(uint32_t resource) {
  if (!open_) [[unlikely]] return VgpuCrossStatus::NotOpen;
  {
    kernel::ScopedMutex guard(lock_);
    bool found = false;
    for (uint64_t i = 0; i < owned_.count(); ++i) {
      if (owned_[i] == resource) {
        (void)owned_.remove_at(i);
        found = true;
        break;
      }
    }
    if (!found) [[unlikely]] return VgpuCrossStatus::BadRequest;
  }
  (void)contexts_.detach_resource(ctx_, resource);
  const VgpuStatus destroyed = blobs_.destroy(resource);
  return destroyed == VgpuStatus::Ok ? VgpuCrossStatus::Ok : fail_device(destroyed);
}

// ---------------------------------------------------------------- steps 6-8: messages

VgpuCrossStatus VgpuCrossDomain::send(ConstByteView data, ArrayView<VgpuCrossIdentifier> identifiers) {
  if (!open_) [[unlikely]] return VgpuCrossStatus::NotOpen;
  if (channel_ == kChannelNone || identifiers.size() > kMaxIdentifiers || data.size() > kMaxCommandBytes - SendReceive::kBytes) [[unlikely]]
    return VgpuCrossStatus::BadRequest;
  kernel::ScopedMutex guard(lock_);
  // Check every identifier before anything is consumed.
  uint32_t pipes = 0;
  for (const VgpuCrossIdentifier& id : identifiers) {
    switch (id.type) {
      case kIdVirtgpuBlob:
        if (!owns_locked(id.id) && id.id != query_.resource && id.id != channel_ring_.resource) [[unlikely]]
          return VgpuCrossStatus::BadRequest;
        break;
      case kIdVirtioFsBlob: {
        bool found = false;
        for (uint32_t item : fs_items_) found |= item == id.id;
        if (!found) [[unlikely]] return VgpuCrossStatus::BadRequest;
        break;
      }
      case kIdReadPipe:
        ++pipes;
        break;
      default:
        return VgpuCrossStatus::BadRequest;   // the host rejects every other type in a SEND
    }
  }
  if (pipes > UINT32_MAX - read_pipes_) [[unlikely]] return VgpuCrossStatus::BadRequest;
  ByteBuffer message(allocator_);
  if (!message.put_zeros(SendReceive::kBytes) || !message.append(data)) [[unlikely]] return VgpuCrossStatus::OutOfMemory;
  const ByteView m = message.writable_view();
  put32(m, SendReceive::kNumIdentifiers, static_cast<uint32_t>(identifiers.size()));
  put32(m, SendReceive::kOpaqueDataSize, static_cast<uint32_t>(data.size()));
  uint32_t next_pipe = read_pipes_;
  for (uint32_t i = 0; i < identifiers.size(); ++i) {
    // A read pipe's identifier is the one the host will give it: its counter, incremented before use.
    const uint32_t value = identifiers[i].type == kIdReadPipe ? ++next_pipe : identifiers[i].id;
    put32(m, SendReceive::kIdentifiers + 4 * i, value);
    put32(m, SendReceive::kIdentifierTypes + 4 * i, identifiers[i].type);
  }
  uint64_t fence = 0;
  const VgpuCrossStatus sent = submit_locked(m, kCmdSend, static_cast<int32_t>(kQueryRing), true, &fence);
  if (sent != VgpuCrossStatus::Ok) [[unlikely]] return sent;
  // Taken: the read pipes now exist on the host, the virtio-fs items are consumed.
  next_pipe = read_pipes_;
  for (VgpuCrossIdentifier& id : identifiers) {
    if (id.type == kIdReadPipe) id.id = ++next_pipe;
    if (id.type == kIdVirtioFsBlob) {
      for (uint64_t k = 0; k < fs_items_.count(); ++k) {
        if (fs_items_[k] == id.id) {
          (void)fs_items_.remove_at(k);
          break;
        }
      }
    }
  }
  read_pipes_ = next_pipe;
  return VgpuCrossStatus::Ok;
}

VgpuCrossStatus VgpuCrossDomain::write(uint32_t identifier, ConstByteView data, bool hang_up) {
  if (!open_) [[unlikely]] return VgpuCrossStatus::NotOpen;
  if (data.size() > kMaxCommandBytes - WriteRead::kBytes) [[unlikely]] return VgpuCrossStatus::BadRequest;
  ByteBuffer message(allocator_);
  if (!message.put_zeros(WriteRead::kBytes) || !message.append(data)) [[unlikely]] return VgpuCrossStatus::OutOfMemory;
  const ByteView m = message.writable_view();
  put32(m, WriteRead::kIdentifier, identifier);
  put32(m, WriteRead::kHangUp, hang_up ? 1 : 0);
  put32(m, WriteRead::kOpaqueDataSize, static_cast<uint32_t>(data.size()));
  kernel::ScopedMutex guard(lock_);
  uint64_t fence = 0;
  return submit_locked(m, kCmdWrite, static_cast<int32_t>(kQueryRing), true, &fence);
}

VgpuCrossStatus VgpuCrossDomain::poll() {
  if (!open_) [[unlikely]] return VgpuCrossStatus::NotOpen;
  if (channel_ == kChannelNone) [[unlikely]] return VgpuCrossStatus::BadRequest;
  kernel::ScopedMutex guard(lock_);
  if (poll_fence_ != 0) return VgpuCrossStatus::Ok;
  uint8_t command[Header::kBytes] = {};
  uint64_t fence = 0;
  const VgpuCrossStatus sent = submit_locked(ByteView(command), kCmdPoll, static_cast<int32_t>(kChannelRing), false, &fence);
  if (sent != VgpuCrossStatus::Ok) [[unlikely]] return sent;
  poll_fence_ = fence;
  return VgpuCrossStatus::Ok;
}

VgpuCrossStatus VgpuCrossDomain::receive(uint64_t timeout_us, VgpuCrossMessage* out) {
  if (!open_) [[unlikely]] return VgpuCrossStatus::NotOpen;
  if (out == nullptr) [[unlikely]] return VgpuCrossStatus::BadRequest;
  const VgpuCrossStatus polled = poll();
  if (polled != VgpuCrossStatus::Ok) [[unlikely]] return polled;
  const uint64_t fence = poll_fence_;
  const VgpuStatus waited = contexts_.wait(fence, timeout_us);
  if (waited == VgpuStatus::Timeout) return VgpuCrossStatus::NotReady;   // still outstanding: an ordinary answer
  {
    kernel::ScopedMutex guard(lock_);
    poll_fence_ = 0;
  }
  if (waited != VgpuStatus::Ok) [[unlikely]] return fail_device(waited);
  // The message: header, then RECEIVE's or READ's fields, then data, all inside the ring and the 4096-byte limit.
  ByteBuffer ring(allocator_);   // (4 KiB: off the kernel stack)
  if (!ring.put_zeros(kRingBytes)) [[unlikely]] return VgpuCrossStatus::OutOfMemory;
  if (!read_ring(channel_ring_, ring.writable_view())) [[unlikely]] return VgpuCrossStatus::BadHost;
  const ConstByteView r = ring.view();
  const uint32_t cmd = r[Header::kCmd];
  const uint32_t cmd_size = uint32_t{r[Header::kCmdSize]} | (uint32_t{r[Header::kCmdSize + 1]} << 8);
  out->command = cmd;
  out->identifier_count = 0;
  out->identifier = 0;
  out->hang_up = false;
  out->data.clear();
  uint32_t data_at = 0, data_bytes = 0;
  if (cmd == kCmdReceive) {
    const uint32_t count = get32(r, SendReceive::kNumIdentifiers);
    data_bytes = get32(r, SendReceive::kOpaqueDataSize);
    if (count > kMaxIdentifiers || data_bytes > kMaxMessageBytes - SendReceive::kBytes) [[unlikely]] return VgpuCrossStatus::BadHost;
    out->identifier_count = count;
    for (uint32_t i = 0; i < count; ++i) {
      out->identifiers[i].id = get32(r, SendReceive::kIdentifiers + 4 * i);
      out->identifiers[i].type = get32(r, SendReceive::kIdentifierTypes + 4 * i);
      out->identifiers[i].size = get32(r, SendReceive::kIdentifierSizes + 4 * i);
      if (out->identifiers[i].type == 0 || out->identifiers[i].type > kIdSocket) [[unlikely]] return VgpuCrossStatus::BadHost;
    }
    data_at = SendReceive::kBytes;
  } else if (cmd == kCmdRead) {
    out->identifier = get32(r, WriteRead::kIdentifier);
    const uint32_t hang_up = get32(r, WriteRead::kHangUp);
    data_bytes = get32(r, WriteRead::kOpaqueDataSize);
    if (hang_up > 1 || data_bytes > kMaxMessageBytes - WriteRead::kBytes) [[unlikely]] return VgpuCrossStatus::BadHost;
    out->hang_up = hang_up == 1;
    data_at = WriteRead::kBytes;
  } else [[unlikely]] {
    return VgpuCrossStatus::BadHost;
  }
  // cmd_size, where the host fills it, covers the message; a smaller one contradicts opaque_data_size.
  if (cmd_size != 0 && cmd_size < data_at + data_bytes) [[unlikely]] return VgpuCrossStatus::BadHost;
  if (!out->data.append(r.subview(data_at, data_bytes))) [[unlikely]] return VgpuCrossStatus::OutOfMemory;
  return VgpuCrossStatus::Ok;
}

// ---------------------------------------------------------------- the remaining commands

VgpuCrossStatus VgpuCrossDomain::simple(uint32_t cmd, uint32_t bytes, uint32_t id_offset, uint32_t id, uint64_t fs_id, uint64_t handle,
                                        const uint8_t* uuid) {
  if (!open_) [[unlikely]] return VgpuCrossStatus::NotOpen;
  uint8_t storage[32] = {};
  const ByteView command = ByteView(storage).first(bytes);
  put32(command, id_offset, id);
  if (cmd == kCmdCreateAtomicMemorySentinel || cmd == kCmdImportVirtiofsHandle) {
    put64(command, CreateAtomicMemorySentinel::kFsId, fs_id);
    put64(command, CreateAtomicMemorySentinel::kHandle, handle);
  }
  if (uuid) command.subview(AssignSocketUuid::kSocketUuid, AssignSocketUuid::kSocketUuidBytes).copy_from(ConstByteView(uuid, 16));
  kernel::ScopedMutex guard(lock_);
  uint64_t fence = 0;
  return submit_locked(command, cmd, static_cast<int32_t>(kQueryRing), true, &fence);
}

namespace {
bool sentinel_id(uint32_t id) { return id >= kSentinelFirst && id <= kSentinelLast; }
}  // namespace

VgpuCrossStatus VgpuCrossDomain::create_sentinel(uint64_t fs_id, uint64_t handle, uint32_t id) {
  if (!sentinel_id(id)) [[unlikely]] return VgpuCrossStatus::BadRequest;
  return simple(kCmdCreateAtomicMemorySentinel, CreateAtomicMemorySentinel::kBytes, CreateAtomicMemorySentinel::kId, id, fs_id, handle,
                nullptr);
}

VgpuCrossStatus VgpuCrossDomain::signal_sentinel(uint32_t id) {
  if (!sentinel_id(id)) [[unlikely]] return VgpuCrossStatus::BadRequest;
  return simple(kCmdSignalAtomicMemorySentinel, SignalAtomicMemorySentinel::kBytes, SignalAtomicMemorySentinel::kId, id, 0, 0, nullptr);
}

VgpuCrossStatus VgpuCrossDomain::destroy_sentinel(uint32_t id) {
  if (!sentinel_id(id)) [[unlikely]] return VgpuCrossStatus::BadRequest;
  return simple(kCmdDestroyAtomicMemorySentinel, DestroyAtomicMemorySentinel::kBytes, DestroyAtomicMemorySentinel::kId, id, 0, 0, nullptr);
}

VgpuCrossStatus VgpuCrossDomain::read_create_event(uint32_t id) {
  return simple(kCmdReadCreateEvent, ReadCreateEvent::kBytes, ReadCreateEvent::kId, id, 0, 0, nullptr);
}

VgpuCrossStatus VgpuCrossDomain::import_virtiofs_handle(uint64_t fs_id, uint64_t handle, uint32_t id) {
  if (!open_) [[unlikely]] return VgpuCrossStatus::NotOpen;
  {
    kernel::ScopedMutex guard(lock_);
    if (fs_items_.count() >= kMaxFsItems) [[unlikely]] return VgpuCrossStatus::OutOfMemory;
    for (uint32_t item : fs_items_)
      if (item == id) [[unlikely]] return VgpuCrossStatus::BadRequest;
  }
  const VgpuCrossStatus sent =
      simple(kCmdImportVirtiofsHandle, ImportVirtiofsHandle::kBytes, ImportVirtiofsHandle::kId, id, fs_id, handle, nullptr);
  if (sent != VgpuCrossStatus::Ok) [[unlikely]] return sent;
  kernel::ScopedMutex guard(lock_);
  return fs_items_.push_back(id) ? VgpuCrossStatus::Ok : VgpuCrossStatus::OutOfMemory;
}

VgpuCrossStatus VgpuCrossDomain::assign_socket_uuid(const uint8_t (&uuid)[16], uint32_t id) {
  return simple(kCmdAssignSocketUuid, AssignSocketUuid::kBytes, AssignSocketUuid::kId, id, 0, 0, uuid);
}

}  // namespace hardware::virtio_gpu
