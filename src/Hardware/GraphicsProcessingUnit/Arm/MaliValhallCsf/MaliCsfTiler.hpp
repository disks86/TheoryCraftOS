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

// The tiler state of a render pass on the Mali CSF GPUs (docs/Hardware/Arm/MaliValhallCsf.md 10.10, 11; MaliValhallJm.md 11.9; the Descriptors
// companion's Tiler Context and Tiler Heap): the hierarchy mask, and the tiler heap and tiler context descriptors of one frame.
//
// Hierarchy mask (CSF 11, after Mesa): level i of the 13 bits bins 16 << i pixels square. On v12+ the mask is 0 (the hardware chooses) when the bin
// pointers of every level the GPU has fit the budget (the heap's chunk size - 64). Otherwise: the spread mask for TILER_FEATURES max levels L < 8
// ({0, 0x80, 0x82, 0xA2, 0xAA, 0xEA, 0xEE, 0xFE}[L], L = 8) or (1 << L) - 1; shifted left by n - L when the bins needed to cover the frame at the
// finest level take n > L significant bits; levels whose bins are smaller than the effective tile size cleared; then the finest remaining levels
// cleared one by one until the bin-pointer array (bins of the enabled levels summed, rounded up to a multiple of 8, times 8 bytes before v12 and 16
// from v12) fits the budget.
//
// Unit decisions (the document leaves them open; recorded in the status file): the v12+ "fits" test uses the unshifted, untrimmed mask of all the
// GPU's levels; the rounding to a multiple of 8 is of the sum (MaliValhallJm.md 11.9 step 3), not of each level; a frame that does not fit even with
// only the coarsest level left is refused (OutOfMemory) rather than given an empty mask.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kHierarchyLevels = 13;
inline constexpr uint32_t kTilerChunkHeaderBytes = 64;   // 10.10
inline constexpr uint32_t kMaxFramebufferDimension = 65536;   // FB Width / FB Height: 16 bits, minus 1

// Bytes of the bin-pointer array for `mask` on a `width` x `height` frame (8 per bin before v12, 16 from v12; 0 for an empty mask).
uint64_t bin_pointer_bytes(uint32_t arch, uint32_t mask, uint32_t width, uint32_t height);

// The hierarchy mask (see above). `max_levels`: TILER_FEATURES[11:8] (1..13); `tile_pixels`: the effective tile size in pixels (a power of two, 256
// for 16 x 16); `budget`: the chunk size - 64. InvalidArgument for a bad size, level count or tile size; OutOfMemory when no mask fits.
[[nodiscard]] Status hierarchy_mask(uint32_t arch, uint32_t max_levels, uint32_t width, uint32_t height, uint32_t tile_pixels, uint64_t budget,
                                    uint32_t* mask);

// One frame's tiler state.
struct TilerFrame {
  uint32_t width = 0, height = 0;
  uint32_t layers = 1;                 // 1..256
  int32_t layer_offset = 0;            // v10..v13
  uint32_t tile_pixels = 256;          // the effective tile size (v12+ field; also the hierarchy mask's finest level)
  uint32_t sample_pattern = 0;         // enum Sample Pattern
  bool first_provoking_vertex = true;
  uint32_t max_levels = 8;             // TILER_FEATURES[11:8] (GpuInfo::tiler_max_levels())
  // The heap (10.10): the first chunk and the chunk size (MaliCsfDevice::create_heap).
  uint64_t first_chunk_va = 0;
  uint32_t chunk_size = 0;
  uint64_t geometry_buffer_va = 0;     // 4 KiB aligned; 0: none
  uint32_t geometry_buffer_bytes = 0;  // a multiple of 4 KiB (0: the descriptor's default)
};

struct TilerEncoded {
  uint64_t heap_va = 0, context_va = 0;
  uint32_t hierarchy_mask = 0;
};

// Writes the Tiler Heap (size = chunk size, base = the first chunk, bottom = base + 64, top = base + chunk size) and the Tiler Context (zeroed private
// state) into `arena`. InvalidArgument for a bad frame, OutOfMemory when the arena is full or no hierarchy mask fits.
[[nodiscard]] Status encode_tiler(uint32_t arch, const TilerFrame& frame, DescriptorArena& arena, TilerEncoded* out);

}  // namespace hardware::mali_csf
