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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuGfxstream.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuNativeTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuShared.hpp"

namespace hardware::virtio_gpu {

namespace asg = wire::asg;

namespace {

// The ring_buffer of each view, and the fields of the to_host ring's configuration.
constexpr uint32_t kToHost = asg::Blob::kToHost;
constexpr uint32_t kToHostLarge = asg::Blob::kToHostLargeXfer;
constexpr uint32_t kFromHostLarge = asg::Blob::kFromHostLargeXfer;
constexpr uint32_t kData = asg::Blob::kDataBuffer;
constexpr uint32_t kConfig = kToHost + asg::Ring::kConfig;
constexpr uint32_t kDescriptorBytes = 8;
static_assert(asg::Ring::kBytes <= 4096 && kData == VgpuGfxstream::kRingPages, "the rings fit their pages");
static_assert(asg::kRingBufBytes % kDescriptorBytes == 0, "descriptors never straddle the ring's end");

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

uint32_t le32_at(ConstByteView b, uint32_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}

}  // namespace

const char* vgpu_gfx_status_name(VgpuGfxStatus status) {
  switch (status) {
    case VgpuGfxStatus::Ok: return "ok";
    case VgpuGfxStatus::Unsupported: return "gfxstream not supported by the device";
    case VgpuGfxStatus::BadRequest: return "bad request";
    case VgpuGfxStatus::NotOpen: return "not open";
    case VgpuGfxStatus::OutOfMemory: return "out of memory";
    case VgpuGfxStatus::DeviceError: return "device command failed";
    case VgpuGfxStatus::BadHost: return "the host broke the protocol";
    case VgpuGfxStatus::Timeout: return "the host did not answer in time";
    case VgpuGfxStatus::Failed: return "the host failed the stream";
  }
  return "?";
}

bool VgpuGfxCapset::parse(ConstByteView data) {
  namespace c = wire::native::VulkanCapset;
  *this = VgpuGfxCapset();
  if (data.size() < c::kBlobalignment + 4) [[unlikely]] return false;
  protocol_version = le32_at(data, c::kProtocolversion);
  ring_size = le32_at(data, c::kRingsize);
  buffer_size = le32_at(data, c::kBuffersize);
  blob_alignment = le32_at(data, c::kBlobalignment);
  return true;
}

VgpuGfxStatus VgpuGfxstream::fail_device(VgpuStatus status) {
  device_status_ = status;
  switch (status) {
    case VgpuStatus::Ok: return VgpuGfxStatus::Ok;
    case VgpuStatus::Timeout: return VgpuGfxStatus::Timeout;
    case VgpuStatus::OutOfMemory: return VgpuGfxStatus::OutOfMemory;
    default: return VgpuGfxStatus::DeviceError;
  }
}

// ---------------------------------------------------------------- open / close

VgpuGfxStatus VgpuGfxstream::open(StringView debug_name) {
  if (open_) [[unlikely]] return VgpuGfxStatus::BadRequest;
  if (!device_.has(feature::kVirgl) || !device_.has(feature::kContextInit) || !device_.has(feature::kResourceBlob) || !blobs_.has_window())
    [[unlikely]]
    return VgpuGfxStatus::Unsupported;
  // Step 1.
  VgpuCapsetInfo info;
  if (!capsets_.info(wire::kCapsetGfxstreamVulkan, &info)) [[unlikely]] return VgpuGfxStatus::Unsupported;
  ByteBuffer data(allocator_);
  if (!data.put_zeros(wire::native::VulkanCapset::kBytes)) [[unlikely]] return VgpuGfxStatus::OutOfMemory;
  uint32_t copied = 0;
  switch (capsets_.get(wire::kCapsetGfxstreamVulkan, info.max_version, data.writable_view(), &copied)) {
    case VgpuCapsets::Result::Ok: break;
    case VgpuCapsets::Result::Timeout: return VgpuGfxStatus::Timeout;
    case VgpuCapsets::Result::OutOfMemory: return VgpuGfxStatus::OutOfMemory;
    case VgpuCapsets::Result::NoCapsets:
    case VgpuCapsets::Result::Unknown: return VgpuGfxStatus::Unsupported;
    default: return VgpuGfxStatus::BadHost;
  }
  if (!capset_.parse(data.view().first(copied))) [[unlikely]] return VgpuGfxStatus::BadHost;
  const uint64_t capset_alignment = capset_.blob_alignment == 0 ? 4096 : capset_.blob_alignment;
  if (capset_.ring_size < kRingPages || !power_of_two(capset_.buffer_size) || !power_of_two(capset_alignment)) [[unlikely]]
    return VgpuGfxStatus::BadHost;
  uint64_t alignment = capset_alignment > 4096 ? capset_alignment : 4096;
  const uint64_t device_alignment = device_.blob_alignment();
  if (device_alignment > alignment) alignment = device_alignment;
  if (!power_of_two(alignment) || alignment > (1u << 30)) [[unlikely]] return VgpuGfxStatus::BadHost;
  const uint64_t blob_bytes = (uint64_t{kData} + capset_.buffer_size + alignment - 1) & ~(alignment - 1);
  device_status_ = VgpuStatus::Ok;
  dead_ = false;
  // Step 2: the context and the blob.
  VgpuContextParams params;
  params.capset_id = wire::kCapsetGfxstreamVulkan;
  params.num_rings = 1;
  params.debug_name = debug_name;
  const VgpuStatus created = contexts_.create(params, &ctx_);
  if (created != VgpuStatus::Ok) [[unlikely]] {
    ctx_ = 0;
    return fail_device(created);
  }
  resource_ = device_.resource_ids().allocate();
  if (resource_ == 0) [[unlikely]] {
    teardown();
    return VgpuGfxStatus::OutOfMemory;
  }
  VgpuBlobDesc desc;
  desc.id = resource_;
  desc.ctx = ctx_;
  desc.mem = wire::kBlobMemHost3d;
  desc.flags = wire::kBlobFlagUseMappable;
  desc.size = blob_bytes;
  VgpuStatus status = blobs_.create(desc);
  if (status != VgpuStatus::Ok) [[unlikely]] {
    resource_ = 0;
    teardown();
    return fail_device(status);
  }
  status = contexts_.attach_resource(ctx_, resource_);
  // Step 3: CONTEXT_CREATE, waited for.
  if (status == VgpuStatus::Ok) {
    uint8_t command[wire::native::GfxstreamContextCreate::kBytes] = {};
    const ByteView c(command);
    shared::store32(c, wire::native::GfxstreamContextCreate::kHdr, wire::native::kContextCreate);
    shared::store32(c, wire::native::GfxstreamContextCreate::kResourceid, resource_);
    const uint64_t fence = contexts_.submit(ctx_, ConstByteView(command), 0, &status);
    if (fence != 0) status = contexts_.wait(fence, kWaitUs);
  }
  // Step 4: map.
  VgpuBlobMapping mapping;
  if (status == VgpuStatus::Ok) status = blobs_.map(resource_, &mapping);
  if (status != VgpuStatus::Ok) [[unlikely]] {
    teardown();
    return fail_device(status);
  }
  if (!shared_.map(mapper_, mapping, blob_bytes)) [[unlikely]] {
    teardown();
    return VgpuGfxStatus::Unsupported;
  }
  // Step 5.
  const ByteView m = memory();
  shared::store32(m, kConfig + asg::Config::kHostConsumedPos, 0);
  shared::store32(m, kConfig + asg::Config::kGuestWritePos, 0);
  shared::store32_release(m, kConfig + asg::Config::kTransferMode, asg::kTransferModeSmall);
  buffer_size_ = shared::load32_acquire(m, kConfig + asg::Config::kBufferSize);
  flush_interval_ = shared::load32_acquire(m, kConfig + asg::Config::kFlushInterval);
  if (!power_of_two(buffer_size_) || buffer_size_ > capset_.buffer_size || flush_interval_ == 0 || flush_interval_ > buffer_size_ / 2 ||
      buffer_size_ % flush_interval_ != 0) [[unlikely]] {
    teardown();
    return VgpuGfxStatus::BadHost;
  }
  chunks_ = buffer_size_ / flush_interval_;
  chunk_ = 0;
  pings_ = 0;
  open_ = true;
  if (failed()) [[unlikely]] {
    close();
    return VgpuGfxStatus::Failed;
  }
  return VgpuGfxStatus::Ok;
}

void VgpuGfxstream::teardown() {
  shared_.drop();
  if (resource_ != 0) {
    (void)contexts_.detach_resource(ctx_, resource_);
    (void)blobs_.destroy(resource_);   // UNMAP_BLOB if mapped, then UNREF
    resource_ = 0;
  }
  if (ctx_ != 0) {
    (void)contexts_.destroy(ctx_);
    ctx_ = 0;
  }
  buffer_size_ = flush_interval_ = chunks_ = chunk_ = 0;
}

void VgpuGfxstream::close() {
  if (!open_) return;
  open_ = false;
  dead_ = false;
  teardown();
}

// ---------------------------------------------------------------- doorbell and waits

uint32_t VgpuGfxstream::state() const { return shared::load32_acquire(memory(), kToHost + asg::Ring::kState); }

bool VgpuGfxstream::failed() {
  dead_ |= shared::load32_acquire(memory(), kConfig + asg::Config::kInError) == 1;
  return dead_;
}

VgpuGfxStatus VgpuGfxstream::ping() {
  uint8_t command[wire::native::GfxstreamContextPing::kBytes] = {};
  const ByteView c(command);
  shared::store32(c, wire::native::GfxstreamContextPing::kHdr, wire::native::kContextPing);
  shared::store32(c, wire::native::GfxstreamContextPing::kResourceid, resource_);
  VgpuStatus status = VgpuStatus::Ok;
  if (contexts_.submit(ctx_, ConstByteView(command), 0, &status) == 0) [[unlikely]] return fail_device(status);
  ++pings_;
  return VgpuGfxStatus::Ok;
}

template <class Ready>
VgpuGfxStatus VgpuGfxstream::wait(Ready ready) {
  driver::ITimeSource& time = device_.time();
  const uint64_t start = time.now_us();
  bool pinged = false;
  for (;;) {
    if (failed()) [[unlikely]] return VgpuGfxStatus::Failed;
    if (ready()) return VgpuGfxStatus::Ok;
    // A host that is not consuming is woken once per wait.
    const uint32_t s = state();
    if (!pinged && s != asg::kStateCanConsume && s != asg::kStateRendering) {
      const VgpuGfxStatus p = ping();
      if (p != VgpuGfxStatus::Ok) [[unlikely]] return p;
      pinged = true;
      continue;
    }
    if (time.now_us() - start >= kWaitUs) [[unlikely]] return VgpuGfxStatus::Timeout;
    time.delay_us(kPollUs);
  }
}

// ---------------------------------------------------------------- data buffer

void VgpuGfxstream::copy_in(uint32_t index, ConstByteView data) {
  const uint32_t at = index & (buffer_size_ - 1);
  const uint64_t first = data.size() < uint64_t{buffer_size_ - at} ? data.size() : uint64_t{buffer_size_ - at};
  (void)shared_.write(kData + at, data.first(first));
  if (first < data.size()) (void)shared_.write(kData, data.subview(first));
}

void VgpuGfxstream::copy_out(uint32_t index, ByteView out) const {
  const uint32_t at = index & (buffer_size_ - 1);
  const uint64_t first = out.size() < uint64_t{buffer_size_ - at} ? out.size() : uint64_t{buffer_size_ - at};
  (void)shared_.read(kData + at, out.first(first));
  if (first < out.size()) (void)shared_.read(kData, out.subview(first));
}

// ---------------------------------------------------------------- writing

VgpuGfxStatus VgpuGfxstream::write(ConstByteView data) {
  if (!open_) [[unlikely]] return VgpuGfxStatus::NotOpen;
  if (failed()) [[unlikely]] return VgpuGfxStatus::Failed;
  if (data.empty()) return VgpuGfxStatus::Ok;
  if (data.size() > UINT32_MAX) [[unlikely]] return VgpuGfxStatus::BadRequest;
  return data.size() <= flush_interval_ ? small(data) : large(data);
}

VgpuGfxStatus VgpuGfxstream::small(ConstByteView data) {
  const ByteView m = memory();
  const uint32_t ring = asg::kRingBufBytes;
  // At most chunks - 1 descriptors outstanding.
  VgpuGfxStatus status = wait([&] {
    const uint32_t used = shared::load32_acquire(m, kToHost + asg::Ring::kWritePos) - shared::load32_acquire(m, kToHost + asg::Ring::kReadPos);
    return ((used & (ring - 1)) / kDescriptorBytes) < chunks_ - 1;
  });
  if (status != VgpuGfxStatus::Ok) [[unlikely]] return status;
  const uint32_t s = state();
  if (s != asg::kStateCanConsume && s != asg::kStateRendering) {
    status = ping();
    if (status != VgpuGfxStatus::Ok) [[unlikely]] return status;
  }
  const uint32_t offset = chunk_ * flush_interval_;
  chunk_ = chunk_ + 1 == chunks_ ? 0 : chunk_ + 1;
  copy_in(offset, data);
  const uint32_t write_pos = shared::load32(m, kToHost + asg::Ring::kWritePos);
  const uint32_t at = kToHost + asg::Ring::kBuf + (write_pos & (ring - 1) & ~(kDescriptorBytes - 1));
  shared::store32(m, at, offset);
  shared::store32(m, at + 4, static_cast<uint32_t>(data.size()));
  shared::store32_release(m, kToHost + asg::Ring::kWritePos, write_pos + kDescriptorBytes);
  if (state() != asg::kStateRendering) return ping();
  return VgpuGfxStatus::Ok;
}

VgpuGfxStatus VgpuGfxstream::large(ConstByteView data) {
  const ByteView m = memory();
  const auto empty = [&](uint32_t base) {
    return shared::load32_acquire(m, base + asg::Ring::kWritePos) == shared::load32_acquire(m, base + asg::Ring::kReadPos);
  };
  VgpuGfxStatus status = wait([&] { return empty(kToHost) && empty(kToHostLarge); });
  if (status != VgpuGfxStatus::Ok) [[unlikely]] return status;
  shared::store32(m, kConfig + asg::Config::kTransferSize, static_cast<uint32_t>(data.size()));
  shared::store32_release(m, kConfig + asg::Config::kTransferMode, asg::kTransferModeLarge);
  const uint32_t piece = buffer_size_ / 4;
  uint64_t sent = 0;
  while (sent < data.size()) {
    const uint32_t n = data.size() - sent < piece ? static_cast<uint32_t>(data.size() - sent) : piece;
    status = wait([&] {
      const uint32_t free = shared::load32_acquire(m, kToHostLarge + asg::Ring::kReadPos) -
                            shared::load32_acquire(m, kToHostLarge + asg::Ring::kWritePos) - 1;
      return (free & (buffer_size_ - 1)) >= n;
    });
    if (status != VgpuGfxStatus::Ok) [[unlikely]] break;
    const uint32_t s = state();
    if (s != asg::kStateCanConsume && s != asg::kStateRendering) {
      status = ping();
      if (status != VgpuGfxStatus::Ok) [[unlikely]] break;
    }
    const uint32_t write_pos = shared::load32(m, kToHostLarge + asg::Ring::kWritePos);
    copy_in(write_pos, data.subview(sent, n));
    shared::store32_release(m, kToHostLarge + asg::Ring::kWritePos, write_pos + n);
    sent += n;
    if (state() != asg::kStateRendering) {
      status = ping();
      if (status != VgpuGfxStatus::Ok) [[unlikely]] break;
    }
  }
  if (status == VgpuGfxStatus::Ok) status = wait([&] { return empty(kToHostLarge); });
  shared::store32_release(m, kConfig + asg::Config::kTransferMode, asg::kTransferModeSmall);
  return status;
}

VgpuGfxStatus VgpuGfxstream::flush() {
  if (!open_) [[unlikely]] return VgpuGfxStatus::NotOpen;
  const ByteView m = memory();
  return wait([&] {
    return shared::load32_acquire(m, kToHost + asg::Ring::kWritePos) == shared::load32_acquire(m, kToHost + asg::Ring::kReadPos) &&
           shared::load32_acquire(m, kToHostLarge + asg::Ring::kWritePos) == shared::load32_acquire(m, kToHostLarge + asg::Ring::kReadPos);
  });
}

// ---------------------------------------------------------------- reading

VgpuGfxStatus VgpuGfxstream::read(ByteView out) {
  if (!open_) [[unlikely]] return VgpuGfxStatus::NotOpen;
  // The replies share the data buffer with what was written: the host must have consumed it first.
  VgpuGfxStatus status = flush();
  if (status != VgpuGfxStatus::Ok) [[unlikely]] return status;
  const ByteView m = memory();
  uint64_t got = 0;
  while (got < out.size()) {
    uint32_t available = 0;
    status = wait([&] {
      available = (shared::load32_acquire(m, kFromHostLarge + asg::Ring::kWritePos) -
                   shared::load32_acquire(m, kFromHostLarge + asg::Ring::kReadPos)) & (buffer_size_ - 1);
      return available != 0;
    });
    if (status != VgpuGfxStatus::Ok) [[unlikely]] return status;
    const uint64_t n = out.size() - got < available ? out.size() - got : available;
    const uint32_t read_pos = shared::load32(m, kFromHostLarge + asg::Ring::kReadPos);
    copy_out(read_pos, out.subview(got, n));
    shared::store32_release(m, kFromHostLarge + asg::Ring::kReadPos, read_pos + static_cast<uint32_t>(n));
    got += n;
  }
  return VgpuGfxStatus::Ok;
}

VgpuGfxStatus VgpuGfxstream::gl_call(const VgpuGfxGlEncoder& encoder, VgpuGfxChecksum& checksum, VgpuGfxGlReply* reply) {
  if (encoder.packet().size() < wire::gfx_gl::kHeaderBytes || encoder.command() == nullptr) [[unlikely]] return VgpuGfxStatus::BadRequest;
  VgpuGfxStatus status = write(encoder.packet());
  if (status != VgpuGfxStatus::Ok || encoder.reply_bytes() == 0) return status;
  reply_.clear();
  if (!reply_.put_zeros(encoder.reply_bytes())) [[unlikely]] return VgpuGfxStatus::OutOfMemory;
  status = read(reply_.writable_view());
  if (status != VgpuGfxStatus::Ok) [[unlikely]] return status;
  VgpuGfxGlReply local;
  VgpuGfxGlReply& r = reply ? *reply : local;
  if (r.parse(encoder, checksum, reply_.view()) != VgpuGfxResult::Ok) [[unlikely]] {
    dead_ = true;   // a checksum mismatch is fatal for the stream
    return VgpuGfxStatus::BadHost;
  }
  return VgpuGfxStatus::Ok;
}

VgpuGfxStatus VgpuGfxstream::vk_call(const VgpuGfxVkEncoder& encoder, uint32_t reply_bytes) {
  if (encoder.packet().size() < 8) [[unlikely]] return VgpuGfxStatus::BadRequest;
  VgpuGfxStatus status = write(encoder.packet());
  if (status != VgpuGfxStatus::Ok || reply_bytes == 0) return status;
  reply_.clear();
  if (!reply_.put_zeros(reply_bytes)) [[unlikely]] return VgpuGfxStatus::OutOfMemory;
  return read(reply_.writable_view());
}

}  // namespace hardware::virtio_gpu
