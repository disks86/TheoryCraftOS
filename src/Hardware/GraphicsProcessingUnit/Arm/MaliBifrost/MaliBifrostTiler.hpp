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

// The tiler context and heap of a render pass (docs/Hardware/Arm/MaliBifrost.md section 11 "Tiler context and heap"): the hierarchy mask that selects
// the binning levels, the 32-byte Tiler Heap descriptor and the 192-byte Tiler Context every tiler, IDVS and fragment job of the pass points at.
//
//   const HierarchyChoice levels = choose_hierarchy(properties.tiler_max_levels, width, height, heap_bytes);
//   if (!write_tiler_heap(heap_descriptor, heap->gpu_va, heap->bytes)) ...
//   if (!write_tiler_context(context_descriptor, {levels.mask, pattern, width, height, heap_descriptor_va})) ...
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kBinLevel0Pixels = 16;      // level 0 bins are 16 x 16 pixels; each level doubles both sides
inline constexpr uint32_t kBinLevelsCounted = 12;     // the levels whose bins the bins-pointer size counts
inline constexpr uint32_t kHierarchyMaskBits = 13;    // the Tiler Context field
inline constexpr uint64_t kTilerHeapAlignment = 4096;

struct HierarchyChoice {
  uint32_t mask = 0;          // bit i: binning level i
  uint64_t bins_bytes = 0;    // the bins pointers of the enabled levels (multiple of 8 pointers of 8 bytes)
  bool fits = false;          // bins_bytes is smaller than the heap (false: only the coarsest level is left and it still does not fit)
};

// Steps 1 to 5. `levels`: TILER_FEATURES[11:8]. `tile_width`/`tile_height`: the tile size, 0 when none is given (Mesa's gallium driver gives none).
[[nodiscard]] HierarchyChoice choose_hierarchy(uint32_t levels, uint32_t width, uint32_t height, uint64_t heap_bytes, uint32_t tile_width = 0,
                                               uint32_t tile_height = 0);
// The bins pointer size of a mask for a framebuffer (step 4).
uint64_t hierarchy_bins_bytes(uint32_t mask, uint32_t width, uint32_t height);

// Tiler Heap: Size = the heap size (4 KiB multiple), Base = Bottom = the heap's start, Top = its end. False for a misaligned or empty heap, a size past
// 32 bits, or a short view (nothing is written then).
[[nodiscard]] bool write_tiler_heap(ByteView descriptor, uint64_t heap_va, uint64_t heap_bytes);

struct TilerContextFields {
  uint32_t hierarchy_mask = 0;
  uint32_t sample_pattern = 0;
  uint32_t width = 0, height = 0;   // the render pass in pixels (1 to 65536)
  uint64_t heap_descriptor = 0;     // the Tiler Heap descriptor's GPU address (64-byte aligned)
};
// The whole 192 bytes: Polygon List, Weights and State zero (the document: Mesa leaves them so and the hardware initialises the list itself).
[[nodiscard]] bool write_tiler_context(ByteView descriptor, const TilerContextFields& fields);

}  // namespace hardware::mali_bifrost
