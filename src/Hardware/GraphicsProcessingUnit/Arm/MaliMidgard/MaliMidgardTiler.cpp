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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardTiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMath.hpp"

namespace hardware::mali_midgard::tiler {

namespace T = desc::TilerContext;

namespace {

constexpr uint64_t kVaLimit = uint64_t{1} << 48;
constexpr uint32_t kBinsPrologue = 0x40;
constexpr uint32_t kSizeAlign = 0x200;
constexpr uint32_t kHeaderBytesPerBin = 8;
constexpr uint32_t kBodyBytesPerBin = 512;

// 0x40 + the bins of every enabled level x bytes per bin, rounded up to 0x200 (10.6 steps 3, 4). Frames are at most 65536 square, so the
// sum stays below 2^32 for both header and body.
uint32_t hierarchical_bytes(uint32_t mask, uint32_t width, uint32_t height, uint32_t bytes_per_bin) {
  uint64_t total = kBinsPrologue;
  for (uint32_t level = 0; level <= 8; ++level) {
    if (((mask >> level) & 1) == 0) continue;
    const uint64_t bin = uint64_t{16} << level;
    total += math::div_round_up(width, bin) * math::div_round_up(height, bin) * bytes_per_bin;
  }
  return static_cast<uint32_t>(math::align_up_unchecked(total, kSizeAlign));
}

// 0x200 + floor(raw / 0x200) * 0x200 with the bin size decoded from the mask (10.6 flat step 3).
uint32_t flat_bytes(uint32_t mask, uint32_t width, uint32_t height, uint32_t bytes_per_bin) {
  const uint64_t tw = (uint64_t{1} << (mask & 7)) * 8;
  const uint64_t th = (uint64_t{1} << ((mask >> 6) & 7)) * 8;
  const uint64_t raw = math::div_round_up(width, tw) * math::div_round_up(height, th) * bytes_per_bin;
  return static_cast<uint32_t>(kSizeAlign + (raw / kSizeAlign) * kSizeAlign);
}

uint32_t clamp(uint32_t v, uint32_t lo, uint32_t hi) {
  v = v < lo ? lo : v;
  return v > hi ? hi : v;
}

}  // namespace

uint32_t hierarchical_mask(uint32_t width, uint32_t height, uint64_t vertex_count) {
  if (vertex_count == 0) return 0;
  constexpr uint64_t k = 4;
  const uint32_t min_raw = math::ceil_log2(k * width * height / vertex_count) / 2;
  const uint32_t max_raw = math::ceil_log2(width > height ? width : height);
  uint32_t lo = min_raw < max_raw ? min_raw : max_raw;
  lo = clamp(lo, 4, 12);
  const uint32_t hi = clamp(max_raw, 4, 12);
  return (0xFFu << (lo - 4)) & ((1u << (hi - 4 + 1)) - 1);
}

uint32_t flat_mask(uint32_t width, uint32_t height) {
  uint64_t w = math::next_pow2(width / 63);
  uint64_t h = math::next_pow2(height / 63);
  w = w < 16 ? 16 : w;
  h = h < 16 ? 16 : h;
  return math::floor_log2(w / 16) | (math::floor_log2(h / 16) << 6);
}

Optional<Plan> plan(bool hierarchical, uint32_t width, uint32_t height, bool has_draws, uint64_t vertex_count) {
  if (width == 0 || height == 0 || width > kMaxDimension || height > kMaxDimension) [[unlikely]] return {};
  Plan p;
  if (!has_draws) {
    p.disabled = true;
    p.hierarchy_mask = hierarchical ? kHierarchyDisabled : kFlatDisabled;
    p.header_bytes = kDisabledListBytes;
    p.body_bytes = 0;
    p.polygon_list_size = hierarchical ? kDisabledListBytes : kDisabledListBytes + 4;
    p.allocation_bytes = kDisabledAllocationBytes;
    return p;
  }
  if (hierarchical) {
    p.hierarchy_mask = hierarchical_mask(width, height, vertex_count);
    p.header_bytes = hierarchical_bytes(p.hierarchy_mask, width, height, kHeaderBytesPerBin);
    p.body_bytes = hierarchical_bytes(p.hierarchy_mask, width, height, kBodyBytesPerBin);
  } else {
    p.hierarchy_mask = flat_mask(width, height);
    p.header_bytes = flat_bytes(p.hierarchy_mask, width, height, kHeaderBytesPerBin);
    p.body_bytes = flat_bytes(p.hierarchy_mask, width, height, kBodyBytesPerBin);
  }
  // Polygon List Size takes the body size; header + body are allocated (10.6 step 4, the safe reading of section 19).
  p.polygon_list_size = p.body_bytes;
  const uint64_t total = uint64_t{p.header_bytes} + p.body_bytes;
  if (total > 0xFFFF'FFFFu) [[unlikely]] return {};
  p.allocation_bytes = static_cast<uint32_t>(total);
  return p;
}

bool encode_context(Words words, const Plan& p, uint64_t polygon_list, uint64_t heap_start, uint64_t heap_end) {
  if (words.size() < kContextWords || polygon_list == 0 || (polygon_list & 63) != 0) [[unlikely]] return false;
  if (polygon_list > kVaLimit - p.allocation_bytes) [[unlikely]] return false;
  if (p.disabled) {
    heap_start = polygon_list;
    heap_end = polygon_list;
  } else if (heap_start == 0 || heap_end <= heap_start || heap_end > kVaLimit) [[unlikely]] {
    return false;
  }
  uint32_t w[kContextWords] = {};
  Words v(w, kContextWords);
  bool ok = pack(v, T::kPolygonListSize, p.polygon_list_size);
  ok &= pack(v, T::kHierarchyMask, p.hierarchy_mask);
  ok &= pack(v, T::kPolygonList, polygon_list);
  ok &= pack(v, T::kPolygonListBody, polygon_list + p.header_bytes);
  ok &= pack(v, T::kHeapStart, heap_start);
  ok &= pack(v, T::kHeapEnd, heap_end);
  if (!ok) [[unlikely]] return false;
  return words.first(kContextWords).copy_from(ConstWords(w, kContextWords));
}

bool encode_weights(Words words) {
  if (words.size() < kWeightWords) [[unlikely]] return false;
  words.first(kWeightWords).fill(0);
  return true;
}

bool initialize_empty_list(ArrayView<uint8_t> list, bool hierarchical) {
  if (list.size() < kDisabledAllocationBytes) [[unlikely]] return false;
  ArrayView<uint8_t> bytes = list.first(kDisabledAllocationBytes);
  bytes.fill(0);
  if (!hierarchical) {
    for (uint32_t i = 0; i < 4; ++i) bytes[kDisabledListBytes + i] = static_cast<uint8_t>(kFlatEmptyListWord >> (8 * i));   // little-endian
  }
  return true;
}

}  // namespace hardware::mali_midgard::tiler
