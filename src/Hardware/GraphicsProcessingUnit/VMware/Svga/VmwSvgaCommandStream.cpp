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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint32_t kRemapViaGmr = 1, kRemapPpn64 = 2, kRemapSinglePpn = 4;   // SVGA_REMAP_GMR2_* (Svga.Commands.md section 1)
constexpr uint32_t kGuestPtrBytes = layout::SVGAGuestPtr::kBytes;

// The 32-bit word at byte `offset` of `stream`, or false past its end.
bool word_at(ConstByteView stream, uint64_t offset, uint32_t* out) {
  if (offset > stream.size() || stream.size() - offset < 4) return false;
  ByteReader reader(stream.subview(offset, 4));
  *out = reader.le32();
  return true;
}

// The variable part of a 2D command, from its body (which starts at byte 4 of `stream`).
StreamError variable_2d(uint32_t id, ConstByteView stream, uint64_t* bytes) {
  *bytes = 0;
  uint32_t a = 0, b = 0, c = 0, d = 0;
  switch (id) {
    case cmd::kDefineCursor: {
      if (!word_at(stream, 4 + layout::SVGAFifoCmdDefineCursor::width, &a) || !word_at(stream, 4 + layout::SVGAFifoCmdDefineCursor::height, &b) ||
          !word_at(stream, 4 + layout::SVGAFifoCmdDefineCursor::andMaskDepth, &c) ||
          !word_at(stream, 4 + layout::SVGAFifoCmdDefineCursor::xorMaskDepth, &d)) [[unlikely]]
        return StreamError::Truncated;
      if (c == 0 || c > 32 || d == 0 || d > 32) [[unlikely]] return StreamError::BadSize;   // 1 or the framebuffer's bits per pixel
      // Each mask: height scanlines of ceil(width * depth / 32) dwords (12.5). 64-bit: width * 32 cannot wrap; height * line is checked.
      const uint64_t and_line = (uint64_t{a} * c + 31) / 32 * 4, xor_line = (uint64_t{a} * d + 31) / 32 * 4;
      uint64_t and_bytes = 0, xor_bytes = 0;
      if (__builtin_mul_overflow(and_line, uint64_t{b}, &and_bytes) || __builtin_mul_overflow(xor_line, uint64_t{b}, &xor_bytes)) [[unlikely]]
        return StreamError::TooLarge;
      *bytes = and_bytes + xor_bytes;   // (each below 2^37 * 2^32: no wrap)
      return StreamError::None;
    }
    case cmd::kDefineAlphaCursor:
      if (!word_at(stream, 4 + layout::SVGAFifoCmdDefineAlphaCursor::width, &a) ||
          !word_at(stream, 4 + layout::SVGAFifoCmdDefineAlphaCursor::height, &b)) [[unlikely]]
        return StreamError::Truncated;
      if (__builtin_mul_overflow(uint64_t{a} * b, uint64_t{4}, bytes)) [[unlikely]] return StreamError::TooLarge;   // (a * b < 2^64)
      return StreamError::None;
    case cmd::kEscape:
      if (!word_at(stream, 4 + layout::SVGAFifoCmdEscape::size, &a)) [[unlikely]] return StreamError::Truncated;
      if ((a & 3) != 0) [[unlikely]] return StreamError::BadSize;
      *bytes = a;
      return StreamError::None;
    case cmd::kRemapGmr2: {
      if (!word_at(stream, 4 + layout::SVGAFifoCmdRemapGMR2::flags, &a) || !word_at(stream, 4 + layout::SVGAFifoCmdRemapGMR2::numPages, &b)) [[unlikely]]
        return StreamError::Truncated;
      if ((a & ~(kRemapViaGmr | kRemapPpn64 | kRemapSinglePpn)) != 0 || ((a & kRemapViaGmr) && (a & kRemapSinglePpn))) [[unlikely]]
        return StreamError::BadSize;
      const uint64_t entry = (a & kRemapPpn64) ? 8 : 4;
      if (a & kRemapViaGmr) *bytes = kGuestPtrBytes;
      else if (a & kRemapSinglePpn) *bytes = entry;
      else *bytes = entry * b;
      return StreamError::None;
    }
    default:
      return StreamError::None;
  }
}
}  // namespace

