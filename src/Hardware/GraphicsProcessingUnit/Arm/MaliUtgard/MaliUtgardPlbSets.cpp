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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPlbSets.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardTiling.hpp"

namespace hardware::mali_utgard {

namespace {

// The pointer array as words in the tiling buffer. Safe: DMA memory is page aligned, the array starts at a multiple of 4 KiB into it, and any bit
// pattern is a valid uint32_t.
ArrayView<uint32_t> pointer_words(const MaliUtgardBuffer& tiling, uint32_t max_blocks) {
  const ByteView bytes = tiling.view().subview(plb_bytes(max_blocks), pointer_array_bytes(max_blocks));
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), max_blocks);
}

}  // namespace

bool MaliUtgardPlbSets::create(IMaliUtgardMemory& memory, MaliUtgardAddressSpace& space, uint32_t max_blocks, uint32_t count, HeapKind kind,
                               uint64_t heap_bytes) {
  destroy();
  if (count == 0 || count > kMaxPlbSets || max_blocks == 0 || max_blocks > 4096 || heap_bytes == 0) [[unlikely]] return false;
  memory_ = &memory;
  max_blocks_ = max_blocks;
  for (uint32_t i = 0; i < count; ++i) {
    PlbSet& set = sets_[i];
    set.max_blocks = max_blocks;
    count_ = i + 1;   // so destroy() gives back what this set got so far
    if (!memory.create_buffer(space, plb_bytes(max_blocks) + pointer_array_bytes(max_blocks), &set.tiling)) [[unlikely]] {
      destroy();
      return false;
    }
    if (!write_pointer_array(pointer_words(set.tiling, max_blocks), set.plb_va(), max_blocks)) [[unlikely]] {
      destroy();
      return false;
    }
    set.tiling.clean();
    const bool heap_ok = kind == HeapKind::Growable ? memory.create_heap(space, heap_bytes, &set.growable)
                                                    : memory.create_buffer(space, heap_bytes, &set.fixed);
    if (!heap_ok) [[unlikely]] {
      destroy();
      return false;
    }
  }
  next_ = 0;
  return true;
}

void MaliUtgardPlbSets::destroy() {
  for (uint32_t i = 0; i < count_; ++i) {
    PlbSet& set = sets_[i];
    if (set.growable.valid()) memory_->destroy_heap(set.growable);
    if (set.fixed.valid()) memory_->destroy_buffer(set.fixed);
    if (set.tiling.valid()) memory_->destroy_buffer(set.tiling);
    set.max_blocks = 0;
  }
  count_ = 0;
  next_ = 0;
  max_blocks_ = 0;
  memory_ = nullptr;
}

PlbSet& MaliUtgardPlbSets::next() {
  PlbSet& set = sets_[next_ < count_ ? next_ : 0];
  next_ = next_ + 1 >= count_ ? 0 : next_ + 1;
  return set;
}

}  // namespace hardware::mali_utgard
