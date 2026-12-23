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

// Writing and reading the generated Gen9 command packets and state structures (IntelSklPackets.hpp, IntelSklStructures.hpp, from the
// Commands and Structures companions of docs/Hardware/Intel/Gen9Skylake.md):
//
//  - packet_set / packet_get: one field of a packet or structure, bounds-checked against the view and the field's width;
//  - group_field: a member of element n of a repeated group, as a plain field;
//  - begin_packet: the header (opcode bits and the DWord Length field) and a zeroed body in an IntelMemCommandWriter;
//  - IntelSklCommandWalker: splits a dword stream into commands by the DWord Length rule of each command, for one engine, and stops
//    at the first word it cannot place (unknown opcode, a command of another engine, a length below the minimum, a command running past
//    the end). It is what the tests use to check every stream the unit builds, and the base of the blitter parser (10.7).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

// Writes `value` into `f` of `packet`. False (nothing written) if the field lies outside the view or the value does not fit its width.
[[nodiscard]] bool packet_set(ArrayView<uint32_t> packet, packet::Field f, uint64_t value);
// Reads `f`; false if it lies outside the view.
[[nodiscard]] bool packet_get(ArrayView<const uint32_t> packet, packet::Field f, uint64_t* value);
// Member `member` of element `index` of `group`, as a field of the whole packet. False if the member does not fit in one element or the
// index is past a fixed count.
[[nodiscard]] bool group_field(packet::Group group, uint32_t index, packet::Field member, packet::Field* out);

// The command type of DW0 (bits 31:29) gives which DW0 bits identify a command: MI (0) bits 31:23, 2D (2) bits 31:22, 3D/media (3)
// bits 31:16. 0 for the reserved types.
constexpr uint32_t command_identity_mask(uint32_t dw0) {
  constexpr uint32_t kMasks[8] = {0xFF800000u, 0, 0xFFC00000u, 0xFFFF0000u, 0, 0, 0, 0};
  return kMasks[dw0 >> 29];
}

// The command DW0 names on `engine` (packet::kRender, kVideo or kBlitter); null if none. `other_engine` (optional) is set when the opcode
// is known but only on other engines.
const packet::CommandInfo* find_command(uint32_t dw0, uint8_t engine, bool* other_engine = nullptr);
// The total length in dwords that DW0 gives for `info`; 0 if the length field is below the bias rule's minimum (never: bias >= 1).
uint32_t command_dwords(const packet::CommandInfo& info, uint32_t dw0);

// Starts a packet of `dwords` total in `w`: the header bits, the DWord Length field (dwords - bias), the rest zero. `*packet` is the
// packet's view in the writer. BadArgument when the length cannot be encoded (too short, too long for the field, a fixed one-dword
// command asked for more); NoSpace when the writer is full.
[[nodiscard]] intel_mem::MemStatus begin_packet(intel_mem::IntelMemCommandWriter& w, uint32_t header, uint32_t length_bits, uint32_t bias,
                                                uint32_t dwords, ArrayView<uint32_t>* packet);
template <typename Command>
[[nodiscard]] intel_mem::MemStatus begin_packet(intel_mem::IntelMemCommandWriter& w, ArrayView<uint32_t>* packet,
                                                uint32_t dwords = Command::kDwords) {
  return begin_packet(w, Command::kHeader, Command::kLengthBits, Command::kBias, dwords, packet);
}

enum class WalkError : uint8_t {
  None,
  UnknownCommand,   // no command of the companion has these opcode bits
  WrongEngine,      // the command exists, but not on this engine
  Truncated,        // the length runs past the end of the stream
};

struct WalkedCommand {
  const packet::CommandInfo* info = nullptr;
  uint32_t offset = 0;   // dword offset of DW0 in the stream
  uint32_t dwords = 0;
};

class IntelSklCommandWalker {
 public:
  IntelSklCommandWalker(ArrayView<const uint32_t> stream, uint8_t engine) : stream_(stream), engine_(engine) {}

  // The next command; false at the end of the stream (error() None) or at a word it cannot place (error() and error_offset() say which).
  [[nodiscard]] bool next(WalkedCommand* out);
  WalkError error() const { return error_; }
  uint32_t error_offset() const { return error_offset_; }
  uint32_t offset() const { return offset_; }

 private:
  ArrayView<const uint32_t> stream_;
  uint8_t engine_;
  uint32_t offset_ = 0;
  WalkError error_ = WalkError::None;
  uint32_t error_offset_ = 0;
};

}  // namespace hardware::intel_skl
