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

// The mode list of one virtio-gpu scanout (docs/Hardware/Virtual/VirtioGpu.md section 12):
//
//  1. The modes of the scanout's EDID (parsed with Hardware/Monitor/Edid), or, when there is no EDID or it gives no usable mode, the
//     standard modes up to 8192x8192.
//  2. When GET_DISPLAY_INFO reported a size, a 60 Hz mode of that size marked preferred (an existing 60 Hz mode of that size is marked instead
//     of adding a second one); when it reported 0x0, the standard 1024x768 mode is marked preferred instead (it is added if the EDID had none).
//  3. Every mode marked preferred, from the EDID or not, is dropped unless it is 1024x768 or both of its sides are at most the reported size
//     and no more than 16 pixels below it.
//  4. Only modes from 32x32 to 8192x8192.
//
// The result lists a preferred mode first (if one is left), then the rest by decreasing area, then decreasing refresh rate; equal modes
// appear once. Pure functions: no device access, no allocation.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/Monitor/MonitorTypes.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::virtio_gpu {

struct VgpuModeLimits {
  static constexpr uint32_t kMinSide = 32, kMaxSide = 8192;   // section 12
  static constexpr uint32_t kPreferredSlack = 16;             // a preferred mode may be this much below the reported size
  static constexpr uint32_t kFallbackWidth = 1024, kFallbackHeight = 768;
  static constexpr uint32_t kRefreshMillihz = 60'000;          // the CVT mode at the reported size, and the standard modes
  static constexpr uint32_t kMaxModes = 64;                    // more than the EDID parser's 48 timings plus the standard table
};

// Whether a w x h mode is within the device's limits (section 12: 32x32 to 8192x8192).
constexpr bool vgpu_mode_size_ok(uint32_t width, uint32_t height) {
  return width >= VgpuModeLimits::kMinSide && height >= VgpuModeLimits::kMinSide && width <= VgpuModeLimits::kMaxSide &&
         height <= VgpuModeLimits::kMaxSide;
}

// Builds the mode list of `scanout` into `out` (at most out.size() modes; a list that does not fit is cut after the preferred mode and the
// largest ones). Returns the number written.
uint32_t vgpu_build_modes(const VgpuScanout& scanout, ArrayView<MonitorMode> out);

// The standard modes (section 12 "the standard modes up to 8192x8192"; the sizes are the VESA DMT ones, see the status file), largest first.
ArrayView<const MonitorMode> vgpu_standard_modes();

}  // namespace hardware::virtio_gpu
