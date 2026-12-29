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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfTiler.hpp"

namespace hardware::mali_csf {

namespace {

// The spread masks for fewer than 8 levels (index: the level count; the top bit is always bit 7).
constexpr uint32_t kSpreadMasks[8] = {0, 0x80, 0x82, 0xA2, 0xAA, 0xEA, 0xEE, 0xFE};
constexpr uint32_t kFinestBin = 16;   // pixels per side of a level-0 bin

constexpr uint32_t significant_bits(uint32_t v) { return v ? 32u - static_cast<uint32_t>(__builtin_clz(v)) : 0u; }

}  // namespace

uint64_t bin_pointer_bytes(uint32_t arch, uint32_t mask, uint32_t width, uint32_t height) {
  uint64_t bins = 0;
  uint32_t x = (width + kFinestBin - 1) / kFinestBin, y = (height + kFinestBin - 1) / kFinestBin;
  for (uint32_t level = 0; level < kHierarchyLevels; ++level) {
    bins += ((mask >> level) & 1u) ? uint64_t{x} * y : 0;
    x = (x + 1) / 2;
    y = (y + 1) / 2;
  }
  bins = (bins + 7) & ~uint64_t{7};
  return bins * (arch >= 12 ? 16 : 8);
}

Status hierarchy_mask(uint32_t arch, uint32_t max_levels, uint32_t width, uint32_t height, uint32_t tile_pixels, uint64_t budget, uint32_t* mask) {
  *mask = 0;
  if (width == 0 || height == 0 || width > kMaxFramebufferDimension || height > kMaxFramebufferDimension) [[unlikely]] return Status::InvalidArgument;
  if (max_levels == 0 || max_levels > kHierarchyLevels) [[unlikely]] return Status::InvalidArgument;
  if (tile_pixels == 0 || (tile_pixels & (tile_pixels - 1)) != 0) [[unlikely]] return Status::InvalidArgument;
  // v12+: the hardware chooses when every level fits.
  if (arch >= 12 && bin_pointer_bytes(arch, (1u << max_levels) - 1, width, height) <= budget) return Status::Ok;
  uint32_t levels = max_levels;
  uint32_t m = (1u << levels) - 1;
  if (levels < 8) {
    m = kSpreadMasks[levels];
    levels = 8;
  }
  const uint32_t larger = width > height ? width : height;
  const uint32_t n = significant_bits((larger + kFinestBin - 1) / kFinestBin);
  if (n > levels) m <<= n - levels;
  m &= (1u << kHierarchyLevels) - 1;
  // Levels whose bins (16 << i pixels square) are smaller than a tile.
  for (uint32_t level = 0; level < kHierarchyLevels; ++level) {
    const uint64_t bin_pixels = uint64_t{kFinestBin << level} * (kFinestBin << level);
    if (bin_pixels < tile_pixels) m &= ~(1u << level);
  }
  // The finest remaining levels, until the bin pointers fit (never the coarsest).
  while (m != 0 && bin_pointer_bytes(arch, m, width, height) > budget) {
    if ((m & (m - 1)) == 0) [[unlikely]] return Status::OutOfMemory;
    m &= m - 1;
  }
  if (m == 0) [[unlikely]] return Status::OutOfMemory;
  *mask = m;
  return Status::Ok;
}

Status encode_tiler(uint32_t arch, const TilerFrame& frame, DescriptorArena& arena, TilerEncoded* out) {
  *out = TilerEncoded{};
  if (frame.first_chunk_va == 0 || (frame.first_chunk_va & 0xFFF) != 0 || frame.chunk_size <= kTilerChunkHeaderBytes || (frame.chunk_size & 0xFFF) != 0)
      [[unlikely]]
    return Status::InvalidArgument;
  if (frame.layers == 0 || frame.layers > 256 || (frame.geometry_buffer_va & 0xFFF) != 0 || (frame.geometry_buffer_bytes & 0xFFF) != 0) [[unlikely]]
    return Status::InvalidArgument;
  uint32_t mask = 0;
  const Status s = hierarchy_mask(arch, frame.max_levels, frame.width, frame.height, frame.tile_pixels, frame.chunk_size - kTilerChunkHeaderBytes, &mask);
  if (s != Status::Ok) [[unlikely]] return s;
  const desc::Layout* heap_layout = find_layout("Tiler Heap", arch);
  const desc::Layout* context_layout = find_layout("Tiler Context", arch);
  if (heap_layout == nullptr || context_layout == nullptr) [[unlikely]] return Status::Unsupported;

  ByteView host;
  if (!arena.allocate(layout_bytes(*heap_layout), layout_alignment(*heap_layout), &host, &out->heap_va)) [[unlikely]] return Status::OutOfMemory;
  DescriptorWriter heap(*heap_layout, arch, host);
  heap.set("Size", frame.chunk_size)
      .set("Base", frame.first_chunk_va)
      .set("Bottom", frame.first_chunk_va + kTilerChunkHeaderBytes)
      .set("Top", frame.first_chunk_va + frame.chunk_size);
  if (!heap.finish()) [[unlikely]] return Status::InvalidArgument;

  if (!arena.allocate(layout_bytes(*context_layout), layout_alignment(*context_layout), &host, &out->context_va)) [[unlikely]]
    return Status::OutOfMemory;
  DescriptorWriter context(*context_layout, arch, host);
  context.set("Hierarchy Mask", mask)
      .set("Sample Pattern", frame.sample_pattern)
      .set_bool("First provoking vertex", frame.first_provoking_vertex)
      .set("FB Width", frame.width)
      .set("FB Height", frame.height)
      .set("Layer count", frame.layers)
      .set("Heap", out->heap_va);
  if (arch <= 13) context.set_signed("Layer offset", frame.layer_offset);
  else if (frame.layer_offset != 0) [[unlikely]] return Status::InvalidArgument;   // (no such field from v14)
  if (arch >= 12) context.set("Effective Tile Size", frame.tile_pixels);
  if (frame.geometry_buffer_va != 0) context.set("Geometry buffer", frame.geometry_buffer_va);
  if (frame.geometry_buffer_bytes != 0) context.set("Geometry buffer size", frame.geometry_buffer_bytes);
  if (!context.finish()) [[unlikely]] return Status::InvalidArgument;
  out->hierarchy_mask = mask;
  return Status::Ok;
}

}  // namespace hardware::mali_csf
