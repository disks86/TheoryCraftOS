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

// Access to one firmware structure in shared memory through the generated layouts (AgxFirmwareLayouts.hpp, Agx.Firmware.md 1 to 10).
//
// A structure is a byte view of exactly its size in the selected combination. Every access is checked against the field's table: a field
// that is absent in this combination, a scalar access to a composite field, an element index past the field, or a value wider than the
// field makes the view fail (sticky, like a ByteWriter): nothing is written, and ok() turns false. A builder writes all its fields and
// checks ok() once, so a layout mistake is an error instead of a write to the wrong offset. Fields that are optional per combination are
// tested with has() first.
//
// Values are little-endian (the firmware's and the CPU's byte order). Building writes use plain stores; fields the firmware writes
// concurrently (the `Atomic*` types) go through load32/store32/load64/store64, single naturally aligned accesses (Agx.Firmware.md layout
// rules).
#pragma once
#include <stdint.h>
#include "AgxFirmwareLayouts.hpp"
#include "AgxIdentity.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

// The column of Agx.Firmware.md for an accepted layout (8.1). Every layout select_firmware_layout() accepts has one.
constexpr fw::Combination combination_of(FirmwareLayout layout) {
  if (layout.version == FirmwareVersion::V12_3) return fw::Combination::G13_V12_3;
  if (layout.version == FirmwareVersion::V12_4) return fw::Combination::G14_V12_4;
  if (layout.gpu == GpuLayout::G13) return fw::Combination::G13_V13_5;
  return layout.gpu == GpuLayout::G14 ? fw::Combination::G14_V13_5 : fw::Combination::G14X_V13_5;
}

class AgxFwView {
 public:
  constexpr AgxFwView() = default;
  // A view of a structure with layout `layout` at the start of `memory` (which may be larger). Empty and failed when it does not fit.
  AgxFwView(ByteView memory, const fw::Layout& layout, fw::Combination combination) : combination_(combination) {
    if (!memory.try_subview(0, layout.bytes(combination), &memory_)) [[unlikely]] failed_ = true;
  }
  template <class S>
  static AgxFwView of(ByteView memory, fw::Combination combination) {
    return AgxFwView(memory, S::kLayout, combination);
  }

  bool ok() const { return !failed_; }
  ByteView bytes() const { return memory_; }
  fw::Combination combination() const { return combination_; }
  bool has(const fw::Field& field) const { return field.present(combination_); }

  // A scalar field (count 1) or element `index` of an array of scalars.
  void set(const fw::Field& field, uint64_t value) { set_element(field, 0, value); }
  void set_element(const fw::Field& field, uint32_t index, uint64_t value) {
    uint8_t* at = scalar(field, index);
    if (at == nullptr) [[unlikely]] return;
    if (field.element < 8 && (value >> (8 * field.element)) != 0) [[unlikely]] {
      failed_ = true;
      return;
    }
    for (uint32_t byte = 0; byte < field.element; ++byte) at[byte] = static_cast<uint8_t>(value >> (8 * byte));
  }
  // A signed value: two's complement in the field's width (it must be representable there).
  void set_signed(const fw::Field& field, int64_t value) { set_signed_element(field, 0, value); }
  void set_signed_element(const fw::Field& field, uint32_t index, int64_t value) {
    if (field.element == 0 || field.element > 8) [[unlikely]] {
      failed_ = true;
      return;
    }
    const uint32_t bits = 8u * field.element;
    if (bits < 64) {
      const int64_t low = -(int64_t{1} << (bits - 1)), high = (int64_t{1} << (bits - 1)) - 1;
      if (value < low || value > high) [[unlikely]] {
        failed_ = true;
        return;
      }
      set_element(field, index, static_cast<uint64_t>(value) & ((uint64_t{1} << bits) - 1));
      return;
    }
    set_element(field, index, static_cast<uint64_t>(value));
  }
  // An integer of either sign: a negative value is stored as two's complement, a positive one may use the whole unsigned range of the
  // field (the reference driver writes signed configuration values into u32 fields as their bit patterns).
  void set_integer(const fw::Field& field, int64_t value, uint32_t index = 0) {
    if (value < 0) {
      set_signed_element(field, index, value);
      return;
    }
    set_element(field, index, static_cast<uint64_t>(value));
  }
  uint64_t get(const fw::Field& field, uint32_t index = 0) {
    uint8_t* at = scalar(field, index);
    if (at == nullptr) [[unlikely]] return 0;
    uint64_t value = 0;
    for (uint32_t byte = 0; byte < field.element; ++byte) value |= uint64_t{at[byte]} << (8 * byte);
    return value;
  }
  // Raw bytes at the start of a field (a nested blob, a padding array, a copied table).
  void set_bytes(const fw::Field& field, ConstByteView data) {
    ByteView target = field_bytes(field);
    if (failed_ || !target.copy_from(data)) [[unlikely]] failed_ = true;
  }
  ByteView field_bytes(const fw::Field& field) {
    ByteView out;
    if (!has(field) || !memory_.try_subview(field.at(combination_), field.bytes(combination_), &out)) [[unlikely]] {
      failed_ = true;
      return {};
    }
    return out;
  }

