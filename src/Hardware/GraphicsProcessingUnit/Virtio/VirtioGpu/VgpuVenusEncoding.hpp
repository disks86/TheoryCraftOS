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

// The Venus command encoding (docs/Hardware/Virtual/VirtioGpu.Venus.md): stream framing, the encoding rules of every parameter kind, pNext
// chains, object IDs, every VK_MESA_venus_protocol command and the decoding of replies.
//
// VgpuVenusEncoder writes into a buffer the caller owns. A command is its type and flags followed by its parameters in declaration order
// ("Stream framing"); the primitives below follow "Encoding rules": 8- and 16-bit values padded to 4 bytes, 64-bit values as 8 bytes with no
// extra alignment (the stream is 4-byte granular), floats as their bit pattern, handles as 64-bit object IDs, pointers and arrays as a
// 64-bit count followed by the values with the padding to 4 added once after all of them, strings and sized void data as blobs (count,
// bytes, padding), unions as a 32-bit member index then the member, pNext chains in nested order (chain_begin / chain_end). A write that does
// not fit makes the encoder fail for good (ok() false) and writes nothing more, so a truncated command can never be sent.
//
// The Venus-specific commands (the table "Commands" of the companion) have typed encoders that also apply the rules the host checks, so a
// command that would make the host mark the context fatal is refused here: flags types with no bits defined must be 0, a ring's regions
// must be 4-byte aligned, non-overlapping and inside the ring's memory, its buffer a power of two of at most 16 MiB, a monitor period non-zero
// ("Ring checks and host error handling" 1-6). The Vulkan core and extension structures named by the other commands are the Vulkan
// registry's; their callers encode them member by member with the primitives (the companion tabulates only the Venus structures).
//
// VgpuVenusDecoder reads a reply ("Stream framing": the command type, the return value, then every non-const pointer or array parameter in
// order) with every count checked against what is left, so a short or corrupted reply fails instead of reading past its end.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVenusTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/StringView.hpp"

namespace hardware::virtio_gpu {

// VkCommandStreamDescriptionMESA.
struct VgpuVenusStream {
  uint32_t resource = 0;
  uint64_t offset = 0;
  uint64_t size = 0;
};

// VkCommandStreamDependencyMESA.
struct VgpuVenusStreamDependency {
  uint32_t src = 0;
  uint32_t dst = 0;
};

// VkRingCreateInfoMESA with its optional chain (VkRingMonitorInfoMESA, VkRingPriorityInfoMESA). Offsets are relative to `offset`.
struct VgpuVenusRingInfo {
  uint32_t resource = 0;
  uint64_t offset = 0, size = 0;
  uint64_t idle_timeout_ns = 0;
  uint64_t head = 0, tail = 0, status = 0;
  uint64_t buffer = 0, buffer_size = 0;
  uint64_t extra = 0, extra_size = 0;
  uint32_t monitor_period_us = 0;   // 0: no VkRingMonitorInfoMESA
  bool has_priority = false;        // VkRingPriorityInfoMESA (spec version 2)
  int32_t priority = 0;
};

// The host's limit on a ring's command buffer (VKR_RING_BUFFER_MAX_SIZE, companion "Ring checks" 4).
inline constexpr uint64_t kVgpuVenusMaxRingBuffer = 16ull << 20;

// Ring checks 2-4 and 6 (1 and 5 are about the resource and its memory, which the ring layer checks). False names the first broken rule
// in *why (optional).
[[nodiscard]] bool vgpu_venus_ring_info_valid(const VgpuVenusRingInfo& info, const char** why = nullptr);

// VkImageSubresourceLayers, VkOffset3D and VkExtent3D with the row layout of a host image copy (VkCopyImageToMemoryInfoMESA,
// VkMemoryToImageCopyMESA).
struct VgpuVenusImageRegion {
  uint32_t row_length = 0, image_height = 0;   // memoryRowLength, memoryImageHeight
  uint32_t aspect_mask = 0, mip_level = 0, base_array_layer = 0, layer_count = 0;
  int32_t x = 0, y = 0, z = 0;
  uint32_t width = 0, height = 0, depth = 0;
};

struct VgpuVenusMemoryToImageCopy {
  ConstByteView data;   // dataSize and pData
  VgpuVenusImageRegion region;
};

// The name and return type of a command type; nullptr for an unassigned value or one beyond the table.
const wire::venus::CommandInfo* vgpu_venus_command(uint32_t type);

class VgpuVenusEncoder {
 public:
  explicit VgpuVenusEncoder(ByteView out) : out_(out) {}

