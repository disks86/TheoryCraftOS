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

// Packing of the generated word layouts (PvrRogueCsb.hpp, docs/Hardware/Imagination/PowerVrRogue.ControlStream.md). Every setter checks that the
// value fits its field (width, the document's MAX_SIZE, an address's alignment and range) and returns false without writing anything otherwise, so
// a word is never silently truncated. A field may cross the boundary of two dwords (the 64-bit PDS data words).
#pragma once
#include <stdint.h>
#include <type_traits>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsb.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::pvr_rogue::csb {

// Rogue GPU virtual addresses are 40 bits wide (section 9).
inline constexpr uint32_t kGpuAddressBits = 40;

constexpr uint64_t field_mask(const Field& f) { return f.width >= 64 ? ~uint64_t{0} : (uint64_t{1} << f.width) - 1; }

// Whether a raw (already encoded) value fits: the field width and the document's maximum.
constexpr bool raw_fits(const Field& f, uint64_t value) {
  if (value > field_mask(f)) return false;
  return f.max == 0 || value <= f.max;
}

// Reads a field (tests, and checking a word already written).
inline uint64_t get(ArrayView<const uint32_t> words, const Field& f) {
  const uint32_t first = f.low / 32, offset = f.low % 32;
  uint64_t both = words[first];
  if (offset + f.width > 32) both |= uint64_t{words[first + 1]} << 32;
  return (both >> offset) & field_mask(f);
}

// Writes an encoded value; false (nothing written) when it does not fit or the field lies outside `words`.
[[nodiscard]] inline bool set_raw(ArrayView<uint32_t> words, const Field& f, uint64_t value) {
  if (!raw_fits(f, value)) [[unlikely]] return false;
  const uint32_t first = f.low / 32, offset = f.low % 32;
  const bool two = offset + f.width > 32;
  if (first + (two ? 2u : 1u) > words.size()) [[unlikely]] return false;
  const uint64_t mask = field_mask(f) << offset;
  uint64_t both = words[first] | (two ? uint64_t{words[first + 1]} << 32 : 0);
  both = (both & ~mask) | (value << offset);
  words[first] = static_cast<uint32_t>(both);
  if (two) words[first + 1] = static_cast<uint32_t>(both >> 32);
  return true;
}

// Unsigned, bool and enumeration fields.
[[nodiscard]] inline bool set(ArrayView<uint32_t> words, const Field& f, uint64_t value) {
  if (f.kind != FieldKind::Uint && f.kind != FieldKind::Bool && f.kind != FieldKind::Enum) [[unlikely]] return false;
  return set_raw(words, f, value);
}
template <class E>
  requires std::is_enum_v<E>
[[nodiscard]] inline bool set(ArrayView<uint32_t> words, const Field& f, E value) {
  if (f.kind != FieldKind::Enum) [[unlikely]] return false;
  return set_raw(words, f, static_cast<uint64_t>(value));
}
// Signed fields: two's complement in the field width.
[[nodiscard]] inline bool set_signed(ArrayView<uint32_t> words, const Field& f, int64_t value) {
  if (f.kind != FieldKind::Int || f.width == 0 || f.width > 63) [[unlikely]] return false;
  const int64_t limit = int64_t{1} << (f.width - 1);
  if (value < -limit || value >= limit) [[unlikely]] return false;
  return set_raw(words, f, static_cast<uint64_t>(value) & field_mask(f));
}

// Address fields. Address: the whole address >> shift must fit (the PDS-heap offsets of 32-bit fields). AddressLow: bits shift .. shift + width - 1
// of a 40-bit address whose high bits go in the paired AddressHigh field. AddressHigh: address bits 39:32. Every form checks the alignment that its
// shift implies (AddressHigh leaves it to its low half) and the 40-bit range.
[[nodiscard]] inline bool set_address(ArrayView<uint32_t> words, const Field& f, uint64_t address) {
  if (address >> kGpuAddressBits) [[unlikely]] return false;
  switch (f.kind) {
    case FieldKind::Address:
      if (f.shift < 64 && (address & ((uint64_t{1} << f.shift) - 1))) [[unlikely]] return false;
      return set_raw(words, f, address >> f.shift);
    case FieldKind::AddressLow:
      if (address & ((uint64_t{1} << f.shift) - 1)) [[unlikely]] return false;
      return set_raw(words, f, (address >> f.shift) & field_mask(f));
    case FieldKind::AddressHigh:
      return set_raw(words, f, address >> f.shift);
    default:
      return false;
  }
}

// Size fields with a UNIT_SIZE: the byte count rounded up to whole units.
constexpr uint64_t units_of(uint64_t bytes, uint32_t unit) { return bytes / unit + (bytes % unit != 0); }
[[nodiscard]] inline bool set_bytes(ArrayView<uint32_t> words, const Field& f, uint64_t bytes) {
  if (f.unit == 0 || f.kind != FieldKind::Uint) [[unlikely]] return false;
  return set_raw(words, f, units_of(bytes, f.unit));
}
// The size fields of the TA state words and the CR registers (STATE_PDS_SIZEINFO1 / 2, PDS_BGRND3_SIZEINFO, EVENT_PIXEL_PDS_INFO): their
// UNIT_SIZE counts 32-bit registers (dwords), not bytes as the document's notation says for every field; the VDM and CDM control-stream
// sizes count bytes (set_bytes). Mesa's reading (consulted, status file open gap "Size units of the TA state and CR registers"): it
// divides dword counts by these units and byte counts by the control-stream ones, which makes STATE_PDS_SIZEINFO2 usc_sharedsize (16
// registers) the same unit as VDMCTRL usc_common_size (64 bytes). Takes the byte count and rounds up to whole units.
[[nodiscard]] inline bool set_register_bytes(ArrayView<uint32_t> words, const Field& f, uint64_t bytes) {
  if (f.unit == 0 || f.kind != FieldKind::Uint) [[unlikely]] return false;
  return set_raw(words, f, units_of(bytes, f.unit * 4u));
}

// The field's fixed value (block headers).
[[nodiscard]] inline bool set_default(ArrayView<uint32_t> words, const Field& f) {
  if (!f.has_default) [[unlikely]] return false;
  return set_raw(words, f, f.default_value);
}

}  // namespace hardware::pvr_rogue::csb
