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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayMemory.hpp"

namespace hardware::vc4_display {

namespace {

constexpr uint32_t round_up(uint32_t value, uint32_t multiple) { return (value + multiple - 1) / multiple * multiple; }
constexpr uint32_t ceil_div(uint32_t value, uint32_t divisor) { return (value + divisor - 1) / divisor; }
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }

}  // namespace

// --- Display-list SRAM

bool DlistAllocator::reset(uint32_t words) {
  words_ = 0;
  if (words <= kBootloaderDlistEnd) [[unlikely]] {
    (void)ranges_.reset(0, 0);
    return false;
  }
  if (!ranges_.reset(kBootloaderDlistEnd, words - kBootloaderDlistEnd)) [[unlikely]] return false;
  words_ = words;
  return true;
}

Optional<uint32_t> DlistAllocator::allocate(uint32_t count) {
  if (count == 0) [[unlikely]] return {};
  const Optional<uint64_t> start = ranges_.allocate(count, 1);
  if (!start) return {};
  return static_cast<uint32_t>(*start);
}

Optional<uint32_t> DlistAllocator::allocate_below(uint32_t count, uint32_t limit) {
  // First fit returns the lowest free block that fits, so if the lowest one ends past the limit nothing lower can fit either.
  const Optional<uint32_t> start = allocate(count);
  if (!start) return {};
  if (*start + count > limit) [[unlikely]] {
    uint64_t released = 0;
    (void)ranges_.release(*start, &released);
    return {};
  }
  return start;
}

bool DlistAllocator::release(uint32_t start) {
  uint64_t bytes = 0;
  return ranges_.release(start, &bytes);
}

// --- LBM

bool LbmAllocator::reset(const ChipInfo& chip) {
  units_ = 0;
  if (chip.lbm_units == 0 || chip.lbm_alignment == 0) [[unlikely]] {
    (void)ranges_.reset(0, 0);
    return false;
  }
  if (!ranges_.reset(0, chip.lbm_units)) [[unlikely]] return false;
  units_ = chip.lbm_units;
  alignment_ = chip.lbm_alignment;
  return true;
}

Optional<uint32_t> LbmAllocator::allocate(uint32_t units) {
  if (units == 0 || units > units_) [[unlikely]] return {};
  const uint32_t size = round_up(units, alignment_);
  const Optional<uint64_t> start = ranges_.allocate(size, alignment_);
  if (!start) return {};
  return static_cast<uint32_t>(*start);
}

bool LbmAllocator::release(uint32_t start) {
  uint64_t bytes = 0;
  return ranges_.release(start, &bytes);
}

// --- UPM

void UpmAllocator::reset() {
  (void)ranges_.reset(0, kUpmUnits);   // a constant, non-empty range: cannot fail
  handles_ = 0;
}

Optional<uint32_t> UpmAllocator::allocate(uint32_t bytes) {
  if (bytes == 0 || bytes % kUpmUnitBytes != 0 || bytes / kUpmUnitBytes > kUpmUnits) [[unlikely]] return {};
  const Optional<uint64_t> start = ranges_.allocate(bytes / kUpmUnitBytes, 1);
  if (!start) return {};
  return static_cast<uint32_t>(*start);
}

bool UpmAllocator::release(uint32_t start_units) {
  uint64_t units = 0;
  return ranges_.release(start_units, &units);
}

Optional<uint32_t> UpmAllocator::take_handle() {
  const uint32_t free = ~handles_;
  if (free == 0) return {};
  const uint32_t index = static_cast<uint32_t>(__builtin_ctz(free));
  handles_ |= uint32_t{1} << index;
  return index + 1;
}

bool UpmAllocator::give_handle(uint32_t handle) {
  if (handle == 0 || handle > kUpmHandles) [[unlikely]] return false;
  const uint32_t bit = uint32_t{1} << (handle - 1);
  if ((handles_ & bit) == 0) [[unlikely]] return false;
  handles_ &= ~bit;
  return true;
}

// --- Sizes

uint32_t lbm_size_gen45(Generation generation, const LbmPlane& plane) {
  if (plane.v[0] == Filter::None && plane.v[1] == Filter::None) return 0;
  const uint32_t pix_per_line = plane.h[0] == Filter::Tpz ? plane.crtc_w : plane.src_w[0];
  const bool rgb_tpz = !plane.yuv && plane.v[0] == Filter::Tpz;
  const uint32_t bytes = pix_per_line * (rgb_tpz ? 8u : 16u);
  if (generation == Generation::Gen4) return round_up(bytes, 64) / 2;
  return round_up(bytes, 128) / 4;
}

uint32_t lbm_size_gen6(const LbmPlane& plane, LbmRule rule) {
  const uint32_t channels = plane.yuv ? 2 : 1;
  uint32_t size = 0;
  for (uint32_t c = 0; c < channels; ++c) {
    if (plane.v[c] == Filter::None) continue;
    const uint32_t hsub = c == 0 ? 1 : (plane.hsub == 0 ? 1 : plane.hsub);
    const bool chroma_subsampled = c == 1 && hsub > 1;
    uint32_t width = 0;
    uint32_t components = 0;
    if (rule == LbmRule::Mainline) {
      width = chroma_subsampled ? plane.src_w[c] : min_u32(plane.src_w[c], plane.crtc_w);
      width = round_up(width / hsub, 4);
      if (plane.yuv) {
        components = c == 0 ? 1 : 2;
      } else {
        components = plane.format_has_alpha ? 4 : 3;
        components -= (plane.format_has_alpha && !plane.plane_alpha_opaque) ? 1 : 0;
      }
    } else {
      if (chroma_subsampled) width = plane.src_w[c];
      else if (plane.h[c] == Filter::Tpz) width = plane.crtc_w;
      else width = min_u32(plane.src_w[c], plane.crtc_w);
      width *= plane.yuv444 ? 2 : 1;
      width = round_up(ceil_div(width, hsub), 4);
      if (plane.yuv) components = c == 0 ? 1 : 2;
      else components = (plane.v[c] == Filter::Tpz || (plane.format_has_alpha && plane.plane_alpha_opaque)) ? 4 : 3;
    }
    const uint32_t words = plane.v[c] == Filter::Ppf ? 4 : 2;
    const uint32_t lines = ceil_div(width * words * components, 128 / hsub);
    size = max_u32(size, lines);
  }
  return size;
}

Optional<uint32_t> upm_size(uint32_t stride, uint32_t buffer_size_code) {
  if (buffer_size_code > 3 || stride > kUpmUnits * kUpmUnitBytes) [[unlikely]] return {};
  const uint32_t words_per_line = (stride + 62) / 32;
  const uint32_t fetch_region = words_per_line * 32;
  const uint32_t buffer_lines = uint32_t{2} << buffer_size_code;
  const uint64_t size = (uint64_t{fetch_region} * buffer_lines + kUpmUnitBytes - 1) / kUpmUnitBytes * kUpmUnitBytes;
  if (size > uint64_t{kUpmUnits} * kUpmUnitBytes) [[unlikely]] return {};
  return static_cast<uint32_t>(size);
}

}  // namespace hardware::vc4_display
