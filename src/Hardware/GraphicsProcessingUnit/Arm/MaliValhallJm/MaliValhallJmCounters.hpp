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

// Reading a performance-counter sample (docs/Hardware/Arm/MaliValhallJm.Counters.md, section 15.5 of MaliValhallJm.md): which counter sits where in
// a block, and where each block sits in the buffer a PERFCNT_SAMPLE writes. The names and positions are generated (MaliValhallJmCounterTables.hpp).
//
// Buffer order: the front-end block, the tiler block, one memory-system block per L2 slice, then one shader-core block per bit position
// 0 .. core ID range - 1 of SHADER_PRESENT, absent cores included as holes. Each block is 64 little-endian 32-bit counters.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmCounterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmModel.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_valhall_jm::counters {

// The documented counters of one block of a layout, ascending by index.
ArrayView<const CounterName> names(CounterLayout layout, Block block);
// The index of a named counter in its block; empty when the layout's block has no counter of that name.
Optional<uint32_t> find(CounterLayout layout, Block block, StringView name);
// The name of the counter at `index` of a block, or nullptr when the index holds no documented counter.
const char* name_at(CounterLayout layout, Block block, uint32_t index);

// The shape of a sample buffer: L2 slices (MEM_FEATURES[11:8] + 1) and the core ID range (highest bit of SHADER_PRESENT + 1).
struct SampleShape {
  uint32_t l2_slices = 0;
  uint32_t core_id_range = 0;
  uint64_t bytes() const { return (uint64_t{l2_slices} + core_id_range + 2) * kBlockBytes; }
};

// The byte offset of block `instance` of a kind (0 for the front end and the tiler; the slice for the memory system; the core bit position for a
// shader core). Empty when the instance does not exist in that shape.
Optional<uint64_t> block_offset(const SampleShape& shape, Block block, uint32_t instance);
// One counter of a sample; empty when the instance does not exist, the index is not below 64, or the sample is shorter than the shape.
Optional<uint32_t> read(ConstByteView sample, const SampleShape& shape, Block block, uint32_t instance, uint32_t index);
// A named counter summed over every present shader core (the set bits of `shader_present` below the core ID range), or over every L2 slice for the
// memory system; the front end and tiler have one instance. Empty: unknown name, or a sample shorter than the shape.
Optional<uint64_t> total(ConstByteView sample, const SampleShape& shape, CounterLayout layout, Block block, StringView name, uint64_t shader_present);

}  // namespace hardware::mali_valhall_jm::counters