  bool ok() const { return out_.ok(); }
  uint64_t size() const { return out_.position(); }
  ConstByteView bytes() const { return out_.written(); }

  // Stream framing: an assigned command type and its flags (only GENERATE_REPLY is defined).
  void command(uint32_t type, uint32_t flags = 0);

  // Encoding rules.
  void u8(uint8_t v) { u32(v); }
  void u16(uint16_t v) { u32(v); }
  void u32(uint32_t v) { out_.le32(v); }
  void i32(int32_t v) { out_.le32(static_cast<uint32_t>(v)); }
  void u64(uint64_t v) { out_.le64(v); }
  void i64(int64_t v) { out_.le64(static_cast<uint64_t>(v)); }
  // Floating-point values travel as their bit patterns ("Encoding rules"); the kernel has no floating point (AArch64 builds with general
  // registers only), so the caller passes the IEEE 754 bits.
  void f32_bits(uint32_t bits) { out_.le32(bits); }
  void f64_bits(uint64_t bits) { out_.le64(bits); }
  void size_t_value(uint64_t v) { out_.le64(v); }
  void enum32(int32_t v) { i32(v); }
  void bool32(bool v) { u32(v ? 1u : 0u); }
  void handle(uint64_t object_id) { out_.le64(object_id); }   // 0: a null handle
  // A pointer or array: the element count (1 for one value, 0 for NULL), then the caller writes the values.
  void count(uint64_t n) { out_.le64(n); }
  void null_pointer() { count(0); }
  // Arrays of plain values: count, values, padding once (8- and 16-bit elements are packed, not padded each).
  void array_u8(ConstByteView values) { blob(values); }
  void array_u16(ArrayView<const uint16_t> values);
  void array_u32(ArrayView<const uint32_t> values);
  void array_u64(ArrayView<const uint64_t> values);
  void array_f32_bits(ArrayView<const uint32_t> bits) { array_u32(bits); }
  void array_handles(ArrayView<const uint64_t> ids) { array_u64(ids); }
  // A `char *` string: count including the terminating NUL, the bytes, the NUL, padding. null_string(): a NULL string (count 0).
  void string(StringView text);
  void null_string() { count(0); }
  // `void *` with a known size: count, bytes, padding.
  void blob(ConstByteView data);
  // A union: the index of the member that follows.
  void union_tag(uint32_t index) { u32(index); }
  // pNext: chain_begin(sType) for the next known structure, then that structure's own pNext (another chain_begin, or chain_end() when no
  // further known structure remains), then its members. Every chain therefore ends with exactly one chain_end(), in its last structure.
  void chain_begin(int32_t stype) {
    count(1);
    i32(stype);
  }
  void chain_end() { count(0); }
  // Already-encoded parameters (a multiple of 4 bytes).
  void raw(ConstByteView encoded);

  // ---- VK_MESA_venus_protocol commands (companion "Commands"). `flags` GENERATE_REPLY where the command may have one.
  void set_reply_command_stream(const VgpuVenusStream& stream);
  void seek_reply_command_stream(uint64_t position);
  // reply_positions: empty or one per stream; flags must be 0 (no bits are defined).
  void execute_command_streams(ArrayView<const VgpuVenusStream> streams, ArrayView<const uint64_t> reply_positions,
                               ArrayView<const VgpuVenusStreamDependency> dependencies, uint32_t flags = 0);
  void create_ring(uint64_t ring, const VgpuVenusRingInfo& info);
  void destroy_ring(uint64_t ring);
  void notify_ring(uint64_t ring, uint32_t seqno, uint32_t flags = 0);
  void write_ring_extra(uint64_t ring, uint64_t offset, uint32_t value);
  // Output: VkMemoryResourcePropertiesMESA, optionally chained with VkMemoryResourceAllocationSizePropertiesMESA (the skeleton only).
  void get_memory_resource_properties(uint64_t device, uint32_t resource, bool with_allocation_size, uint32_t flags = wire::venus::kCommandFlagGenerateReply);
  void reset_fence_resource(uint64_t device, uint64_t fence);
  void wait_semaphore_resource(uint64_t device, uint64_t semaphore);
  void import_semaphore_resource(uint64_t device, uint64_t semaphore, uint32_t resource);
  void submit_virtqueue_seqno(uint64_t ring, uint64_t seqno);
  void wait_virtqueue_seqno(uint64_t seqno);
  void wait_ring_seqno(uint64_t ring, uint64_t seqno);
  void copy_image_to_memory(uint64_t device, uint32_t copy_flags, uint64_t image, int32_t layout, const VgpuVenusImageRegion& region,
                            uint64_t data_size, uint32_t flags = wire::venus::kCommandFlagGenerateReply);
  void copy_memory_to_image(uint64_t device, uint32_t copy_flags, uint64_t image, int32_t layout,
                            ArrayView<const VgpuVenusMemoryToImageCopy> regions, uint32_t flags = wire::venus::kCommandFlagGenerateReply);

