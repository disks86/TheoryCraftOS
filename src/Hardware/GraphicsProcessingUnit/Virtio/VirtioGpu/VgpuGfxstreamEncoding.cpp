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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuGfxstreamEncoding.hpp"

namespace hardware::virtio_gpu {

namespace gl = wire::gfx_gl;
namespace vk = wire::gfx_vk;

namespace {

struct ApiTable {
  uint32_t base, count;
  const gl::Command* commands;
};
constexpr ApiTable kTables[3] = {
    {gl::kRenderControlBase, gl::kRenderControlCount, gl::kRenderControl},
    {gl::kGles1Base, gl::kGles1Count, gl::kGles1},
    {gl::kGles2Base, gl::kGles2Count, gl::kGles2},
};

uint32_t le32_at(ConstByteView b, uint64_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}

}  // namespace

const gl::Command* vgpu_gfx_gl_command(VgpuGfxApi api, uint32_t opcode) {
  const ApiTable& t = kTables[static_cast<uint32_t>(api)];
  const uint32_t index = opcode - t.base;   // wraps for opcodes below the base
  if (index >= t.count) return nullptr;
  return &t.commands[index];
}

bool vgpu_gfx_gl_api_of(uint32_t opcode, VgpuGfxApi* api) {
  for (uint32_t i = 0; i < 3; ++i) {
    if (opcode - kTables[i].base < kTables[i].count) {
      *api = static_cast<VgpuGfxApi>(i);
      return true;
    }
  }
  return false;
}

const vk::Command* vgpu_gfx_vk_command(uint32_t opcode) {
  uint32_t low = 0, high = vk::kCommandCount;
  while (low < high) {   // the table is sorted by opcode
    const uint32_t mid = low + (high - low) / 2;
    const uint32_t value = vk::kCommands[mid].opcode;
    if (value == opcode) return &vk::kCommands[mid];
    if (value < opcode) low = mid + 1;
    else high = mid;
  }
  return nullptr;
}

uint32_t vgpu_gfx_reverse_bits(uint32_t value) {
  value = ((value >> 1) & 0x55555555u) | ((value & 0x55555555u) << 1);
  value = ((value >> 2) & 0x33333333u) | ((value & 0x33333333u) << 2);
  value = ((value >> 4) & 0x0f0f0f0fu) | ((value & 0x0f0f0f0fu) << 4);
  return __builtin_bswap32(value);
}

uint32_t vgpu_gfx_checksum_version(StringView extensions) {
  const StringView prefix(gl::kChecksumExtension);
  // The extension names are separated by spaces; the number runs to the next space.
  uint64_t at = 0;
  while (at < extensions.size()) {
    uint64_t end = at;
    while (end < extensions.size() && extensions[end] != ' ') ++end;
    const StringView name = extensions.substr(at, end - at);
    if (name.size() > prefix.size() && name.starts_with(prefix)) {
      uint32_t version = 0;
      bool digits = true;
      for (uint64_t i = prefix.size(); i < name.size(); ++i) {
        const uint32_t d = static_cast<uint32_t>(name[i] - '0');
        digits &= d < 10;
        if (digits && version < 1000000) version = version * 10 + d;
      }
      if (digits) return version < VgpuGfxChecksum::kMaxVersion ? version : VgpuGfxChecksum::kMaxVersion;
    }
    at = end + 1;
  }
  return 0;
}

// ---------------------------------------------------------------- checksum

bool VgpuGfxChecksum::set_version(uint32_t version) {
  if (version > kMaxVersion) [[unlikely]] return false;
  version_ = version;
  packets_ = 0;
  replies_ = 0;
  return true;
}

bool VgpuGfxChecksum::append(ByteBuffer& out, uint32_t packet_bytes) {
  if (version_ == 0) return true;
  if (!out.put32(vgpu_gfx_reverse_bits(packet_bytes)) || !out.put32(packets_)) [[unlikely]] return false;
  ++packets_;
  return true;
}

bool VgpuGfxChecksum::check_reply(ConstByteView reply) {
  if (version_ == 0) return true;
  if (reply.size() < gl::kChecksumV1Bytes || reply.size() - gl::kChecksumV1Bytes > UINT32_MAX) [[unlikely]] return false;
  const uint64_t at = reply.size() - gl::kChecksumV1Bytes;
  const bool ok = le32_at(reply, at) == vgpu_gfx_reverse_bits(static_cast<uint32_t>(at)) && le32_at(reply, at + 4) == replies_;
  ++replies_;   // the host counts the reply it wrote whatever the guest made of it
  return ok;
}

// ---------------------------------------------------------------- GL encoder

VgpuGfxResult VgpuGfxGlEncoder::begin(VgpuGfxApi api, uint32_t opcode) {
  packet_.clear();
  command_ = nullptr;
  param_ = 0;
  reply_buffers_ = return_bytes_ = reply_bytes_ = 0;
  failed_ = false;
  const gl::Command* command = vgpu_gfx_gl_command(api, opcode);
  if (!command) [[unlikely]] return VgpuGfxResult::UnknownCommand;
  if ((command->flags & gl::kFlagUnsupported) != 0) [[unlikely]] return VgpuGfxResult::Unsupported;
  if (!packet_.put32(opcode) || !packet_.put32(0)) [[unlikely]] return VgpuGfxResult::OutOfMemory;
  command_ = command;
  return_bytes_ = command->return_bytes;
  return VgpuGfxResult::Ok;
}

VgpuGfxResult VgpuGfxGlEncoder::next(char* kind) {
  if (!command_ || failed_) [[unlikely]] return VgpuGfxResult::Incomplete;
  const char c = command_->signature[param_];
  if (c == '\0') [[unlikely]] {
    failed_ = true;
    return VgpuGfxResult::WrongParameter;
  }
  *kind = c;
  return VgpuGfxResult::Ok;
}

bool VgpuGfxGlEncoder::count_reply(uint32_t bytes) {
  if (bytes > UINT32_MAX - reply_buffers_) [[unlikely]] return false;
  reply_buffers_ += bytes;
  return true;
}

VgpuGfxResult VgpuGfxGlEncoder::scalar(uint64_t value) {
  char kind = 0;
  VgpuGfxResult r = next(&kind);
  if (r != VgpuGfxResult::Ok) [[unlikely]] return r;
  const uint32_t size = static_cast<uint32_t>(kind - '0');
  if ((size != 1 && size != 2 && size != 4 && size != 8) || (size < 8 && (value >> (size * 8)) != 0 &&
                                                              (value >> (size * 8)) != (UINT64_MAX >> (size * 8)))) [[unlikely]] {
    failed_ = true;   // another kind of parameter, or a value that does not fit (a sign-extended negative value does)
    return VgpuGfxResult::WrongParameter;
  }
  for (uint32_t i = 0; i < size; ++i) {
    if (!packet_.put8(static_cast<uint8_t>(value >> (8 * i)))) [[unlikely]] return VgpuGfxResult::OutOfMemory;
  }
  ++param_;
  return VgpuGfxResult::Ok;
}

VgpuGfxResult VgpuGfxGlEncoder::in(ConstByteView bytes) {
  char kind = 0;
  VgpuGfxResult r = next(&kind);
  if (r != VgpuGfxResult::Ok) [[unlikely]] return r;
  const bool inout = kind == 'b' || kind == 'B';
  if (kind != 'i' && kind != 'I' && !inout) [[unlikely]] {
    failed_ = true;
    return VgpuGfxResult::WrongParameter;
  }
  if (bytes.size() > UINT32_MAX - 4 || packet_.size() + 4 + bytes.size() > UINT32_MAX) [[unlikely]] return VgpuGfxResult::TooLarge;
  if (inout && !count_reply(static_cast<uint32_t>(bytes.size()))) [[unlikely]] return VgpuGfxResult::TooLarge;
  if (!packet_.put32(static_cast<uint32_t>(bytes.size())) || !packet_.append(bytes)) [[unlikely]] return VgpuGfxResult::OutOfMemory;
  ++param_;
  return VgpuGfxResult::Ok;
}

VgpuGfxResult VgpuGfxGlEncoder::null_pointer() {
  char kind = 0;
  VgpuGfxResult r = next(&kind);
  if (r != VgpuGfxResult::Ok) [[unlikely]] return r;
  if (kind != 'I' && kind != 'O' && kind != 'B') [[unlikely]] {   // only nullAllowed pointers
    failed_ = true;
    return VgpuGfxResult::WrongParameter;
  }
  if (!packet_.put32(0)) [[unlikely]] return VgpuGfxResult::OutOfMemory;
  ++param_;
  return VgpuGfxResult::Ok;
}

VgpuGfxResult VgpuGfxGlEncoder::out(uint32_t bytes) {
  char kind = 0;
  VgpuGfxResult r = next(&kind);
  if (r != VgpuGfxResult::Ok) [[unlikely]] return r;
  if (kind != 'o' && kind != 'O') [[unlikely]] {
    failed_ = true;
    return VgpuGfxResult::WrongParameter;
  }
  if (!count_reply(bytes)) [[unlikely]] return VgpuGfxResult::TooLarge;
  if (!packet_.put32(bytes)) [[unlikely]] return VgpuGfxResult::OutOfMemory;
  ++param_;
  return VgpuGfxResult::Ok;
}

VgpuGfxResult VgpuGfxGlEncoder::dma(uint64_t address) {
  char kind = 0;
  VgpuGfxResult r = next(&kind);
  if (r != VgpuGfxResult::Ok) [[unlikely]] return r;
  if (kind != 'D' && kind != 'd') [[unlikely]] {
    failed_ = true;
    return VgpuGfxResult::WrongParameter;
  }
  if (!packet_.put32(static_cast<uint32_t>(address)) || !packet_.put32(static_cast<uint32_t>(address >> 32))) [[unlikely]]
    return VgpuGfxResult::OutOfMemory;
  ++param_;
  return VgpuGfxResult::Ok;
}

VgpuGfxResult VgpuGfxGlEncoder::finish(VgpuGfxChecksum& checksum) {
  if (!command_ || failed_ || command_->signature[param_] != '\0') [[unlikely]] return VgpuGfxResult::Incomplete;
  const uint64_t body = packet_.size();
  const uint64_t total = body + checksum.bytes();
  if (total > UINT32_MAX) [[unlikely]] return VgpuGfxResult::TooLarge;
  if (!packet_.patch32(gl::kSizeOffset, static_cast<uint32_t>(total))) [[unlikely]] return VgpuGfxResult::OutOfMemory;
  if (!checksum.append(packet_, static_cast<uint32_t>(body))) [[unlikely]] return VgpuGfxResult::OutOfMemory;
  // The reply: buffers, the return value, the checksum; none at all for a command with neither.
  const bool replies = reply_buffers_ != 0 || return_bytes_ != 0 || [&] {
    for (const char* s = command_->signature; *s; ++s)
      if (*s == 'o' || *s == 'O' || *s == 'b' || *s == 'B') return true;
    return false;
  }();
  reply_bytes_ = replies ? reply_buffers_ + return_bytes_ + checksum.bytes() : 0;
  failed_ = true;   // finished: no more parameters
  param_ = 0;
  return VgpuGfxResult::Ok;
}

VgpuGfxResult VgpuGfxGlReply::parse(const VgpuGfxGlEncoder& encoder, VgpuGfxChecksum& checksum, ConstByteView reply) {
  buffers_ = ConstByteView();
  value_ = 0;
  if (reply.size() != encoder.reply_bytes() || reply.empty()) [[unlikely]] return VgpuGfxResult::BadReply;
  if (!checksum.check_reply(reply)) [[unlikely]] return VgpuGfxResult::BadReply;
  buffers_ = reply.first(encoder.reply_buffers());
  for (uint32_t i = 0; i < encoder.return_bytes(); ++i) value_ |= uint64_t{reply[encoder.reply_buffers() + i]} << (8 * i);
  return VgpuGfxResult::Ok;
}

// ---------------------------------------------------------------- Vulkan encoder

VgpuGfxResult VgpuGfxVkEncoder::begin(uint32_t opcode) {
  packet_.clear();
  command_ = nullptr;
  depth_ = 0;
  handle_seen_ = false;
  failed_ = false;
  const vk::Command* command = vgpu_gfx_vk_command(opcode);
  if (!command) [[unlikely]] return VgpuGfxResult::UnknownCommand;
  if (!packet_.put32(opcode) || !packet_.put32(0)) [[unlikely]] return VgpuGfxResult::OutOfMemory;
  if ((features_ & wire::asg::kFeatureQueueSubmitWithCommands) != 0 && !command->recording) {
    if (!packet_.put32(seqno_)) [[unlikely]] return VgpuGfxResult::OutOfMemory;
  }
  command_ = command;
  return VgpuGfxResult::Ok;
}

VgpuGfxResult VgpuGfxVkEncoder::command_buffer(uint64_t handle) {
  if (!command_ || failed_) [[unlikely]] return VgpuGfxResult::Incomplete;
  // Only a recording call's first parameter.
  if (!command_->recording || handle_seen_ || packet_.size() != 8) [[unlikely]] {
    failed_ = true;
    return VgpuGfxResult::WrongParameter;
  }
  handle_seen_ = true;
  if ((features_ & wire::asg::kFeatureQueueSubmitWithCommands) != 0) return VgpuGfxResult::Ok;
  return u64(handle);
}

VgpuGfxResult VgpuGfxVkEncoder::u32(uint32_t value) {
  if (!command_ || failed_) [[unlikely]] return VgpuGfxResult::Incomplete;
  if (command_->recording && !handle_seen_) [[unlikely]] {   // a recording call starts with its command buffer
    failed_ = true;
    return VgpuGfxResult::WrongParameter;
  }
  return packet_.put32(value) ? VgpuGfxResult::Ok : VgpuGfxResult::OutOfMemory;
}

VgpuGfxResult VgpuGfxVkEncoder::u64(uint64_t value) {
  VgpuGfxResult r = u32(static_cast<uint32_t>(value));
  if (r != VgpuGfxResult::Ok) [[unlikely]] return r;
  return packet_.put32(static_cast<uint32_t>(value >> 32)) ? VgpuGfxResult::Ok : VgpuGfxResult::OutOfMemory;
}

VgpuGfxResult VgpuGfxVkEncoder::be32(uint32_t value) { return u32(__builtin_bswap32(value)); }

VgpuGfxResult VgpuGfxVkEncoder::optional(bool present) {
  // 64-bit big-endian: 0 for NULL, non-zero otherwise (the value itself is not used by the host; 1 is written).
  VgpuGfxResult r = be32(0);
  if (r != VgpuGfxResult::Ok) [[unlikely]] return r;
  return be32(present ? 1 : 0);
}

VgpuGfxResult VgpuGfxVkEncoder::string(StringView text, bool present) {
  if (!present) return be32(0);
  if (text.size() > UINT32_MAX - 8) [[unlikely]] return VgpuGfxResult::TooLarge;
  VgpuGfxResult r = be32(static_cast<uint32_t>(text.size()));
  if (r != VgpuGfxResult::Ok) [[unlikely]] return r;
  return packet_.append(text.bytes()) ? VgpuGfxResult::Ok : VgpuGfxResult::OutOfMemory;
}

VgpuGfxResult VgpuGfxVkEncoder::string_array(ArrayView<const StringView> strings) {
  if (strings.size() > UINT32_MAX) [[unlikely]] return VgpuGfxResult::TooLarge;
  VgpuGfxResult r = be32(static_cast<uint32_t>(strings.size()));
  for (const StringView& s : strings) {
    if (r != VgpuGfxResult::Ok) [[unlikely]] return r;
    r = string(s);
  }
  return r;
}

VgpuGfxResult VgpuGfxVkEncoder::bytes(ConstByteView data) {
  if (!command_ || failed_) [[unlikely]] return VgpuGfxResult::Incomplete;
  if (command_->recording && !handle_seen_) [[unlikely]] {
    failed_ = true;
    return VgpuGfxResult::WrongParameter;
  }
  return packet_.append(data) ? VgpuGfxResult::Ok : VgpuGfxResult::OutOfMemory;
}

VgpuGfxResult VgpuGfxVkEncoder::begin_extension(uint32_t s_type) {
  if (depth_ >= kMaxDepth) [[unlikely]] return VgpuGfxResult::TooLarge;
  const uint64_t at = packet_.size();
  VgpuGfxResult r = be32(0);   // the size, patched by end_extension()
  if (r != VgpuGfxResult::Ok) [[unlikely]] return r;
  if (at > UINT32_MAX) [[unlikely]] return VgpuGfxResult::TooLarge;
  extension_at_[depth_++] = static_cast<uint32_t>(at);
  return u32(s_type);
}

VgpuGfxResult VgpuGfxVkEncoder::end_extension() {
  if (!command_ || failed_ || depth_ == 0) [[unlikely]] return VgpuGfxResult::Incomplete;
  const uint32_t at = extension_at_[--depth_];
  // The size of the extension structure's encoding: everything after the size word (its sType and members, its own chain included).
  const uint64_t size = packet_.size() - at - 4;
  if (size > UINT32_MAX) [[unlikely]] return VgpuGfxResult::TooLarge;
  return packet_.patch32(at, __builtin_bswap32(static_cast<uint32_t>(size))) ? VgpuGfxResult::Ok : VgpuGfxResult::OutOfMemory;
}

VgpuGfxResult VgpuGfxVkEncoder::finish() {
  if (!command_ || failed_ || depth_ != 0 || (command_->recording && !handle_seen_)) [[unlikely]] return VgpuGfxResult::Incomplete;
  if (packet_.size() > UINT32_MAX) [[unlikely]] return VgpuGfxResult::TooLarge;
  if (!packet_.patch32(wire::asg::VkPacket::kSize, static_cast<uint32_t>(packet_.size()))) [[unlikely]] return VgpuGfxResult::OutOfMemory;
  if ((features_ & wire::asg::kFeatureQueueSubmitWithCommands) != 0 && !command_->recording) ++seqno_;
  failed_ = true;
  return VgpuGfxResult::Ok;
}

}  // namespace hardware::virtio_gpu
