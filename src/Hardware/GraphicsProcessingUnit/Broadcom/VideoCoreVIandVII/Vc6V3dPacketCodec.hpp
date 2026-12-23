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

// The checked encoder, the decoder and the control-list validator over the generated tables of Vc6V3dPackets.hpp (the encoding rules of
// docs/Hardware/Broadcom/VideoCoreVIandVII.Packets.md).
//
// Values are given as the document names them, not as stored: a `minus_one` field takes the real count (1920, stored as 1919), an address the full
// 32-bit GPU address (aligned to what its field and the fields under its word need), a float or f187 the IEEE-754 single's bit pattern (the AArch64
// kernel has no floating-point registers), fixed point the raw scaled integer, int fields a two's complement value in the uint64. Fields not given
// are zero, sub-ids get their fixed value, and an enumerated field whose enumeration has no 0 on the version must be given.
//
// What the encoder writes the validator accepts, and the validator rejects every packet the encoder cannot produce: an opcode that has no packet on
// the version or in that kind of list, a truncated packet, a sub-id that matches no layout, a value outside its enumeration (or only on the other
// version), bits that belong to no field, and the 7.1 tile ratio rule (log2 tile width equals log2 tile height or that plus one).
//
// V3D 3.3 and 4.1 have no layouts in the document (section 19): every call returns UnsupportedVersion for them.
#pragma once
#include <stdint.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPackets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc6_v3d::cl {

enum class CodecError : uint8_t {
  None,
  UnsupportedVersion,   // not 4.2 or 7.1
  NoSuchLayout,
  WrongVersion,         // the layout does not exist on this version
  NoSuchField,
  DuplicateField,
  FixedField,           // a sub-id given with another value than its fixed one
  OutOfRange,           // does not fit the field (a minus-one field given 0)
  Misaligned,           // an address with low bits set that its field cannot hold
  NotInEnumeration,     // not a value of the field's enumeration on this version
  MissingField,         // an enumerated field without a 0 value was not given
  TileRatio,            // 7.1: log2 tile width must be log2 tile height or that plus one
  ShortBuffer,          // the output has no room for the packet
  Truncated,            // a packet runs past the end of the list
  UnknownOpcode,        // no packet with this opcode on this version
  WrongList,            // a binning-only packet in a rendering list or the reverse
  BadSubId,             // no layout of the opcode matches the packet's fixed fields
  ReservedBits,         // bits that belong to no field are set
};
const char* codec_error_name(CodecError error);

struct FieldValue {
  uint8_t field;
  uint64_t value;
};

// kVersion42 for 4.2 up to 7.0, kVersion71 from 7.1, 0 below 4.2 (version = major * 10 + minor).
uint8_t version_mask(uint32_t version);
// The layout's length in bytes (opcode included); 0 for an unknown id.
uint32_t layout_bytes(uint16_t layout);

// Encodes `layout` into the first layout_bytes(layout) bytes of `out`. Nothing is written on failure.
[[nodiscard]] CodecError encode(uint32_t version, uint16_t layout, ArrayView<const FieldValue> values, ByteView out);
// The field's value as the encoder takes it (minus-one fields + 1, addresses shifted back, ints sign-extended, f187 as a single's pattern).
// False for an unknown layout or field or a view shorter than the layout.
[[nodiscard]] bool field_value(uint16_t layout, ConstByteView bytes, uint8_t field, uint64_t* out);
// Checks one structure or packet already identified as `layout` (fixed fields, enumerations, reserved bits, the tile ratio).
[[nodiscard]] CodecError check_layout(uint32_t version, uint16_t layout, ConstByteView bytes);

struct Decoded {
  uint16_t layout = 0;
  uint32_t bytes = 0;
};
// Identifies and checks the packet at the start of `bytes` for a list of kind `list` (Binning or Rendering; Either accepts both).
[[nodiscard]] CodecError decode(uint32_t version, ListKind list, ConstByteView bytes, Decoded* out);

struct ListCheck {
  CodecError error = CodecError::None;
  uint64_t offset = 0;      // of the packet that failed
  uint32_t packets = 0;     // packets accepted before it
};
// The inline data that follows a packet and belongs to it: the 16-bit Output Data Specs after Transform Feedback Specs (2 bytes per spec); 0 for
// every other packet.
inline constexpr uint32_t kOutputDataSpecBytes = 2;
uint32_t trailing_bytes(uint16_t layout, ConstByteView packet);

// Walks a whole control list (packets back to back to its end, each with its trailing data checked; branches are not followed).
ListCheck check_control_list(uint32_t version, ListKind list, ConstByteView bytes);

// Appends packets to a buffer. The first failure sticks: later emits do nothing, error() says why and failed_layout() which packet.
class Writer {
 public:
  Writer(uint32_t version, ByteView out) : version_(version), out_(out) {}
  bool emit(uint16_t layout, ArrayView<const FieldValue> values);
  bool emit(uint16_t layout, std::initializer_list<FieldValue> values) {
    return emit(layout, ArrayView<const FieldValue>(values.begin(), values.size()));
  }
  bool emit(uint16_t layout) { return emit(layout, ArrayView<const FieldValue>()); }
  // Raw bytes (a structure already encoded elsewhere is not appended this way; this is for padding and tests).
  bool append(ConstByteView bytes);
  bool ok() const { return error_ == CodecError::None; }
  CodecError error() const { return error_; }
  uint16_t failed_layout() const { return failed_layout_; }
  uint64_t size() const { return used_; }
  uint64_t room() const { return out_.size() - used_; }
  ConstByteView written() const { return ConstByteView(out_.data(), used_); }
  uint32_t version() const { return version_; }

 private:
  uint32_t version_;
  ByteView out_;
  uint64_t used_ = 0;
  CodecError error_ = CodecError::None;
  uint16_t failed_layout_ = 0;
};

}  // namespace hardware::vc6_v3d::cl
