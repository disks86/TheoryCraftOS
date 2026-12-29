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

// Packing and reading the in-memory descriptors of docs/Hardware/Arm/MaliValhallCsf.Descriptors.md through the generated tables
// (MaliCsfDescriptors.hpp), for the architecture of the GPU at hand, so that a field that moved between versions lands where that version
// wants it.
//
//   const desc::Layout* spd = find_layout("Shader Program", arch);   // once per device
//   DescriptorWriter w(*spd, arch, memory);                           // zeroes the descriptor and writes every default
//   w.set_enum("Stage", "Compute").set("Binary", code_va).set("Preload", preload);
//   if (!w.finish()) ...                                              // the first field that did not fit, and why: error(), error_field()
//
// A value is given as the API means it; the writer applies the companion's modifiers in their order (Align: a multiple of n, else
// Alignment; Shr: value >> n, the shifted-out bits must be zero, else Alignment; Minus: value - n, below n is Range; Log2: a power of two, else
// NotPowerOfTwo) and then checks that the stored value fits the field (Int fields as two's complement). The reader undoes them. Floats are
// passed as their IEEE-754 bit patterns: nothing here computes in floating point (the AArch64 kernel has no FP registers).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDescriptors.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

// The layout `name` on `arch`; null when that architecture has none.
const desc::Layout* find_layout(const char* name, uint32_t arch);
// The field `name` of `layout`; null when it has none.
const desc::Field* find_field(const desc::Layout& layout, const char* name);
// The value of `name` in the descriptor enum `enumeration` on `arch`; -1 when there is none.
int64_t descriptor_enum(const char* enumeration, const char* name, uint32_t arch);
// The bytes a descriptor of `layout` takes: its size, or (when the companion gives none) the end of its last field rounded up to a word.
uint32_t layout_bytes(const desc::Layout& layout);
// The alignment it needs (at least 4).
uint32_t layout_alignment(const desc::Layout& layout);
// Where section `section` of the aggregate `aggregate` starts on `arch` (the Framebuffer: Parameters at 0, then the padding); -1 if unknown.
int32_t aggregate_offset(const char* aggregate, const char* section, uint32_t arch);

enum class PackError : uint8_t {
  None,
  NoLayout,        // the writer was given no layout, or memory too small for it
  NoField,         // the layout has no field of that name (on this architecture)
  NoEnumValue,     // the field's enum has no value of that name
  Range,           // the stored value does not fit the field (or is below a Minus modifier)
  Alignment,       // not a multiple of the Align modifier, or bits lost by a Shr modifier
  NotPowerOfTwo,   // a Log2 field given zero or a value that is not a power of two
  WrongKind,       // set_bytes on a field that is not a nested structure, or that is not byte aligned
};
const char* pack_error_name(PackError error);

// The value stored for `value` in `field` (the modifiers applied and the range checked); None on success.
[[nodiscard]] PackError encode_field(const desc::Field& field, uint64_t value, uint64_t* stored);
// The value `stored` stands for (the modifiers undone; Int fields sign-extended to 64 bits).
uint64_t decode_field(const desc::Field& field, uint64_t stored);

// Raw bit access to little-endian descriptor memory: `bits` (1..64) bits at bit `shift`. False when they lie outside `memory`.
[[nodiscard]] bool insert_bits(ByteView memory, uint32_t shift, uint32_t bits, uint64_t value);
[[nodiscard]] bool extract_bits(ConstByteView memory, uint32_t shift, uint32_t bits, uint64_t* value);

class DescriptorWriter {
 public:
  // Zeroes layout_bytes(layout) bytes of `memory` and writes every field's default. A `memory` shorter than that makes every call fail
  // (NoLayout) and writes nothing.
  DescriptorWriter(const desc::Layout& layout, uint32_t arch, ByteView memory);
  // The same for a layout that may be missing (find_layout's result): null fails with NoLayout.
  DescriptorWriter(const desc::Layout* layout, uint32_t arch, ByteView memory);

  // Each call records the first failure and leaves the field unchanged; finish() tells whether every call succeeded.
  DescriptorWriter& set(const char* field, uint64_t value);
  DescriptorWriter& set_signed(const char* field, int64_t value) { return set(field, static_cast<uint64_t>(value)); }
  DescriptorWriter& set_bool(const char* field, bool value) { return set(field, value ? 1 : 0); }
  // An enum field by the name of its value ("Compute" for Stage).
  DescriptorWriter& set_enum(const char* field, const char* value);
  // A nested structure (Kind::Struct, byte aligned) from its packed bytes (at most the field's size; the rest of the field is zeroed).
  DescriptorWriter& set_bytes(const char* field, ConstByteView packed);

  [[nodiscard]] bool finish() const { return error_ == PackError::None; }
  PackError error() const { return error_; }
  const char* error_field() const { return error_field_; }
  ByteView memory() const { return memory_; }

 private:
  DescriptorWriter& fail(PackError error, const char* field) {
    if (error_ == PackError::None) {
      error_ = error;
      error_field_ = field;
    }
    return *this;
  }

  const desc::Layout* layout_ = nullptr;
  uint32_t arch_ = 0;
  ByteView memory_;
  PackError error_ = PackError::None;
  const char* error_field_ = "";
};

// Memory for descriptors and the data they point at: a host view of GPU memory and the GPU VA of its first byte, handed out front to back.
class DescriptorArena {
 public:
  DescriptorArena() = default;
  DescriptorArena(ByteView host, uint64_t gpu_va) : host_(host), va_(gpu_va) {}
  // `bytes` (zeroed) at an `alignment` (a power of two, at least 1) of the GPU VA. False when it does not fit (nothing is taken).
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, ByteView* host, uint64_t* va);
  void reset() { used_ = 0; }
  uint64_t used() const { return used_; }
  uint64_t capacity() const { return host_.size(); }
  uint64_t gpu_va() const { return va_; }
  ByteView host() const { return host_; }

 private:
  ByteView host_;
  uint64_t va_ = 0;
  uint64_t used_ = 0;
};

// Reads field `name` of a descriptor of `layout` from `memory` (modifiers undone). False when there is no such field or `memory` is too short.
[[nodiscard]] bool read_field(const desc::Layout& layout, ConstByteView memory, const char* name, uint64_t* value);

// Packs a layout of at most 8 bytes (the value of a staging register: Scissor, DCD Flags, Primitive Flags, Frame Size, ...) with `fill(writer)` and
// returns it as one little-endian value. False when the architecture has no such layout, it is larger than 8 bytes, or a field failed.
template <typename Fill>
[[nodiscard]] bool pack_value(const char* name, uint32_t arch, uint64_t* out, Fill&& fill) {
  *out = 0;
  const desc::Layout* layout = find_layout(name, arch);
  uint8_t bytes[8] = {};
  if (layout == nullptr || layout_bytes(*layout) > sizeof(bytes)) [[unlikely]] return false;
  DescriptorWriter writer(*layout, arch, ByteView(bytes));
  fill(writer);
  if (!writer.finish()) [[unlikely]] return false;
  uint64_t value = 0;
  for (uint32_t i = 0; i < sizeof(bytes); ++i) value |= uint64_t{bytes[i]} << (8 * i);
  *out = value;
  return true;
}

// Reads field `name` of a value packed by pack_value() (for tests and dumps). False when there is no such layout or field.
[[nodiscard]] bool read_value_field(const char* layout_name, uint32_t arch, uint64_t value, const char* field, uint64_t* out);

}  // namespace hardware::mali_csf
