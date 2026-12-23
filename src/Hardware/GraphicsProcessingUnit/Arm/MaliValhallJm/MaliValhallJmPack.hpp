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

// Writing and reading the generated descriptor fields (MaliValhallJmDescriptors.hpp) in a record held in memory: the CPU-side half of every job
// descriptor, shader descriptor and framebuffer descriptor of the v9 format (docs/Hardware/Arm/MaliValhallJm.Descriptors.md).
//
//   uint8_t header[desc::JobHeader::kBytes] = {};
//   bool ok = pack::put(ByteView(header), desc::JobHeader::kType, desc::JobType::kWriteValue);
//   ok &= pack::put(ByteView(header), desc::JobHeader::kIndex, 1);
//   if (!ok) [[unlikely]] return false;               // a value that does not fit its field, or a record too short for it
//
// A field is stored little-endian at its absolute bit position (bit N is bit N % 8 of byte N / 8, which is the same as bit N % 32 of the 32-bit
// word N / 32). put() checks the storage rule first (MinusOne: the value is at least 1; Shift: the low bits are zero; Log2: a power of two), then that
// the stored value fits the width, then that the record holds the field; it writes nothing when any check fails.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDescriptors.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_valhall_jm::pack {

// The value as the field stores it, or empty when the storage rule refuses it or it does not fit the width.
[[nodiscard]] Optional<uint64_t> encode(const desc::DescriptorField& field, uint64_t value);
// The inverse: what a stored value means.
uint64_t decode(const desc::DescriptorField& field, uint64_t stored);

// Writes `value` into `record`. False (nothing written): the value does not fit, or the field lies beyond the record.
[[nodiscard]] bool put(ByteView record, const desc::DescriptorField& field, uint64_t value);
// Writes the bits of a field as they are (the storage rule is not applied): for fields that are themselves a packed word.
[[nodiscard]] bool put_raw(ByteView record, const desc::DescriptorField& field, uint64_t stored);
// The stored bits of a field, or empty when the field lies beyond the record.
Optional<uint64_t> get_raw(ConstByteView record, const desc::DescriptorField& field);
// The value of a field (the storage rule undone), or empty when the field lies beyond the record.
Optional<uint64_t> get(ConstByteView record, const desc::DescriptorField& field);

// A whole little-endian word, for records whose layout the code computes (a 64-bit pointer at a byte offset).
[[nodiscard]] bool put_u32(ByteView record, uint64_t offset, uint32_t value);
[[nodiscard]] bool put_u64(ByteView record, uint64_t offset, uint64_t value);
Optional<uint32_t> get_u32(ConstByteView record, uint64_t offset);
Optional<uint64_t> get_u64(ConstByteView record, uint64_t offset);

}  // namespace hardware::mali_valhall_jm::pack
