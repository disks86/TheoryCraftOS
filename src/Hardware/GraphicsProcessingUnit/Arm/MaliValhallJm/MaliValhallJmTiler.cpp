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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmTiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmScratch.hpp"

namespace hardware::mali_valhall_jm::state {

namespace {

constexpr uint64_t kPageBytes = 4096;
constexpr uint32_t kMaxExtent = 65536;   // 16-bit fields stored minus one
constexpr uint32_t kHierarchyMaskBits = (1u << kHierarchyLevels) - 1;
// 11.9 step 1: the masks for 1..7 levels (index = levels); the top bit is always bit 7.
constexpr uint32_t kFewLevelMasks[8] = {0, 0x80, 0x82, 0xA2, 0xAA, 0xEA, 0xEE, 0xFE};

constexpr uint32_t div_round_up(uint32_t value, uint32_t by) { return value / by + (value % by != 0); }

}  // namespace

StateError write_tiler_heap(ByteView out, uint64_t base, uint64_t size) {
  if (out.size() < desc::TilerHeap::kBytes) [[unlikely]] return StateError::NoSpace;
  if (base == 0 || size == 0) [[unlikely]] return StateError::BadArguments;
  if ((base & (kPageBytes - 1)) != 0) [[unlikely]] return StateError::Misaligned;
  if (size > 0xFFFFF000ull) [[unlikely]] return StateError::Overflow;   // the 32-bit Size once rounded up to 4 KiB
  const uint64_t rounded = (size + kPageBytes - 1) & ~(kPageBytes - 1);
  if (base > ~uint64_t{0} - rounded) [[unlikely]] return StateError::Overflow;
  detail::Scratch<desc::TilerHeap::kBytes> s;
  bool ok = s.put(desc::TilerHeap::kType, desc::DescriptorType::kBuffer);
  ok &= s.put(desc::TilerHeap::kBufferType, desc::BufferType::kTilerHeap);
  ok &= s.put(desc::TilerHeap::kChunkSize, desc::ChunkSize::kN2MiB);
  ok &= s.put(desc::TilerHeap::kPartitioning, desc::ChunkPartition::kDynamic);
  ok &= s.put(desc::TilerHeap::kSize, rounded);
  ok &= s.put(desc::TilerHeap::kBase, base);
  ok &= s.put(desc::TilerHeap::kBottom, base);
  ok &= s.put(desc::TilerHeap::kTop, base + rounded);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

Optional<uint64_t> bin_pointer_bytes(uint32_t mask, uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || width > kMaxExtent || height > kMaxExtent) [[unlikely]] return {};
  uint32_t bins_x = div_round_up(width, kBinPixels), bins_y = div_round_up(height, kBinPixels);
  uint64_t bins = 0;
  for (uint32_t level = 0; level < kHierarchyLevels; ++level) {
    // (at most 4096 x 4096 bins per level and 13 levels: no overflow)
    bins += ((mask >> level) & 1u) * uint64_t{bins_x} * bins_y;
    bins_x = div_round_up(bins_x, 2);
    bins_y = div_round_up(bins_y, 2);
  }
  return ((bins + 7) & ~uint64_t{7}) * 8;
}

Optional<uint32_t> hierarchy_mask(uint32_t max_levels, uint32_t width, uint32_t height, uint64_t heap_bytes) {
  if (max_levels == 0 || width == 0 || height == 0 || width > kMaxExtent || height > kMaxExtent) [[unlikely]] return {};
  uint32_t levels = max_levels > kHierarchyLevels ? kHierarchyLevels : max_levels;
  uint32_t mask = 0;
  if (levels < 8) {
    mask = kFewLevelMasks[levels];
    levels = 8;
  } else {
    mask = (1u << levels) - 1;
  }
  // Step 2: n = significant bits of ceil(max(width, height) / 16).
  const uint32_t extent = width > height ? width : height;
  const uint32_t tiles = div_round_up(extent, kBinPixels);
  const uint32_t needed = 32 - static_cast<uint32_t>(__builtin_clz(tiles));
  if (needed > levels) mask <<= needed - levels;
  mask &= kHierarchyMaskBits;
  // Step 4: drop the finest levels until the bin pointers fit below the heap.
  for (uint32_t k = 1; mask != 0; ++k) {
    const Optional<uint64_t> bytes = bin_pointer_bytes(mask, width, height);
    if (!bytes) [[unlikely]] return {};
    if (*bytes < heap_bytes) return mask;
    if (k > kHierarchyLevels) break;
    mask &= ~((1u << k) - 1);
  }
  return {};
}

Optional<uint32_t> sample_pattern_for(uint32_t samples) {
  switch (samples) {
    case 1: return uint32_t{desc::SamplePattern::kSingleSampled};
    case 4: return uint32_t{desc::SamplePattern::kRotated4xGrid};
    case 8: return uint32_t{desc::SamplePattern::kD3d8xGrid};
    case 16: return uint32_t{desc::SamplePattern::kD3d16xGrid};
    default: return {};
  }
}

StateError write_tiler_context(ByteView out, const TilerContextDesc& context) {
  if (out.size() < desc::TilerContext::kBytes) [[unlikely]] return StateError::NoSpace;
  if (context.heap == 0 || context.hierarchy_mask == 0 || (context.hierarchy_mask & ~kHierarchyMaskBits) != 0) [[unlikely]] {
    return StateError::BadArguments;
  }
  if ((context.heap & (desc::TilerHeap::kAlign - 1)) != 0) [[unlikely]] return StateError::Misaligned;
  if (context.width == 0 || context.height == 0 || context.width > kMaxExtent || context.height > kMaxExtent) [[unlikely]] {
    return StateError::BadArguments;
  }
  if (context.layers == 0 || context.layers > kMaxLayers || context.layer_offset < -256 || context.layer_offset > 255) [[unlikely]] {
    return StateError::BadArguments;
  }
  const Optional<uint32_t> pattern = sample_pattern_for(context.samples);
  if (!pattern) [[unlikely]] return StateError::BadArguments;
  detail::Scratch<desc::TilerContext::kBytes> s;
  bool ok = s.put(desc::TilerContext::kPolygonList, context.polygon_list);
  ok &= s.put(desc::TilerContext::kHierarchyMask, context.hierarchy_mask);
  ok &= s.put(desc::TilerContext::kSamplePattern, *pattern);
  ok &= s.put(desc::TilerContext::kFirstProvokingVertex, context.first_provoking_vertex ? 1 : 0);
  ok &= s.put(desc::TilerContext::kFbWidth, context.width);
  ok &= s.put(desc::TilerContext::kFbHeight, context.height);
  ok &= s.put(desc::TilerContext::kLayerCount, context.layers);
  // Layer Offset is a 9-bit two's-complement field.
  ok &= s.put(desc::TilerContext::kLayerOffset, static_cast<uint32_t>(context.layer_offset) & 0x1FFu);
  ok &= s.put(desc::TilerContext::kHeap, context.heap);
  // Weights and the hardware state stay zero (11.9: "zero it").
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

}  // namespace hardware::mali_valhall_jm::state
