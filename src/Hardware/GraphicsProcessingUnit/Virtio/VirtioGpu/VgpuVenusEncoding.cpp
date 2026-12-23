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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVenusEncoding.hpp"

namespace hardware::virtio_gpu {

using namespace wire::venus;

const CommandInfo* vgpu_venus_command(uint32_t type) {
  if (type >= kCommandTypeCount) return nullptr;
  const CommandInfo* info = &kCommands[type];
  return info->name ? info : nullptr;
}

namespace {
// [a, a + n) and [b, b + m) overlap (a zero-sized region overlaps nothing).
bool overlap(uint64_t a, uint64_t n, uint64_t b, uint64_t m) { return n != 0 && m != 0 && a < b + m && b < a + n; }
}  // namespace

bool vgpu_venus_ring_info_valid(const VgpuVenusRingInfo& info, const char** why) {
  auto refuse = [&](const char* rule) {
    if (why) *why = rule;
    return false;
  };
  // Check 2 (the resource's own size is the caller's: the ring layer passes a range of its blob).
  if (info.size == 0 || info.offset > ~uint64_t{0} - info.size) [[unlikely]] return refuse("ring range wraps or is empty");
  struct Region {
    uint64_t at, bytes;
  };
  const Region regions[5] = {{info.head, 4}, {info.tail, 4}, {info.status, 4}, {info.buffer, info.buffer_size}, {info.extra, info.extra_size}};
  // Check 3: inside, 4-byte aligned at both ends, no overlap.
  for (const Region& r : regions) {
    if (r.at > info.size || r.bytes > info.size - r.at) [[unlikely]] return refuse("a ring region lies outside the ring's memory");
    if (((r.at | r.bytes) & 3u) != 0) [[unlikely]] return refuse("a ring region is not 4-byte aligned");
  }
  for (uint32_t i = 0; i < 5; ++i)
    for (uint32_t j = i + 1; j < 5; ++j)
      if (overlap(regions[i].at, regions[i].bytes, regions[j].at, regions[j].bytes)) [[unlikely]] return refuse("ring regions overlap");
  // Check 4.
  if (info.buffer_size == 0 || (info.buffer_size & (info.buffer_size - 1)) != 0 || info.buffer_size > kVgpuVenusMaxRingBuffer) [[unlikely]]
    return refuse("ring buffer size is not a power of two of at most 16 MiB");
  // Check 6.
  (void)info.monitor_period_us;   // 0 means "no monitor structure", so a chained period is never 0
  return true;
}

// ---------------------------------------------------------------- encoder

void VgpuVenusEncoder::command(uint32_t type, uint32_t flags) {
  if (!vgpu_venus_command(type) || (flags & ~kCommandFlagGenerateReply) != 0) [[unlikely]] {
    fail();
    return;
  }
  u32(type);
  u32(flags);
}

void VgpuVenusEncoder::pad_from(uint64_t start) {
  const uint64_t written = out_.position() - start;
  out_.zeros((4 - (written & 3)) & 3);
}

void VgpuVenusEncoder::array_u16(ArrayView<const uint16_t> values) {
  count(values.size());
  const uint64_t start = out_.position();
  for (uint16_t v : values) out_.le16(v);
  pad_from(start);
}

void VgpuVenusEncoder::array_u32(ArrayView<const uint32_t> values) {
  count(values.size());
  for (uint32_t v : values) u32(v);
}

void VgpuVenusEncoder::array_u64(ArrayView<const uint64_t> values) {
  count(values.size());
  for (uint64_t v : values) u64(v);
}

void VgpuVenusEncoder::string(StringView text) {
  count(text.size() + 1);
  const uint64_t start = out_.position();
  out_.bytes(text.bytes());
  out_.u8(0);
  pad_from(start);
}

void VgpuVenusEncoder::blob(ConstByteView data) {
  count(data.size());
  const uint64_t start = out_.position();
  out_.bytes(data);
  pad_from(start);
}

void VgpuVenusEncoder::raw(ConstByteView encoded) {
  if ((encoded.size() & 3u) != 0) [[unlikely]] {
    fail();
    return;
  }
  out_.bytes(encoded);
}

void VgpuVenusEncoder::set_reply_command_stream(const VgpuVenusStream& stream) {
  command(kVkSetReplyCommandStreamMESA);
  count(1);
  u32(stream.resource);
  size_t_value(stream.offset);
  size_t_value(stream.size);
}

void VgpuVenusEncoder::seek_reply_command_stream(uint64_t position) {
  command(kVkSeekReplyCommandStreamMESA);
  size_t_value(position);
}

void VgpuVenusEncoder::execute_command_streams(ArrayView<const VgpuVenusStream> streams, ArrayView<const uint64_t> reply_positions,
                                               ArrayView<const VgpuVenusStreamDependency> dependencies, uint32_t flags) {
  if (streams.size() > 0xffffffffull || dependencies.size() > 0xffffffffull || flags != 0 ||
      (!reply_positions.empty() && reply_positions.size() != streams.size())) [[unlikely]] {
    fail();
    return;
  }
  command(kVkExecuteCommandStreamsMESA);
  u32(static_cast<uint32_t>(streams.size()));
  count(streams.size());
  for (const VgpuVenusStream& s : streams) {
    u32(s.resource);
    size_t_value(s.offset);
    size_t_value(s.size);
  }
  array_u64(reply_positions);   // optional: count 0 when absent
  u32(static_cast<uint32_t>(dependencies.size()));
  count(dependencies.size());
  for (const VgpuVenusStreamDependency& d : dependencies) {
    u32(d.src);
    u32(d.dst);
  }
  u32(flags);
}

void VgpuVenusEncoder::create_ring(uint64_t ring, const VgpuVenusRingInfo& info) {
  if (!vgpu_venus_ring_info_valid(info)) [[unlikely]] {
    fail();
    return;
  }
  command(kVkCreateRingMESA);
  u64(ring);
  count(1);
  i32(kStructureTypeRingCreateInfoMesa);
  // pNext in nested order: the monitor structure, inside it the priority structure (each structure's members follow its own chain).
  if (info.monitor_period_us != 0) {
    chain_begin(kStructureTypeRingMonitorInfoMesa);
    if (info.has_priority) {   // the monitor structure's own pNext: the priority structure, then the end of the chain inside it
      chain_begin(kStructureTypeRingPriorityInfoMesa);
      chain_end();
      i32(info.priority);
    } else {
      chain_end();
    }
    u32(info.monitor_period_us);
  } else if (info.has_priority) {
    chain_begin(kStructureTypeRingPriorityInfoMesa);
    chain_end();
    i32(info.priority);
  } else {
    chain_end();
  }
  u32(0);   // flags: VkRingCreateFlagsMESA has no bits
  u32(info.resource);
  size_t_value(info.offset);
  size_t_value(info.size);
  u64(info.idle_timeout_ns);
  size_t_value(info.head);
  size_t_value(info.tail);
  size_t_value(info.status);
  size_t_value(info.buffer);
  size_t_value(info.buffer_size);
  size_t_value(info.extra);
  size_t_value(info.extra_size);
}

void VgpuVenusEncoder::destroy_ring(uint64_t ring) {
  command(kVkDestroyRingMESA);
  u64(ring);
}

void VgpuVenusEncoder::notify_ring(uint64_t ring, uint32_t seqno, uint32_t flags) {
  if (flags != 0) [[unlikely]] {
    fail();
    return;
  }
  command(kVkNotifyRingMESA);
  u64(ring);
  u32(seqno);
  u32(flags);
}

void VgpuVenusEncoder::write_ring_extra(uint64_t ring, uint64_t offset, uint32_t value) {
  command(kVkWriteRingExtraMESA);
  u64(ring);
  size_t_value(offset);
  u32(value);
}

void VgpuVenusEncoder::get_memory_resource_properties(uint64_t device, uint32_t resource, bool with_allocation_size, uint32_t flags) {
  command(kVkGetMemoryResourcePropertiesMESA, flags);
  handle(device);
  u32(resource);
  // Out parameter: only the sType / pNext skeleton ("Out parameters").
  count(1);
  i32(kStructureTypeMemoryResourcePropertiesMesa);
  if (with_allocation_size) {
    chain_begin(kStructureTypeMemoryResourceAllocationSizePropertiesMesa);
    chain_end();   // (the chained structure's own pNext; out structures carry no members)
  } else {
    chain_end();
  }
}

void VgpuVenusEncoder::reset_fence_resource(uint64_t device, uint64_t fence) {
  command(kVkResetFenceResourceMESA);
  handle(device);
  handle(fence);
}

void VgpuVenusEncoder::wait_semaphore_resource(uint64_t device, uint64_t semaphore) {
  command(kVkWaitSemaphoreResourceMESA);
  handle(device);
  handle(semaphore);
}

void VgpuVenusEncoder::import_semaphore_resource(uint64_t device, uint64_t semaphore, uint32_t resource) {
  command(kVkImportSemaphoreResourceMESA);
  handle(device);
  count(1);
  i32(kStructureTypeImportSemaphoreResourceInfoMesa);
  chain_end();
  handle(semaphore);
  u32(resource);
}

void VgpuVenusEncoder::submit_virtqueue_seqno(uint64_t ring, uint64_t seqno) {
  command(kVkSubmitVirtqueueSeqnoMESA);
  u64(ring);
  u64(seqno);
}

void VgpuVenusEncoder::wait_virtqueue_seqno(uint64_t seqno) {
  command(kVkWaitVirtqueueSeqnoMESA);
  u64(seqno);
}

void VgpuVenusEncoder::wait_ring_seqno(uint64_t ring, uint64_t seqno) {
  command(kVkWaitRingSeqnoMESA);
  u64(ring);
  u64(seqno);
}

void VgpuVenusEncoder::region(const VgpuVenusImageRegion& r) {
  u32(r.row_length);
  u32(r.image_height);
  u32(r.aspect_mask);   // VkImageSubresourceLayers
  u32(r.mip_level);
  u32(r.base_array_layer);
  u32(r.layer_count);
  i32(r.x);             // VkOffset3D
  i32(r.y);
  i32(r.z);
  u32(r.width);         // VkExtent3D
  u32(r.height);
  u32(r.depth);
}

void VgpuVenusEncoder::copy_image_to_memory(uint64_t device, uint32_t copy_flags, uint64_t image, int32_t layout,
                                            const VgpuVenusImageRegion& r, uint64_t data_size, uint32_t flags) {
  command(kVkCopyImageToMemoryMESA, flags);
  handle(device);
  count(1);
  i32(kStructureTypeCopyImageToMemoryInfoMesa);
  chain_end();
  u32(copy_flags);
  handle(image);
  enum32(layout);
  region(r);
  size_t_value(data_size);
  count(data_size);   // pData is an output: only its count travels
}

void VgpuVenusEncoder::copy_memory_to_image(uint64_t device, uint32_t copy_flags, uint64_t image, int32_t layout,
                                            ArrayView<const VgpuVenusMemoryToImageCopy> regions, uint32_t flags) {
  if (regions.size() > 0xffffffffull) [[unlikely]] {
    fail();
    return;
  }
  command(kVkCopyMemoryToImageMESA, flags);
  handle(device);
  count(1);
  i32(kStructureTypeCopyMemoryToImageInfoMesa);
  chain_end();
  u32(copy_flags);
  handle(image);
  enum32(layout);
  u32(static_cast<uint32_t>(regions.size()));
  count(regions.size());
  for (const VgpuVenusMemoryToImageCopy& c : regions) {
    i32(kStructureTypeMemoryToImageCopyMesa);
    chain_end();
    size_t_value(c.data.size());
    blob(c.data);
    region(c.region);
  }
}

// ---------------------------------------------------------------- decoder

bool VgpuVenusDecoder::command(uint32_t type) {
  const uint32_t got = in_.le32();
  if (!in_.ok() || got != type) [[unlikely]] {
    failed_ = true;
    return false;
  }
  return true;
}

uint64_t VgpuVenusDecoder::count(uint64_t max) {
  const uint64_t n = in_.le64();
  if (!in_.ok() || n > max) [[unlikely]] {
    failed_ = true;
    return 0;
  }
  return n;
}

void VgpuVenusDecoder::expect_stype(int32_t stype) {
  if (i32() != stype) [[unlikely]] failed_ = true;
}

void VgpuVenusDecoder::blob(ByteView out, uint64_t* n) {
  *n = 0;
  const uint64_t length = count(out.size());
  if (!ok()) [[unlikely]] return;
  if (!in_.read_into(out.first(length))) [[unlikely]] {
    failed_ = true;
    return;
  }
  skip_padding(length);
  if (!in_.ok()) [[unlikely]] {
    failed_ = true;
    return;
  }
  *n = length;
}

void VgpuVenusDecoder::array_u32(ArrayView<uint32_t> out, uint64_t* n) {
  *n = 0;
  const uint64_t length = count(out.size());
  for (uint64_t i = 0; i < length && ok(); ++i) out[i] = u32();
  if (ok()) *n = length;
}

void VgpuVenusDecoder::array_u64(ArrayView<uint64_t> out, uint64_t* n) {
  *n = 0;
  const uint64_t length = count(out.size());
  for (uint64_t i = 0; i < length && ok(); ++i) out[i] = u64();
  if (ok()) *n = length;
}

void VgpuVenusDecoder::empty_chain() { (void)count(0); }

bool vgpu_venus_decode_memory_resource_properties(ConstByteView reply, VgpuVenusMemoryResourceProperties* out) {
  *out = VgpuVenusMemoryResourceProperties();
  VgpuVenusDecoder in(reply);
  if (!in.command(kVkGetMemoryResourcePropertiesMESA)) [[unlikely]] return false;
  out->result = in.result();
  if (in.count(1) != 1) [[unlikely]] return false;
  in.expect_stype(kStructureTypeMemoryResourcePropertiesMesa);
  // pNext: either nothing or the allocation-size structure (with its own, empty, chain).
  const uint64_t chained = in.count(1);
  if (chained == 1) {
    in.expect_stype(kStructureTypeMemoryResourceAllocationSizePropertiesMesa);
    in.empty_chain();
    out->allocation_size = in.u64();
    out->has_allocation_size = true;
  }
  out->memory_type_bits = in.u32();
  return in.ok();
}

bool vgpu_venus_decode_copy_image_to_memory(ConstByteView reply, int32_t* result, ByteView data, uint64_t* n) {
  *n = 0;
  VgpuVenusDecoder in(reply);
  if (!in.command(kVkCopyImageToMemoryMESA)) [[unlikely]] return false;
  *result = in.result();
  in.blob(data, n);
  return in.ok();
}

bool vgpu_venus_decode_result(ConstByteView reply, uint32_t type, int32_t* result) {
  const CommandInfo* info = vgpu_venus_command(type);
  if (!info || info->returns != Returns::Result) [[unlikely]] return false;
  VgpuVenusDecoder in(reply);
  if (!in.command(type)) [[unlikely]] return false;
  *result = in.result();
  return in.ok();
}

}  // namespace hardware::virtio_gpu
