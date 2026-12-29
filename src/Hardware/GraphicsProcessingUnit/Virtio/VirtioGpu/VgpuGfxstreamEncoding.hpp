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

// The packets of a gfxstream stream (docs/Hardware/Virtual/VirtioGpu.GfxstreamGl.md and VirtioGpu.HostProtocols.md section 2 "Vulkan
// encoding"), independent of the transport that carries them (VgpuGfxstream).
//
// GLES 1, GLES 2/3 and renderControl (VgpuGfxGlEncoder): {opcode, total size} then the parameters in the order and form of the command's
// generated signature (VgpuGfxstreamGlTables.hpp): scalars at their size without padding, "in" pointers as a 32-bit count and the bytes (a
// NULL only where nullAllowed, count 0), "out" pointers as the count alone, "inout" as count and bytes, DMA buffers as one 64-bit address;
// then the version-1 checksum when it is on. Unsupported commands are refused. Each parameter call is checked against the signature, and
// finish() refuses a packet that is missing parameters, so a packet the host would misparse cannot be produced. The reply the host owes
// (out/inout bytes in order, the return value, the checksum) is described by reply_bytes() and checked by VgpuGfxChecksum::check_reply().
//
// Checksum version 1: 8 bytes after every packet and reply, {the byte count before the checksum with its 32 bits reversed, the number of
// checksummed packets this side wrote before (for a reply, replies read before)}. Version 0 adds nothing. The version is min(host, 1) and
// only takes effect after rcSelectChecksumHelper was sent (the caller switches it then).
//
// Vulkan (VgpuGfxVkEncoder): {opcode, size, [seqno]} then the parameters: native-order scalars and handles (64-bit), optional pointers as a
// 64-bit big-endian presence value, strings as a 32-bit big-endian length and the bytes (NULL: length 0), string arrays as a big-endian
// count and strings, and pNext chains of {big-endian size, sType, members} ended by a size of 0. A sequence number is present only with
// QUEUE_SUBMIT_WITH_COMMANDS and never on vkCmd* calls; with that feature a vkCmd* call's first parameter (the command-buffer handle) is
// left out. Opcodes outside the 386 of the table are refused.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuGfxstreamGlTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuHostProtocolTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace hardware::virtio_gpu {

enum class VgpuGfxApi : uint8_t { RenderControl, Gles1, Gles2 };

// The command of `opcode` in its API's table (nullptr when the opcode is not one of the API's).
const wire::gfx_gl::Command* vgpu_gfx_gl_command(VgpuGfxApi api, uint32_t opcode);
// The API whose opcode range holds `opcode` (false for none, including the Vulkan ranges).
bool vgpu_gfx_gl_api_of(uint32_t opcode, VgpuGfxApi* api);
// The Vulkan command of `opcode` (nullptr when not one of the 386).
const wire::gfx_vk::Command* vgpu_gfx_vk_command(uint32_t opcode);
// The checksum version a guest uses for the host-extensions string `extensions` (min(N, 1) of ANDROID_EMU_CHECKSUM_HELPER_v<N>, 0 if
// absent).
uint32_t vgpu_gfx_checksum_version(StringView extensions);
uint32_t vgpu_gfx_reverse_bits(uint32_t value);

enum class VgpuGfxResult : uint8_t {
  Ok,
  UnknownCommand,   // not in the table
  Unsupported,      // the table marks it unsupported: never sent
  WrongParameter,   // a parameter of another kind than the signature's next one, a NULL where none is allowed, a value too wide
  Incomplete,       // finish() before every parameter was given
  TooLarge,         // the packet would pass 4 GiB, or a count does not fit 32 bits
  OutOfMemory,
  BadReply,         // a reply of the wrong size or with a wrong checksum
};

class VgpuGfxChecksum {
 public:
  static constexpr uint32_t kMaxVersion = wire::gfx_gl::kChecksumVersionMax;
  // Switches to `version` (0 or 1; above 1 is refused). The counters restart.
  [[nodiscard]] bool set_version(uint32_t version);
  uint32_t version() const { return version_; }
  uint32_t bytes() const { return version_ == 1 ? wire::gfx_gl::kChecksumV1Bytes : 0; }
  // Appends the checksum of a packet of `packet_bytes` bytes (written before it) to `out` and counts the packet.
  [[nodiscard]] bool append(ByteBuffer& out, uint32_t packet_bytes);
  // Checks the checksum at the end of `reply` (its last bytes()) and counts the reply. False: a mismatch (fatal for the stream).
  [[nodiscard]] bool check_reply(ConstByteView reply);
  uint32_t packets() const { return packets_; }
  uint32_t replies() const { return replies_; }

 private:
  uint32_t version_ = 0, packets_ = 0, replies_ = 0;
};