 private:
  void fail() { out_.zeros(out_.space() + 1); }   // (writing past the end is how ByteWriter fails for good)
  void pad_from(uint64_t start);
  void region(const VgpuVenusImageRegion& r);

  ByteWriter out_;
};

// One process's (here: one Venus context's) object IDs: a counter from 1 ("Object IDs"); every instance, device, queue, memory and other
// object takes the next one before the host has created it. Thread-safe.
class VgpuVenusObjectIds {
 public:
  uint64_t next() { return __atomic_add_fetch(&last_, 1, __ATOMIC_RELAXED); }
  uint64_t last() const { return __atomic_load_n(&last_, __ATOMIC_RELAXED); }

 private:
  uint64_t last_ = 0;
};

// A reply: every read fails (and keeps failing) once the reply is short or a value is out of range.
class VgpuVenusDecoder {
 public:
  explicit VgpuVenusDecoder(ConstByteView reply) : in_(reply) {}
  bool ok() const { return in_.ok() && !failed_; }
  uint64_t position() const { return in_.position(); }
  uint64_t remaining() const { return in_.remaining(); }

  // The reply's command type: false when it is not `type`.
  [[nodiscard]] bool command(uint32_t type);
  uint32_t u32() { return in_.le32(); }
  int32_t i32() { return static_cast<int32_t>(in_.le32()); }
  uint64_t u64() { return in_.le64(); }
  uint32_t f32_bits() { return in_.le32(); }   // (the IEEE 754 bits: see VgpuVenusEncoder::f32_bits)
  uint64_t f64_bits() { return in_.le64(); }
  int32_t result() { return i32(); }
  uint64_t handle() { return u64(); }
  // A pointer or array count of at most `max` (more fails: the caller's array has no room).
  uint64_t count(uint64_t max);
  // The structure's sType; fails when it is not `stype`.
  void expect_stype(int32_t stype);
  // A blob into `out`: fails when it is longer than `out`; *n receives its length.
  void blob(ByteView out, uint64_t* n);
  void array_u32(ArrayView<uint32_t> out, uint64_t* n);
  void array_u64(ArrayView<uint64_t> out, uint64_t* n);
  // Skips a pNext chain the caller does not know (only empty chains are skippable: a structure's length cannot be known): fails otherwise.
  void empty_chain();

 private:
  void skip_padding(uint64_t bytes) { (void)in_.skip((4 - (bytes & 3)) & 3); }
  ByteReader in_;
  bool failed_ = false;
};

// vkGetMemoryResourcePropertiesMESA's reply.
struct VgpuVenusMemoryResourceProperties {
  int32_t result = 0;
  uint32_t memory_type_bits = 0;
  bool has_allocation_size = false;
  uint64_t allocation_size = 0;
};
[[nodiscard]] bool vgpu_venus_decode_memory_resource_properties(ConstByteView reply, VgpuVenusMemoryResourceProperties* out);
// vkCopyImageToMemoryMESA's reply: the result and the data (at most data.size() bytes; *n how many).
[[nodiscard]] bool vgpu_venus_decode_copy_image_to_memory(ConstByteView reply, int32_t* result, ByteView data, uint64_t* n);
// A reply that carries only a VkResult (vkCopyMemoryToImageMESA and the other commands whose only output is the return value).
[[nodiscard]] bool vgpu_venus_decode_result(ConstByteView reply, uint32_t type, int32_t* result);

}  // namespace hardware::virtio_gpu
