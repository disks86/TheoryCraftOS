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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipTiling.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips.hpp"

namespace hardware::viv_vip {

namespace {

constexpr uint32_t kMaxTileWidth = 64;
constexpr uint32_t kSevenBitField = 0x7F;
constexpr uint32_t kMinKernelCacheEnd = 0xA00;

constexpr uint64_t ceil_div(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }
constexpr uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }
constexpr uint64_t max64(uint64_t a, uint64_t b) { return a > b ? a : b; }
constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// The partial-cache patterns of 11.10, by output channel count (first row that applies).
struct Pattern {
  uint32_t min_channels, msb, low, high;
};
constexpr Pattern kPatterns[] = {
    {1024, 0x13, 0x00080000, 0x00000000},
    {512, 0x3D, 0x00000000, 0x2AAAAAA0},
    {256, 0x3E, 0xFFFFAAAA, 0x7FFFFFFF},
    {160, 0x06, 0x0000007E, 0x00000000},
    {0, 0x3F, 0xFFFFFFFE, 0xFFFFFFFF},
};

}  // namespace

const char* tiling_error_name(TilingError error) {
  switch (error) {
    case TilingError::None: return "none";
    case TilingError::BadInput: return "tiling input out of range";
    case TilingError::NoKernelGroup: return "accumulation buffer holds no kernel group";
    case TilingError::FieldRange: return "tile size or kernels per core above 7 bits";
  }
  return "?";
}

const char* sram_error_name(SramError error) {
  switch (error) {
    case SramError::None: return "none";
    case SramError::BadInput: return "SRAM input out of range";
    case SramError::SramTooSmall: return "VIP SRAM no larger than its reserved 0x800 bytes";
    case SramError::TooLarge: return "SRAM size computation exceeds 32 bits";
  }
  return "?";
}

uint32_t interleave_mode(uint32_t nn_version, uint32_t tile_x, uint32_t kernel_y) {
  const uint32_t r = kernel_y - 1 + tile_x;
  if (r > 36) return 1;
  if (nn_version == 8) {
    if (r > 18) return tile_x > 32 ? 1 : 2;
    return tile_x <= 16 ? 4 : 2;
  }
  const uint32_t b = tile_x > 32 ? 1 : tile_x > 16 ? 2 : tile_x > 8 ? 4 : 8;
  const uint32_t cap = r > 18 ? 4 : 2;
  return b < cap ? b : cap;
}

TilingError compute_tiling(const VivVipTilingInput& in, VivVipTiling* out) {
  const bool v8 = in.nn_version == 8;
  const bool sizes_ok = in.nn_cores && in.input_buffer_depth && in.accum_buffer_depth && in.output_x && in.output_y &&
                        in.output_channels && in.kernel_xy && in.kernel_y && in.stride;
  if ((in.nn_version != 7 && !v8) || !sizes_ok) [[unlikely]] return TilingError::BadInput;
  VivVipTiling t;
  // 1. Tile width.
  t.tile_x = v8 ? static_cast<uint32_t>(ceil_div(in.output_x, ceil_div(in.output_x, kMaxTileWidth)))
                : static_cast<uint32_t>(min64(in.output_x, kMaxTileWidth));
  t.interleave_mode = interleave_mode(in.nn_version, t.tile_x, in.kernel_y);
  const uint64_t m = t.interleave_mode;
  // 2. Tile height.
  int64_t h = static_cast<int64_t>(in.input_buffer_depth) * static_cast<int64_t>(m) - static_cast<int64_t>(in.kernel_y) + 1;
  h = h < static_cast<int64_t>(m * in.accum_buffer_depth) ? h : static_cast<int64_t>(m * in.accum_buffer_depth);
  h = h < static_cast<int64_t>(in.output_y) ? h : static_cast<int64_t>(in.output_y);
  if (v8) h = h < 4 ? h : 4;
  if (in.stride > 1 && (h & 1)) h -= 1;
  h = h < 1 ? 1 : h;
  t.tile_y = static_cast<uint32_t>(h);
  // 3. Superblocks.
  const uint64_t channels = !v8 && in.addition ? 1 : in.output_channels;
  const uint64_t k = ceil_div(channels, in.nn_cores);
  const uint64_t accum = in.accum_buffer_depth;
  uint64_t g = 0;
  if (v8) {
    g = in.kernel_xy == 1 ? accum / ceil_div(t.tile_y, m)
                          : accum / (ceil_div(ceil_div(static_cast<uint64_t>(t.tile_y) * t.tile_x, in.stride), 64) * in.stride);
    g = min64(g, 6 * accum / 9);
  } else {
    g = accum * m / t.tile_y;
    if (in.kernel_xy == 1) g = min64(g, accum / 3);
  }
  g = min64(min64(g, k), 127);
  if (g == 0) [[unlikely]] return TilingError::NoKernelGroup;
  const uint64_t k2 = ceil_div(channels, in.nn_cores * g);
  const uint64_t n = ceil_div(channels, k2 * in.nn_cores);
  t.superblocks = static_cast<uint32_t>(ceil_div(k, n));
  t.kernels_per_core = static_cast<uint32_t>(ceil_div(k, t.superblocks));
  if (t.tile_x > kSevenBitField || t.tile_y > kSevenBitField || t.kernels_per_core > kSevenBitField) [[unlikely]]
    return TilingError::FieldRange;
  if (out) *out = t;
  return TilingError::None;
}