const char* stream_error_name(StreamError error) {
  switch (error) {
    case StreamError::None: return "ok";
    case StreamError::Truncated: return "truncated command";
    case StreamError::UnknownCommand: return "unknown command";
    case StreamError::BadSize: return "bad command size";
    case StreamError::TooLarge: return "command too large";
  }
  return "unknown";
}

StreamError command_size(ConstByteView stream, bool in_command_buffer, uint32_t* bytes) {
  *bytes = 0;
  uint32_t id = 0;
  if (!word_at(stream, 0, &id)) [[unlikely]] return StreamError::Truncated;
  uint64_t total = 0;
  if (id < cmd::kMax2d) {
    const uint16_t body = cmd::kBody2dBytes[id];
    if (body == cmd::kNoBody2d || id == cmd::kInvalidCmd || id == cmd::kDead || id == cmd::kDead2) [[unlikely]] return StreamError::UnknownCommand;
    if (stream.size() < 4 + uint64_t{body}) [[unlikely]] return StreamError::Truncated;
    uint64_t variable = 0;
    const StreamError error = variable_2d(id, stream, &variable);
    if (error != StreamError::None) [[unlikely]] return error;
    if (variable > stream.size()) [[unlikely]] return StreamError::Truncated;   // (also keeps the sum below from wrapping)
    total = 4 + uint64_t{body} + variable;
  } else {
    if (id < cmd::k3dFirst || id > cmd::k3dLast || cmd::kBody3dBytes[id - cmd::k3dFirst] == cmd::kNoBody3d) [[unlikely]]
      return StreamError::UnknownCommand;
    uint32_t size = 0;
    if (!word_at(stream, 4, &size)) [[unlikely]] return StreamError::Truncated;
    if ((size & 3) != 0 || size < cmd::kBody3dBytes[id - cmd::k3dFirst]) [[unlikely]] return StreamError::BadSize;
    if (size > kMaxCommandDataBytes) [[unlikely]] return StreamError::TooLarge;
    total = 8 + uint64_t{size};
  }
  if (in_command_buffer && total > kMaxCommandInBufferBytes) [[unlikely]] return StreamError::TooLarge;
  if (total > stream.size()) [[unlikely]] return StreamError::Truncated;
  *bytes = static_cast<uint32_t>(total);
  return StreamError::None;
}

StreamError check_stream(ConstByteView stream, bool in_command_buffer, uint64_t* error_offset) {
  uint64_t at = 0;
  while (at < stream.size()) {
    uint32_t bytes = 0;
    const StreamError error = command_size(stream.subview(at), in_command_buffer, &bytes);
    if (error != StreamError::None) [[unlikely]] {
      if (error_offset) *error_offset = at;
      return error;
    }
    at += bytes;
  }
  if (error_offset) *error_offset = at;
  return StreamError::None;
}

bool VmwSvgaCommandWriter::room(uint64_t bytes) {
  if (failed_ || bytes > out_.size() - used_) [[unlikely]] {
    failed_ = true;
    return false;
  }
  return true;
}

void VmwSvgaCommandWriter::put(uint32_t word) {
  ByteWriter writer(out_.subview(used_, 4));
  writer.le32(word);
  used_ += 4;
}

void VmwSvgaCommandWriter::put_bytes(ConstByteView bytes) {
  (void)out_.subview(used_, bytes.size()).copy_from(bytes);
  used_ += bytes.size();
}

bool VmwSvgaCommandWriter::command_2d(uint32_t id, ArrayView<const uint32_t> body, ConstByteView trailing) {
  if ((trailing.size() & 3) != 0) [[unlikely]] {
    failed_ = true;
    return false;
  }
  if (!room(4 + body.size_bytes() + trailing.size())) [[unlikely]] return false;
  put(id);
  for (const uint32_t word : body) put(word);
  put_bytes(trailing);
  return true;
}

bool VmwSvgaCommandWriter::command_3d(uint32_t id, ArrayView<const uint32_t> body, ConstByteView trailing) {
  const uint64_t size = body.size_bytes() + trailing.size();
  if ((trailing.size() & 3) != 0 || size > kMaxCommandDataBytes) [[unlikely]] {
    failed_ = true;
    return false;
  }
  if (!room(8 + size)) [[unlikely]] return false;
  put(id);
  put(static_cast<uint32_t>(size));
  for (const uint32_t word : body) put(word);
  put_bytes(trailing);
  return true;
}

}  // namespace hardware::vmw_svga