  // The nested structure S of field `field` (element `index` of an array of S). A failed sub-view fails this view as well when it is
  // merged back with absorb().
  template <class S>
  AgxFwView sub(const fw::Field& field, uint32_t index = 0) {
    const uint32_t size = S::kLayout.bytes(combination_);
    ByteView out;
    if (failed_ || !has(field) || field.element != 0 || index >= field.elements(combination_) || uint64_t{index + 1} * size > field.bytes(combination_) ||
        !memory_.try_subview(field.at(combination_) + uint64_t{index} * size, size, &out)) [[unlikely]] {
      failed_ = true;
      AgxFwView bad;
      bad.failed_ = true;
      bad.combination_ = combination_;
      return bad;
    }
    return AgxFwView(out, S::kLayout, combination_);
  }
  void absorb(const AgxFwView& other) { failed_ = failed_ || other.failed_; }

  // Fields shared with a running firmware (Atomic*): single aligned accesses.
  void store32(const fw::Field& field, uint32_t value, uint32_t index = 0) {
    uint32_t* at = aligned<uint32_t>(field, index);
    if (at != nullptr) __atomic_store_n(at, value, __ATOMIC_RELEASE);
  }
  uint32_t load32(const fw::Field& field, uint32_t index = 0) {
    uint32_t* at = aligned<uint32_t>(field, index);
    return at != nullptr ? __atomic_load_n(at, __ATOMIC_ACQUIRE) : 0;
  }
  void store64(const fw::Field& field, uint64_t value, uint32_t index = 0) {
    uint64_t* at = aligned<uint64_t>(field, index);
    if (at != nullptr) __atomic_store_n(at, value, __ATOMIC_RELEASE);
  }
  uint64_t load64(const fw::Field& field, uint32_t index = 0) {
    uint64_t* at = aligned<uint64_t>(field, index);
    return at != nullptr ? __atomic_load_n(at, __ATOMIC_ACQUIRE) : 0;
  }

  // The GPU-visible offset of a field inside the structure (for pointers the firmware is given into it).
  uint32_t offset_of(const fw::Field& field) {
    if (!has(field)) [[unlikely]] {
      failed_ = true;
      return 0;
    }
    return field.at(combination_);
  }

 private:
  uint8_t* scalar(const fw::Field& field, uint32_t index) {
    ByteView out;
    if (failed_ || !has(field) || field.element == 0 || field.element > 8 || index >= field.elements(combination_) ||
        !memory_.try_subview(field.at(combination_) + uint64_t{index} * field.element, field.element, &out)) [[unlikely]] {
      failed_ = true;
      return nullptr;
    }
    return out.data();
  }
  // The one cast of this file: a field of exactly sizeof(T) whose address is a multiple of sizeof(T), inside the view.
  template <class T>
  T* aligned(const fw::Field& field, uint32_t index) {
    if (field.element != sizeof(T)) [[unlikely]] {
      failed_ = true;
      return nullptr;
    }
    uint8_t* at = scalar(field, index);
    if (at == nullptr || (reinterpret_cast<uintptr_t>(at) % sizeof(T)) != 0) [[unlikely]] {
      failed_ = true;
      return nullptr;
    }
    return reinterpret_cast<T*>(at);
  }

  ByteView memory_;
  fw::Combination combination_ = fw::Combination::G13_V12_3;
  bool failed_ = false;
};

}  // namespace hardware::agx