class VgpuGfxGlEncoder {
 public:
  explicit VgpuGfxGlEncoder(allocators::IAllocator& allocator) : packet_(allocator) {}
  [[nodiscard]] VgpuGfxResult begin(VgpuGfxApi api, uint32_t opcode);
  // A scalar of the signature's next size (1, 2, 4 or 8 bytes; a value wider than that is refused). A GLfloat or GLclampf is passed as its
  // IEEE-754 bit pattern (the kernel is built without floating point on some targets).
  [[nodiscard]] VgpuGfxResult scalar(uint64_t value);
  // An "in" or "inout" pointer with its bytes; null_pointer() for a NULL (only where nullAllowed).
  [[nodiscard]] VgpuGfxResult in(ConstByteView bytes);
  [[nodiscard]] VgpuGfxResult null_pointer();
  // An "out" pointer of `bytes` bytes (the reply brings them).
  [[nodiscard]] VgpuGfxResult out(uint32_t bytes);
  // A DMA buffer by its address.
  [[nodiscard]] VgpuGfxResult dma(uint64_t address);
  // Completes the packet (size, checksum) into `packet()`.
  [[nodiscard]] VgpuGfxResult finish(VgpuGfxChecksum& checksum);
  ConstByteView packet() const { return packet_.view(); }
  // The reply the host owes for the finished packet (0: none, the guest does not wait).
  uint32_t reply_bytes() const { return reply_bytes_; }
  // The return value's size (0 for void) and the bytes of the out/inout buffers before it.
  uint32_t return_bytes() const { return return_bytes_; }
  uint32_t reply_buffers() const { return reply_buffers_; }
  const wire::gfx_gl::Command* command() const { return command_; }

 private:
  [[nodiscard]] VgpuGfxResult next(char* kind);
  [[nodiscard]] bool count_reply(uint32_t bytes);
  ByteBuffer packet_;
  const wire::gfx_gl::Command* command_ = nullptr;
  uint32_t param_ = 0;
  uint32_t reply_buffers_ = 0, return_bytes_ = 0, reply_bytes_ = 0;
  bool failed_ = false;
};

// Reads a GL reply: the out/inout buffers in order, then the return value, then the checksum.
class VgpuGfxGlReply {
 public:
  // Checks `reply` against what `encoder` said the host owes (size and checksum).
  [[nodiscard]] VgpuGfxResult parse(const VgpuGfxGlEncoder& encoder, VgpuGfxChecksum& checksum, ConstByteView reply);
  ConstByteView buffers() const { return buffers_; }
  uint64_t return_value() const { return value_; }

 private:
  ConstByteView buffers_;
  uint64_t value_ = 0;
};

class VgpuGfxVkEncoder {
 public:
  explicit VgpuGfxVkEncoder(allocators::IAllocator& allocator) : packet_(allocator) {}
  // The stream features agreed at instance creation (wire::asg::kFeature*).
  void set_features(uint32_t features) { features_ = features; }
  uint32_t features() const { return features_; }
  uint32_t next_seqno() const { return seqno_; }

  [[nodiscard]] VgpuGfxResult begin(uint32_t opcode);
  // The command-buffer handle of a vkCmd* call: written unless QUEUE_SUBMIT_WITH_COMMANDS is on (then the call's own stream names it).
  [[nodiscard]] VgpuGfxResult command_buffer(uint64_t handle);
  [[nodiscard]] VgpuGfxResult u32(uint32_t value);
  [[nodiscard]] VgpuGfxResult u64(uint64_t value);
  [[nodiscard]] VgpuGfxResult handle(uint64_t value) { return u64(value); }   // (a float member: u32 of its IEEE-754 bit pattern)
  // Optional pointer: the presence value; the pointed-to data follows when present.
  [[nodiscard]] VgpuGfxResult optional(bool present);
  // A string (`present` false: NULL, length 0).
  [[nodiscard]] VgpuGfxResult string(StringView text, bool present = true);
  [[nodiscard]] VgpuGfxResult string_array(ArrayView<const StringView> strings);
  [[nodiscard]] VgpuGfxResult bytes(ConstByteView data);
  // An extension structure of a pNext chain: begin it with its sType, write its members (and nested chain), end it; end_chain() writes the
  // terminating 0.
  [[nodiscard]] VgpuGfxResult begin_extension(uint32_t s_type);
  [[nodiscard]] VgpuGfxResult end_extension();
  [[nodiscard]] VgpuGfxResult end_chain() { return u32(0); }
  [[nodiscard]] VgpuGfxResult finish();
  ConstByteView packet() const { return packet_.view(); }
  bool recording() const { return command_ && command_->recording; }

 private:
  [[nodiscard]] VgpuGfxResult be32(uint32_t value);
  [[nodiscard]] VgpuGfxResult ok() const { return command_ ? VgpuGfxResult::Ok : VgpuGfxResult::Incomplete; }
  static constexpr uint32_t kMaxDepth = 8;
  ByteBuffer packet_;
  const wire::gfx_vk::Command* command_ = nullptr;
  uint32_t features_ = 0;
  uint32_t seqno_ = 1;
  uint32_t extension_at_[kMaxDepth] = {};
  uint32_t depth_ = 0;
  bool handle_seen_ = false;
  bool failed_ = false;
};

}  // namespace hardware::virtio_gpu
