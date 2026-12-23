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

// The polygon list and the tiler context (docs/Hardware/Arm/MaliMidgard.md 10.6; Descriptors companion "Tiler Context", "Tiler Weights"):
// the hierarchy mask and the header and body sizes of hierarchical parts (T600, T620, T760, T860, T880) and of flat-tiling parts (T720,
// T820, T830), the disabled form of a render pass without draws and the CPU initialisation of its polygon list, and the 40-byte tiler
// context with its zero weights. Pure functions.
//
// The tiler heap: the reference shares one 128 MiB growable heap between every context of the device, which forbids interleaving tiler work
// of different contexts between a tiler chain and its fragment job. This unit reserves the heap as a growable buffer (9.5) in each context's
// own address space instead (MaliMidgardAddressSpace::reserve_growable, kHeapBytes), so contexts never share it and the restriction does not
// arise; only touched 2 MiB chunks are backed, in either design.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPack.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_midgard::tiler {

inline constexpr uint64_t kHeapBytes = 128ull << 20;          // the reference's tiler heap, growable (10.6)
inline constexpr uint32_t kHierarchyDisabled = 0x1000;        // hierarchical parts
inline constexpr uint32_t kFlatDisabled = 0xFFF;              // flat parts ("user"/disabled form)
inline constexpr uint32_t kDisabledListBytes = 512;
inline constexpr uint32_t kDisabledAllocationBytes = 516;
inline constexpr uint32_t kFlatEmptyListWord = 0xA0000000;    // at byte 512 of an empty flat polygon list
inline constexpr uint32_t kContextWords = desc::TilerContext::kBytes / 4;   // 10
inline constexpr uint32_t kWeightWords = desc::TilerWeights::kBytes / 4;    // 8
inline constexpr uint32_t kMaxDimension = 1u << 16;            // frame sizes the descriptors can name

struct Plan {
  bool disabled = false;
  uint32_t hierarchy_mask = 0;
  uint32_t header_bytes = 0;          // the body offset
  uint32_t body_bytes = 0;
  uint32_t polygon_list_size = 0;     // what goes into Polygon List Size
  uint32_t allocation_bytes = 0;      // allocate this much for the polygon list (header + body; 516 when disabled)
};

// The plan of a render pass of `width` x `height` pixels (1 to 65536 each). `has_draws` false: the disabled form. `vertex_count`: the draws'
// vertex total (hierarchical mask heuristic; a pass with draws but no vertices gets mask 0). Empty for a zero or oversized frame.
[[nodiscard]] Optional<Plan> plan(bool hierarchical, uint32_t width, uint32_t height, bool has_draws, uint64_t vertex_count);
// The hierarchy mask of hierarchical tiling (10.6 step 2), for V >= 1.
uint32_t hierarchical_mask(uint32_t width, uint32_t height, uint64_t vertex_count);
// The flat-tiling mask: bin sizes from the frame size (10.6 flat step 1, 2).
uint32_t flat_mask(uint32_t width, uint32_t height);

// The tiler context words. `polygon_list`: the start of the allocation; `heap_start`/`heap_end`: the heap (ignored when disabled: both are
// then the polygon list). Addresses below 2^48, the polygon list 64-byte aligned.
[[nodiscard]] bool encode_context(Words words, const Plan& plan, uint64_t polygon_list, uint64_t heap_start, uint64_t heap_end);
// The eight weight words that follow the context in the FBD: written as zero (10.6).
[[nodiscard]] bool encode_weights(Words words);

// The CPU's initialisation of the polygon list of a disabled pass (10.6): 516 zero bytes; on flat parts 0xA0000000 at byte 512 as well.
// `list` must cover kDisabledAllocationBytes.
[[nodiscard]] bool initialize_empty_list(ArrayView<uint8_t> list, bool hierarchical);

}  // namespace hardware::mali_midgard::tiler
