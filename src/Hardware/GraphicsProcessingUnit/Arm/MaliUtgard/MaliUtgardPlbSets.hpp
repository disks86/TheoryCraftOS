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

// The per-frame tiling buffers of Mali Utgard (docs/Hardware/Arm/MaliUtgard.md 9.5 and 10.5): the PLB (max_blocks x 512 bytes, 4 KiB aligned for the
// DLBU), its pointer array (max_blocks words, 64-byte aligned, GX525 erratum 475814) and the tile heap (16 MiB growable, or 1 MiB fixed), in one to four
// sets used in turn so that the GP job of the next frame can run while the PP job reads the PLB of the previous one (Mesa rotates two).
//
//   MaliUtgardPlbSets sets;
//   if (!sets.create(device, *space, max_blocks(model, Soc::Generic), 2, HeapKind::Growable, kDefaultGrowableHeapBytes)) ...
//   PlbSet& set = sets.next();            // the caller has waited for the frame that used this set sets.count() frames ago
//   ... ARRAY_ADDRESS = set.pointer_array_va(), the PP streams over set.plb_va(), the GP job's heap from set.heap ...
//   sets.destroy();                       // no job may use them any more
//
// Not synchronized: one owner (a context) uses it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGp.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardTiling.hpp"

namespace hardware::mali_utgard {

inline constexpr uint64_t kDefaultGrowableHeapBytes = 16ull << 20;   // Mesa's heap buffer (10.5)
inline constexpr uint64_t kDefaultFixedHeapBytes = 1ull << 20;       // Mesa's fixed heap (10.5)
inline constexpr uint32_t kMaxPlbSets = 4;                           // Mesa: 1 to 4

enum class HeapKind : uint8_t { Growable, Fixed };

struct PlbSet {
  MaliUtgardBuffer tiling;   // the PLB at offset 0, then the pointer array at plb_bytes(max_blocks) (a multiple of 4 KiB, so page aligned)
  MaliUtgardHeap growable;   // HeapKind::Growable
  MaliUtgardBuffer fixed;    // HeapKind::Fixed
  uint32_t max_blocks = 0;

  uint32_t plb_va() const { return tiling.va; }
  uint32_t pointer_array_va() const { return tiling.va + static_cast<uint32_t>(plb_bytes(max_blocks)); }
  // The heap range of the GP job (10.2 words 4 and 5): with a growable heap the device replaces the end by the backed part (GpSubmit::heap).
  uint32_t heap_start() const { return growable.valid() ? growable.va() : fixed.va; }
  uint32_t heap_end() const { return growable.valid() ? growable.va() + growable.size() : fixed.va + static_cast<uint32_t>(fixed.view().size()); }
  MaliUtgardHeap* heap_for_submit() { return growable.valid() ? &growable : nullptr; }
};

class MaliUtgardPlbSets {
 public:
  MaliUtgardPlbSets() = default;
  ~MaliUtgardPlbSets() { destroy(); }
  MaliUtgardPlbSets(const MaliUtgardPlbSets&) = delete;
  MaliUtgardPlbSets& operator=(const MaliUtgardPlbSets&) = delete;

  // Makes `count` (1-4) sets in `space`: each tiling buffer with its pointer array written (word j = PLB + 512 j) and cleaned for the GPU, and a heap of
  // `heap_bytes` (growable: VA of that size with 32 KiB backed; fixed: a buffer of that size). False, with nothing left allocated, for a bad argument or
  // when memory ran out.
  [[nodiscard]] bool create(IMaliUtgardMemory& memory, MaliUtgardAddressSpace& space, uint32_t max_blocks, uint32_t count, HeapKind kind,
                            uint64_t heap_bytes);
  void destroy();

  bool valid() const { return count_ != 0; }
  uint32_t count() const { return count_; }
  uint32_t max_blocks() const { return max_blocks_; }
  // The set for the next frame, in turn.
  PlbSet& next();
  PlbSet& set(uint32_t index) { return sets_[index < count_ ? index : 0]; }

 private:
  IMaliUtgardMemory* memory_ = nullptr;
  PlbSet sets_[kMaxPlbSets];
  uint32_t count_ = 0, next_ = 0, max_blocks_ = 0;
};

}  // namespace hardware::mali_utgard
