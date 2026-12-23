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

// A descriptor built aside before it is committed to GPU-visible memory: every writer of the unit fills one of these and copies it out only when
// every field was accepted, so a refusal leaves the destination as it was. Internal to the unit.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_valhall_jm::state::detail {

template <uint32_t Bytes>
struct Scratch {
  uint8_t bytes[Bytes] = {};
  ByteView view() { return ByteView(bytes, Bytes); }
  ConstByteView const_view() const { return ConstByteView(bytes, Bytes); }
  // A field at its absolute position in the record.
  bool put(const desc::DescriptorField& field, uint64_t value) { return pack::put(view(), field, value); }
  // A field of an embedded structure that starts at `byte_offset` inside the record.
  bool put_at(uint32_t byte_offset, const desc::DescriptorField& field, uint64_t value) {
    return byte_offset <= Bytes && pack::put(view().subview(byte_offset, Bytes - byte_offset), field, value);
  }
  bool commit(ByteView out) const { return out.size() >= Bytes && out.first(Bytes).copy_from(const_view()); }
};

constexpr uint64_t next_power_of_two64(uint64_t value) { return value <= 1 ? 1 : uint64_t{1} << (64 - __builtin_clzll(value - 1)); }
constexpr uint32_t log2_floor(uint64_t value) { return 63 - static_cast<uint32_t>(__builtin_clzll(value)); }
// ceil(log2(value)) for value >= 1; 0 for 0 and 1.
constexpr uint32_t log2_ceil(uint64_t value) { return value <= 1 ? 0 : log2_floor(value - 1) + 1; }
constexpr bool is_power_of_two(uint64_t value) { return value != 0 && (value & (value - 1)) == 0; }

}  // namespace hardware::mali_valhall_jm::state::detail
