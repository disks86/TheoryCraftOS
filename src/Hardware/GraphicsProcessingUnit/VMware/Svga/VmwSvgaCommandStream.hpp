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

// The SVGA command language as a byte stream (Svga.md 10.1): sizes of commands, a validator for whole streams, and a writer.
//
// A stream is 32-bit little-endian words with no padding. A first word below SVGA_CMD_MAX (47) is a 2D command: the id, a fixed body, then a variable
// part defined by the command. Anything else is a 3D command: SVGA3dCmdHeader {id, size} and `size` bytes. The size of every command is known here
// (the error recovery of 10.3 must skip exactly the failing command, Svga.md 16): the fixed bodies come from the generated tables, the variable parts
// are DEFINE_CURSOR's two masks, DEFINE_ALPHA_CURSOR's pixels, ESCAPE's payload and REMAP_GMR2's page list.
//
// The validator is what the unit runs over every stream before the device sees it: a command the unit did not mean to send (an unknown or retired id, a
// 3D body below its fixed size, a body above 256 KiB, a command above 32 KiB in a command buffer, a size that is not a multiple of 4) stops it.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

enum class StreamError : uint8_t {
  None,
  Truncated,        // the command runs past the end of the stream
  UnknownCommand,   // an id that is not a defined command (or a retired one: DEAD, RESERVED, INVALID_CMD)
  BadSize,          // a size that is not a multiple of 4, a 3D size below the fixed body, an escape payload that is not whole dwords
  TooLarge,         // a 3D body above SVGA_CMD_MAX_DATASIZE (256 KiB), or a command above SVGA_CB_MAX_COMMAND_SIZE (32 KiB) in a command buffer
};
const char* stream_error_name(StreamError error);

inline constexpr uint32_t kMaxCommandDataBytes = 256 * 1024;    // SVGA_CMD_MAX_DATASIZE
inline constexpr uint32_t kMaxCommandInBufferBytes = 32 * 1024;  // SVGA_CB_MAX_COMMAND_SIZE

// The byte size of the command at the start of `stream` (whole command: id or header included). `in_command_buffer` applies the 32 KiB limit.
[[nodiscard]] StreamError command_size(ConstByteView stream, bool in_command_buffer, uint32_t* bytes);

// Every command of `stream` in turn. On an error, `error_offset` (if given) is the byte offset of the failing command.
[[nodiscard]] StreamError check_stream(ConstByteView stream, bool in_command_buffer, uint64_t* error_offset = nullptr);

// Commands written into a buffer. A command that does not fit leaves the writer failed (ok() false) and writes nothing of it.
class VmwSvgaCommandWriter {
 public:
  explicit VmwSvgaCommandWriter(ByteView out) : out_(out) {}

  bool ok() const { return !failed_; }
  uint64_t size() const { return used_; }
  ConstByteView written() const { return ConstByteView(out_.data(), used_); }

  // A 2D command: the id and its body words, then `trailing` (whole dwords).
  bool command_2d(uint32_t id, ArrayView<const uint32_t> body, ConstByteView trailing = {});
  // A 3D command: the header {id, size of body + trailing}, the body words, then `trailing` (whole dwords).
  bool command_3d(uint32_t id, ArrayView<const uint32_t> body, ConstByteView trailing = {});

 private:
  bool room(uint64_t bytes);
  void put(uint32_t word);
  void put_bytes(ConstByteView bytes);
  ByteView out_;
  uint64_t used_ = 0;
  bool failed_ = false;
};

}  // namespace hardware::vmw_svga
