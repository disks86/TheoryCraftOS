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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGmem.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"

namespace hardware::adreno_a6xx {

namespace {

constexpr uint32_t div_up(uint32_t v, uint32_t d) { return v / d + (v % d != 0); }
// Rounds up to a multiple of `a` (any a >= 1); the values here are far below 2^31.
constexpr uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
constexpr uint32_t gcd(uint32_t a, uint32_t b) {
  while (b != 0) {
    const uint32_t t = a % b;
    a = b;
    b = t;
  }
  return a;
}

uint32_t ccu_cntl(const GmemDevice& device, const CcuPlacement& p, bool concurrent_resolve) {
  using namespace reg::gpu;
  return kRbCcuCntl_GmemFastClearDisable.place(device.gmem_fast_clear ? 0 : 1) | kRbCcuCntl_ConcurrentResolve.place(concurrent_resolve ? 1 : 0) |
         kRbCcuCntl_DepthOffsetHi.place(p.depth_offset >> 21) | kRbCcuCntl_ColorOffsetHi.place(p.color_offset >> 21) |
         kRbCcuCntl_DepthCacheSize.place(p.depth_fraction) | kRbCcuCntl_DepthOffset.place((p.depth_offset & 0x1fffff) >> 12) |
         kRbCcuCntl_ColorCacheSize.place(p.color_fraction) | kRbCcuCntl_ColorOffset.place((p.color_offset & 0x1fffff) >> 12);
}

// One layout attempt for bin counts (nx, ny): bin size, the bin counts it really needs, and the buffers. False: a bin above tile_max.
struct Attempt {
  uint32_t bin_w, bin_h, nbins_x, nbins_y;
  uint32_t buffers, color_buffers, uv, depth, stencil;
  uint32_t offset[kMaxColorBuffers + 3], bytes[kMaxColorBuffers + 3];
  uint64_t end;
};

bool attempt(const GmemDevice& d, const BinRequest& r, uint32_t align_w, uint32_t nx, uint32_t ny, Attempt* a) {
  a->bin_w = static_cast<uint32_t>(round_up(div_up(r.width, nx), align_w));
  a->bin_h = static_cast<uint32_t>(round_up(div_up(r.height, ny), d.tile_align_h));
  if (a->bin_w > d.tile_max_w || a->bin_h > d.tile_max_h) return false;
  a->nbins_x = div_up(r.width, a->bin_w);
  a->nbins_y = div_up(r.height, a->bin_h);
  const uint64_t page = uint64_t{d.num_ccu} * kGmemPageBytes;
  const uint64_t area = uint64_t{a->bin_w} * a->bin_h;
  uint64_t cursor = 0;
  uint32_t n = 0;
  const auto place = [&](uint64_t bytes) {
    cursor = round_up(cursor, page);
    a->offset[n] = static_cast<uint32_t>(cursor);
    a->bytes[n] = static_cast<uint32_t>(bytes);
    cursor += bytes;
    return n++;
  };
  for (const uint32_t cpp : r.color_cpp) place((cpp == 0 ? kUnboundColorCpp : cpp) * area);
  a->color_buffers = n;
  a->uv = r.yuv_two_plane ? place(uint64_t{r.color_cpp[0]} * a->bin_w * (a->bin_h / 2)) : 0xffffffffu;
  a->depth = r.depth_cpp != 0 ? place(r.depth_cpp * area) : 0xffffffffu;
  a->stencil = r.stencil_cpp != 0 ? place(r.stencil_cpp * area) : 0xffffffffu;
  a->buffers = n;
  a->end = cursor;
  return true;
}

bool fits(const Attempt& a, const BinRequest& r) { return a.end <= r.usable_gmem; }

}  // namespace

GmemDevice gmem_device(const tables::DeviceParams& params, const tables::DeviceProperties& properties) {
  GmemDevice d;
  d.gmem_bytes = params.gmem_bytes;
  d.num_ccu = params.num_ccu;
  d.tile_align_w = params.tile_align_w;
  d.tile_align_h = params.tile_align_h;
  d.tile_max_w = params.tile_max_w;
  d.tile_max_h = params.tile_max_h;
  d.vsc_pipes = params.vsc_pipes;
  d.color_cache_per_ccu = properties.sysmem_per_ccu_color_cache_size;
  d.depth_cache_per_ccu = properties.sysmem_per_ccu_depth_cache_size;
  d.gmem_color_fraction = properties.gmem_ccu_color_cache_fraction;
  d.gmem_depth_fraction = properties.gmem_ccu_depth_cache_fraction;
  d.gmem_fast_clear = properties.has_gmem_fast_clear;
  return d;
}

bool ccu_placement(const GmemDevice& device, CcuMode mode, bool concurrent_resolve, CcuPlacement* out) {
  const uint64_t color_full = uint64_t{device.num_ccu} * device.color_cache_per_ccu;
  const uint64_t depth_full = uint64_t{device.num_ccu} * device.depth_cache_per_ccu;
  if (device.gmem_color_fraction > tables::kCcuFractionEighth || device.gmem_depth_fraction > tables::kCcuFractionEighth) [[unlikely]] {
    return false;
  }
  CcuPlacement p;
  if (mode == CcuMode::Sysmem) {
    p.depth_offset = 0;
    p.depth_size = static_cast<uint32_t>(depth_full);
    p.color_offset = static_cast<uint32_t>(depth_full);
    p.color_size = static_cast<uint32_t>(color_full);
    p.color_fraction = tables::kCcuFractionFull;
    p.depth_fraction = tables::kCcuFractionFull;
    if (depth_full + color_full > device.gmem_bytes) [[unlikely]] return false;
  } else {
    const uint64_t color = color_full >> device.gmem_color_fraction, depth = depth_full >> device.gmem_depth_fraction;
    if (color + depth > device.gmem_bytes) [[unlikely]] return false;
    p.color_size = static_cast<uint32_t>(color);
    p.depth_size = static_cast<uint32_t>(depth);
    // The fields hold 4 KiB units: an offset the formula puts inside a page (the 2 KiB depth cache of the 132 KiB parts) is rounded down.
    p.color_offset = static_cast<uint32_t>(device.gmem_bytes - color) & ~0xfffu;
    p.depth_offset = static_cast<uint32_t>(p.color_offset - depth) & ~0xfffu;
    p.color_fraction = device.gmem_color_fraction;
    p.depth_fraction = device.gmem_depth_fraction;
  }
  // The offsets are written in 4 KiB units with a high bit at 2 MiB: at most 4 MiB.
  if (p.color_offset >= (1u << 22) || p.depth_offset >= (1u << 22) || (p.color_offset & 0xfff) != 0) [[unlikely]] return false;
  p.rb_ccu_cntl = ccu_cntl(device, p, concurrent_resolve);
  *out = p;
  return true;
}

bool usable_gmem(const GmemDevice& device, GmemUse use, uint32_t* bytes) {
  if (use == GmemUse::Full) {
    *bytes = device.gmem_bytes;
    return true;
  }
  CcuPlacement p;
  if (!ccu_placement(device, CcuMode::Gmem, false, &p)) [[unlikely]] return false;
  *bytes = use == GmemUse::AvoidColorCache ? p.color_offset : p.depth_offset;
  return true;
}

BinError bin_layout(const GmemDevice& device, const BinRequest& r, BinLayout* out) {
  if (r.width == 0 || r.height == 0 || r.width > 16384 || r.height > 16384 || r.color_cpp.size() > kMaxColorBuffers) [[unlikely]] {
    return BinError::BadRequest;
  }
  if (r.yuv_two_plane && (r.color_cpp.size() != 1 || r.color_cpp[0] == 0 || r.color_cpp[0] > 64)) [[unlikely]] return BinError::BadRequest;
  if (device.tile_align_w == 0 || device.tile_align_h == 0 || device.vsc_pipes == 0 || device.vsc_pipes > kMaxVscPipes || device.num_ccu == 0)
      [[unlikely]] {
    return BinError::BadRequest;
  }
  for (const uint32_t cpp : r.color_cpp) {
    if (cpp > 512) [[unlikely]] return BinError::BadRequest;
  }
  if (r.depth_cpp > 512 || r.stencil_cpp > 512) [[unlikely]] return BinError::BadRequest;

  // Step 1 (planar YUV: the bin width also a multiple of 64 / cpp).
  uint32_t align_w = device.tile_align_w;
  if (r.yuv_two_plane) {
    const uint32_t step = 64 / r.color_cpp[0] != 0 ? 64 / r.color_cpp[0] : 1;
    const uint32_t lcm = device.tile_align_w / gcd(device.tile_align_w, step) * step;
    align_w = lcm > align_w ? lcm : align_w;
  }
  if (align_w > device.tile_max_w || device.tile_align_h > device.tile_max_h) [[unlikely]] return BinError::TooLarge;
  uint32_t nx = 1, ny = 1;
  while (round_up(div_up(r.width, nx), align_w) > device.tile_max_w) ++nx;
  while (round_up(div_up(r.height, ny), device.tile_align_h) > device.tile_max_h) ++ny;

  // Step 2: grow the bin counts until the buffers fit.
  Attempt best;
  for (;;) {
    if (!attempt(device, r, align_w, nx, ny, &best)) [[unlikely]] return BinError::TooLarge;
    if (fits(best, r)) break;
    const bool x_minimal = div_up(r.width, nx) <= align_w, y_minimal = div_up(r.height, ny) <= device.tile_align_h;
    if (x_minimal && y_minimal) return BinError::DoesNotFit;
    const bool grow_x = (best.nbins_y > best.nbins_x && !x_minimal) || y_minimal;
    if (grow_x) {
      ++nx;
    } else {
      ++ny;
    }
  }
  // Step 3: the two neighbours, if they need fewer bins and fit.
  const uint32_t fx = best.nbins_x, fy = best.nbins_y;
  const uint32_t neighbours[2][2] = {{fx - 1, fy + 1}, {fx + 1, fy - 1}};
  for (const auto& n : neighbours) {
    if (n[0] == 0 || n[1] == 0) continue;
    Attempt other;
    if (!attempt(device, r, align_w, n[0], n[1], &other) || !fits(other, r)) continue;
    if (uint64_t{other.nbins_x} * other.nbins_y < uint64_t{best.nbins_x} * best.nbins_y) best = other;
  }

  BinLayout l;
  l.bin_w = best.bin_w;
  l.bin_h = best.bin_h;
  l.nbins_x = best.nbins_x;
  l.nbins_y = best.nbins_y;
  l.buffers = best.buffers;
  l.color_buffers = best.color_buffers;
  l.uv_buffer = best.uv;
  l.depth_buffer = best.depth;
  l.stencil_buffer = best.stencil;
  for (uint32_t i = 0; i < best.buffers; ++i) {
    l.buffer_offset[i] = best.offset[i];
    l.buffer_bytes[i] = best.bytes[i];
  }
  l.end = static_cast<uint32_t>(best.end);

  // Step 4: bins per pipe, then the pipes left to right, top to bottom.
  uint32_t tpp_x = 1, tpp_y = 1;
  while (div_up(l.nbins_y, tpp_y) > device.vsc_pipes) tpp_y += 2;
  while (uint64_t{div_up(l.nbins_y, tpp_y)} * div_up(l.nbins_x, tpp_x) > device.vsc_pipes) ++tpp_x;
  l.tpp_x = tpp_x;
  l.tpp_y = tpp_y;
  using namespace reg::gpu;
  for (uint32_t y = 0; y < l.nbins_y; y += tpp_y) {
    for (uint32_t x = 0; x < l.nbins_x; x += tpp_x) {
      VscPipe& p = l.pipe[l.pipes++];
      p.x = x;
      p.y = y;
      p.w = l.nbins_x - x < tpp_x ? l.nbins_x - x : tpp_x;
      p.h = l.nbins_y - y < tpp_y ? l.nbins_y - y : tpp_y;
      if (p.w > kVscPipeConfig_W.mask() >> kVscPipeConfig_W.shift || p.h > kVscPipeConfig_H.mask() >> kVscPipeConfig_H.shift) [[unlikely]] {
        return BinError::TooLarge;
      }
      p.config = kVscPipeConfig_X.place(p.x) | kVscPipeConfig_Y.place(p.y) | kVscPipeConfig_W.place(p.w) | kVscPipeConfig_H.place(p.h);
    }
  }
  // Step 5.
  l.binning = tpp_x * tpp_y <= 32 && l.nbins_x * l.nbins_y >= 2 && r.has_draws;
  *out = l;
  return BinError::None;
}

}  // namespace hardware::adreno_a6xx
