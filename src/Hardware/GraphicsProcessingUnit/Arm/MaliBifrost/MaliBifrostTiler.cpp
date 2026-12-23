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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostTiler.hpp"

namespace hardware::mali_bifrost {

namespace {

constexpr uint32_t bit_length(uint64_t v) { return v ? 64u - static_cast<uint32_t>(__builtin_clzll(v)) : 0u; }
constexpr uint64_t divide_up(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
// Step 1: the starting masks of parts with fewer than eight levels.
constexpr uint32_t kSmallMasks[8] = {0x00, 0x80, 0x82, 0xA2, 0xAA, 0xEA, 0xEE, 0xFE};
constexpr uint32_t kFieldMask = (1u << kHierarchyMaskBits) - 1;

}  // namespace

uint64_t hierarchy_bins_bytes(uint32_t mask, uint32_t width, uint32_t height) {
  uint64_t x = divide_up(width, kBinLevel0Pixels), y = divide_up(height, kBinLevel0Pixels);
  uint64_t bins = 0;
  for (uint32_t level = 0; level < kBinLevelsCounted; ++level) {
    bins += ((mask >> level) & 1) ? x * y : 0;
    x = divide_up(x, 2);
    y = divide_up(y, 2);
  }
  return ((bins + 7) & ~uint64_t{7}) * 8;
}

HierarchyChoice choose_hierarchy(uint32_t levels, uint32_t width, uint32_t height, uint64_t heap_bytes, uint32_t tile_width, uint32_t tile_height) {
  // Step 1.
  uint32_t mask = 0;
  if (levels < 8) {
    mask = kSmallMasks[levels];
    levels = 8;
  } else {
    mask = levels >= 32 ? 0xFFFFFFFFu : (1u << levels) - 1;
  }
  // Step 2: the coarsest enabled level covers the whole framebuffer.
  const uint32_t largest = width > height ? width : height;
  const uint32_t last = bit_length(divide_up(largest, kBinLevel0Pixels));
  if (last > levels) mask = last - levels >= 32 ? 0 : mask << (last - levels);
  mask &= kFieldMask;
  // Step 3: no level whose bins are smaller than the tile.
  const uint32_t tile = tile_width > tile_height ? tile_width : tile_height;
  for (uint32_t level = 0; tile != 0 && level < kHierarchyMaskBits; ++level)
    if ((uint64_t{kBinLevel0Pixels} << level) < tile) mask &= ~(1u << level);
  // Step 4 and 5: drop the finest levels while the bins pointers do not fit the heap, keeping at least one level.
  HierarchyChoice choice;
  for (;;) {
    choice.bins_bytes = hierarchy_bins_bytes(mask, width, height);
    if (choice.bins_bytes < heap_bytes) {
      choice.fits = mask != 0;
      break;
    }
    const uint32_t remaining = static_cast<uint32_t>(__builtin_popcount(mask));
    if (remaining <= 1) break;
    mask &= mask - 1;   // (the lowest remaining level)
  }
  choice.mask = mask;
  return choice;
}

bool write_tiler_heap(ByteView descriptor, uint64_t heap_va, uint64_t heap_bytes) {
  namespace th = desc::common::tiler_heap;
  if (descriptor.size() < th::kSize) [[unlikely]] return false;
  if (heap_va == 0 || heap_bytes == 0 || (heap_va & (kTilerHeapAlignment - 1)) != 0 || (heap_bytes & (kTilerHeapAlignment - 1)) != 0) [[unlikely]]
    return false;
  if (heap_bytes > UINT32_MAX || heap_va > UINT64_MAX - heap_bytes) [[unlikely]] return false;
  uint8_t staging[th::kSize] = {};
  ByteView out(staging, th::kSize);
  const bool ok = desc::pack(out, th::kSizeField, heap_bytes) && desc::pack(out, th::kBase, heap_va) && desc::pack(out, th::kBottom, heap_va) &&
                  desc::pack(out, th::kTop, heap_va + heap_bytes);
  if (!ok) [[unlikely]] return false;
  return descriptor.first(th::kSize).copy_from(ConstByteView(staging, th::kSize));
}

bool write_tiler_context(ByteView descriptor, const TilerContextFields& fields) {
  namespace tc = desc::common::tiler_context;
  if (descriptor.size() < tc::kSize) [[unlikely]] return false;
  if (fields.sample_pattern > desc::common::sample_pattern::kD3D16xGrid) [[unlikely]] return false;
  if (fields.hierarchy_mask == 0 || (fields.heap_descriptor & (desc::common::tiler_heap::kAlign - 1)) != 0 || fields.heap_descriptor == 0) [[unlikely]]
    return false;
  uint8_t staging[tc::kSize] = {};
  ByteView out(staging, tc::kSize);
  const bool ok = desc::pack(out, tc::kHierarchyMask, fields.hierarchy_mask) && desc::pack(out, tc::kSamplePattern, fields.sample_pattern) &&
                  desc::pack(out, tc::kFBWidth, fields.width) && desc::pack(out, tc::kFBHeight, fields.height) &&
                  desc::pack(out, tc::kHeap, fields.heap_descriptor);
  if (!ok) [[unlikely]] return false;
  return descriptor.first(tc::kSize).copy_from(ConstByteView(staging, tc::kSize));
}

}  // namespace hardware::mali_bifrost
