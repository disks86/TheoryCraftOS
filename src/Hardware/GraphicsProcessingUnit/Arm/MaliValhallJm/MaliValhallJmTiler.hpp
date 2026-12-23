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

// The tiler heap and the tiler context of a v9 render pass (docs/Hardware/Arm/MaliValhallJm.md 11.9): the 32-byte Tiler Heap descriptor, the
// hierarchy mask chosen from TILER_FEATURES and the framebuffer size, the bin-pointer array it needs, and the 192-byte Tiler Context that every
// tiling job and the framebuffer point at.
//
//   const Optional<uint32_t> mask = state::hierarchy_mask(properties.tiler_max_levels, 1920, 1080, state::kDefaultTilerHeapBytes);
//   state::TilerContextDesc context;  context.heap = heap_descriptor_va;  context.width = 1920;  context.height = 1080;
//   context.hierarchy_mask = *mask;
//   if (state::write_tiler_context(view, context) != state::StateError::None) [[unlikely]] return false;
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmShaderState.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_valhall_jm::state {

inline constexpr uint64_t kTilerHeapChunkBytes = uint64_t{2} << 20;     // Chunk Size 2 MiB, the heap's growth step (9.5)
inline constexpr uint64_t kDefaultTilerHeapBytes = uint64_t{128} << 20; // Mesa's one shared heap per device
inline constexpr uint32_t kHierarchyLevels = 13;                        // the 13-bit Hierarchy Mask
inline constexpr uint32_t kBinPixels = 16;                              // the finest level: 16 x 16 pixels
inline constexpr uint32_t kMaxLayers = 256;                             // Layer Count: 8 bits, minus one

// --- Tiler Heap (32 bytes, 32-byte aligned): type Buffer, buffer type Tiler heap, chunk 2 MiB, dynamic partitioning, size rounded up to 4 KiB,
// base, bottom = base, top = base + size. Refused: a base that is 0 or not 4 KiB aligned, a size of 0 or one that does not fit the 32-bit field
// once rounded, a top above 64 bits.
[[nodiscard]] StateError write_tiler_heap(ByteView out, uint64_t base, uint64_t size);

// --- Hierarchy mask (11.9, Mesa's rule)
// The bin-pointer array bytes for `mask` on a `width` x `height` framebuffer: (sum over the enabled levels i of bins_x(i) x bins_y(i), rounded up
// to 8) x 8, with bins_x(0) = ceil(width / 16) and each level halving (rounding up). Empty for a zero extent.
Optional<uint64_t> bin_pointer_bytes(uint32_t mask, uint32_t width, uint32_t height);
// The mask for a GPU with `max_levels` (TILER_FEATURES[11:8]) on a `width` x `height` framebuffer: the fixed table for fewer than 8 levels, else
// the low `max_levels` bits; shifted up until the coarsest level covers the framebuffer; then the finest levels dropped while the bin-pointer
// array would not be below `heap_bytes`. Empty: no levels (0), a zero extent, or no mask that fits the heap.
Optional<uint32_t> hierarchy_mask(uint32_t max_levels, uint32_t width, uint32_t height, uint64_t heap_bytes);

// --- Sample patterns (11.8: Mesa's mapping of sample counts)
// 1 single, 4 rotated 4x, 8 D3D 8x, 16 D3D 16x. Empty for any other count (2x MSAA has no pattern on v9).
Optional<uint32_t> sample_pattern_for(uint32_t samples);

// --- Tiler Context (192 bytes, 64-byte aligned)
struct TilerContextDesc {
  uint64_t heap = 0;              // the Tiler Heap descriptor (32-byte aligned)
  uint64_t polygon_list = 0;      // optional; the bins live in the heap when 0 (as Mesa's v9 path leaves it)
  uint32_t hierarchy_mask = 0;    // hierarchy_mask(); at least one level
  uint32_t width = 0, height = 0; // framebuffer pixels, 1..65536
  uint32_t samples = 1;           // the framebuffer's sample count (its pattern goes to the context)
  bool first_provoking_vertex = true;
  uint32_t layers = 1;            // 1..256
  int32_t layer_offset = 0;       // -256..255 (9-bit signed)
};
// Writes the context with zero weights and the 64 bytes of hardware state zeroed. Refused: no heap or a misaligned one, a mask of 0 or above 13
// bits, a zero or oversized extent, a sample count without a pattern, a layer count or offset outside its field.
[[nodiscard]] StateError write_tiler_context(ByteView out, const TilerContextDesc& context);

}  // namespace hardware::mali_valhall_jm::state