SramError plan_sram(const VivVipSramInput& in, VivVipSramPlan* out) {
  const bool v8 = in.nn_version == 8;
  if ((in.nn_version != 7 && !v8) || !in.tile_x || !in.tile_y || !in.superblocks || !in.kernel_xy || !in.input_channels) [[unlikely]]
    return SramError::BadInput;
  if (in.sram_bytes <= kSramReserved) [[unlikely]] return SramError::SramTooSmall;
  const uint64_t sram = in.sram_bytes;
  const uint64_t coef = in.coefficient_cache;
  uint64_t image = 0;
  if (v8 || in.superblocks != 1) {
    const uint64_t window = static_cast<uint64_t>(in.tile_x + in.kernel_xy - 1) * (in.tile_y + in.kernel_xy - 1);
    image = align_up(align_up(window, 16) * in.input_channels, 128);
  }
  if (image > UINT32_MAX) [[unlikely]] return SramError::TooLarge;

  VivVipSramPlan p;
  p.kernel_cache_start = kSramReserved;
  if (kSramReserved + coef + image < sram) {
    p.kernel_caching = CacheMode::Full;
    p.kernel_cache_end = static_cast<uint32_t>(max64(min64(align_up(kSramReserved + coef, 128), sram), kMinKernelCacheEnd));
  } else {
    p.kernel_caching = CacheMode::Partial;
    for (const Pattern& pattern : kPatterns) {
      if (in.output_channels >= pattern.min_channels) {
        p.kernel_pattern_msb = pattern.msb;
        p.kernel_pattern_low = pattern.low;
        p.kernel_pattern_high = pattern.high;
        break;
      }
    }
    if (kSramReserved + coef >= sram) {
      p.kernel_cache_end = in.sram_bytes;
      image = 0;
    } else if (image > sram) {
      image = 0;   // the end address stays 0, as the document gives it
    } else {
      p.kernel_cache_end = static_cast<uint32_t>(sram - image);
    }
  }
  if (image == 0) {
    p.image_caching = CacheMode::None;
    p.image_cache_start = 0;
    p.image_cache_end = kSramReserved;
  } else {
    p.image_caching = CacheMode::Full;
    if (image >= kSramReserved) {
      p.image_cache_start = p.kernel_cache_end;
      p.image_cache_end = static_cast<uint32_t>(min64(p.image_cache_start + image, sram));
    } else {
      p.image_cache_start = 0;
      p.image_cache_end = kSramReserved;
    }
  }
  p.image_bytes = static_cast<uint32_t>(image);
  // NN v8 does not use a partial kernel cache: both modes off, the addresses and pattern as computed.
  if (v8 && p.kernel_caching == CacheMode::Partial) {
    p.kernel_caching = CacheMode::None;
    p.image_caching = CacheMode::None;
  }
  if (out) *out = p;
  return SramError::None;
}

void apply_sram_plan(const VivVipSramPlan& plan, VivVipNnDescriptor* d) {
  d->kernel_caching = plan.kernel_caching;
  d->image_caching = plan.image_caching;
  d->partial_cache_data_unit = 0;
  d->kernel_pattern_msb = plan.kernel_pattern_msb;
  d->kernel_pattern_low = plan.kernel_pattern_low;
  d->kernel_pattern_high = plan.kernel_pattern_high;
  d->kernel_cache_start = plan.kernel_cache_start;
  d->kernel_cache_end = plan.kernel_cache_end;
  d->image_cache_start = plan.image_cache_start;
  d->image_cache_end = plan.image_cache_end;
}

void apply_tiling(const VivVipTiling& tiling, VivVipNnDescriptor* d) {
  d->tile_x = tiling.tile_x;
  d->tile_y = tiling.tile_y;
  d->kernels_per_core = tiling.kernels_per_core;
}

}  // namespace hardware::viv_vip
