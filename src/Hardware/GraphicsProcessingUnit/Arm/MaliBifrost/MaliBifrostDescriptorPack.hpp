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

// Packing values into the descriptors of MaliBifrostDescriptors.hpp and reading them back (docs/Hardware/Arm/MaliBifrost.Descriptors.md "Conventions").
//
//   ByteView job = ...;                                            // at least desc::common::job_header::kSize bytes
//   if (!desc::pack(job, desc::common::job_header::kType, desc::common::job_type::kNull)) ...
//   uint64_t status = 0;
//   if (!desc::unpack(job, desc::common::job_header::kExceptionStatus, &status)) ...
//
// A field holds the encoded value (value - 1, value >> n, log2, the shift/odd form); pack() encodes and refuses a value the encoding cannot hold (too wide,
// not aligned, not a power of two, 0 where the field stores value - 1) or a view too short for the field, and then writes nothing. Words are little-endian.
// A signed field takes the two's-complement bits of its width (pass int32_t values as uint32_t).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptors.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_bifrost::desc {

// The stored form of `value`; false if the field's encoding and width cannot hold it.
[[nodiscard]] bool encode(const DescField& field, uint64_t value, uint64_t* stored);
// The value a stored form stands for; false for a stored form that names none (a padded form with shift above 31 is still decoded).
[[nodiscard]] bool decode(const DescField& field, uint64_t stored, uint64_t* value);

// The raw bits [bit, bit + width) of a descriptor, width 1 to 64. False when the view is too short.
[[nodiscard]] bool read_bits(ConstByteView descriptor, uint32_t bit, uint32_t width, uint64_t* out);
[[nodiscard]] bool write_bits(ByteView descriptor, uint32_t bit, uint32_t width, uint64_t value);

[[nodiscard]] bool pack(ByteView descriptor, const DescField& field, uint64_t value);
[[nodiscard]] bool unpack(ConstByteView descriptor, const DescField& field, uint64_t* value);

// The shift/odd form (2 * odd + 1) << shift of `value` (8 bits: shift in [4:0], odd in [7:5]); false for 0 or a value of another form.
[[nodiscard]] bool encode_padded(uint64_t value, uint32_t* stored);
constexpr uint64_t decode_padded(uint32_t stored) { return uint64_t{2 * ((stored >> 5) & 7) + 1} << (stored & 31); }

}  // namespace hardware::mali_bifrost::desc
