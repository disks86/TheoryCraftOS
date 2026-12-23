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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuModes.hpp"
#include "Hardware/Monitor/Edid.hpp"

namespace hardware::virtio_gpu {

namespace {

constexpr uint32_t kHz60 = VgpuModeLimits::kRefreshMillihz;
constexpr uint32_t kSameRefreshMillihz = 600;   // refresh rates this close are one mode (as the EDID parser merges them)

// The VESA DMT sizes (at 60 Hz) up to 8192x8192, largest first.
constexpr MonitorMode kStandard[] = {
    {8192, 8192, kHz60, false, false}, {7680, 4320, kHz60, false, false}, {5120, 2880, kHz60, false, false}, {4096, 2160, kHz60, false, false},
    {3840, 2400, kHz60, false, false}, {3840, 2160, kHz60, false, false}, {2560, 1600, kHz60, false, false}, {2560, 1440, kHz60, false, false},
    {2048, 1536, kHz60, false, false}, {1920, 1440, kHz60, false, false}, {1920, 1200, kHz60, false, false}, {1920, 1080, kHz60, false, false},
    {1856, 1392, kHz60, false, false}, {1792, 1344, kHz60, false, false}, {1680, 1050, kHz60, false, false}, {1600, 1200, kHz60, false, false},
    {1600, 900, kHz60, false, false},  {1440, 900, kHz60, false, false},  {1400, 1050, kHz60, false, false}, {1366, 768, kHz60, false, false},
    {1360, 768, kHz60, false, false},  {1280, 1024, kHz60, false, false}, {1280, 960, kHz60, false, false},  {1280, 800, kHz60, false, false},
    {1280, 768, kHz60, false, false},  {1280, 720, kHz60, false, false},  {1152, 864, kHz60, false, false},  {1024, 768, kHz60, false, false},
    {848, 480, kHz60, false, false},   {800, 600, kHz60, false, false},   {640, 480, kHz60, false, false},
};
static_assert(sizeof(kStandard) / sizeof(kStandard[0]) < VgpuModeLimits::kMaxModes);

struct Work {
  MonitorMode modes[VgpuModeLimits::kMaxModes];
  uint32_t count = 0;

  int32_t find(uint32_t width, uint32_t height, uint32_t refresh, bool interlaced) const {
    for (uint32_t i = 0; i < count; ++i) {
      const MonitorMode& m = modes[i];
      if (m.width == width && m.height == height && m.refresh_millihz == refresh && m.interlaced == interlaced) return static_cast<int32_t>(i);
    }
    return -1;
  }
  // Adds a mode within the limits; an equal one already listed only takes the preferred mark.
  void add(const MonitorMode& mode) {
    if (!vgpu_mode_size_ok(mode.width, mode.height)) return;
    const int32_t existing = find(mode.width, mode.height, mode.refresh_millihz, mode.interlaced);
    if (existing >= 0) {
      modes[existing].preferred |= mode.preferred;
      return;
    }
    if (count < VgpuModeLimits::kMaxModes) modes[count++] = mode;
  }
  // Marks the 60 Hz progressive mode of this size preferred (an EDID's detailed timing of 59.94 or 60.02 Hz counts as that mode), adding it
  // when it is not listed.
  void prefer(uint32_t width, uint32_t height) {
    for (uint32_t i = 0; i < count; ++i) {
      MonitorMode& m = modes[i];
      const uint32_t diff = m.refresh_millihz > kHz60 ? m.refresh_millihz - kHz60 : kHz60 - m.refresh_millihz;
      if (m.width == width && m.height == height && !m.interlaced && diff <= kSameRefreshMillihz) {
        m.preferred = true;
        return;
      }
    }
    add({width, height, kHz60, false, true});
  }
};

// Section 12's filter on preferred modes.
bool keep(const MonitorMode& mode, uint32_t reported_width, uint32_t reported_height) {
  if (!mode.preferred) return true;
  if (mode.width == VgpuModeLimits::kFallbackWidth && mode.height == VgpuModeLimits::kFallbackHeight) return true;
  const bool width_ok = mode.width <= reported_width && reported_width <= mode.width + VgpuModeLimits::kPreferredSlack;
  const bool height_ok = mode.height <= reported_height && reported_height <= mode.height + VgpuModeLimits::kPreferredSlack;
  return width_ok & height_ok;
}

// Ordering: preferred first, then larger area, then higher refresh, then progressive before interlaced, then wider.
bool before(const MonitorMode& a, const MonitorMode& b) {
  if (a.preferred != b.preferred) return a.preferred;
  const uint64_t area_a = uint64_t{a.width} * a.height, area_b = uint64_t{b.width} * b.height;
  if (area_a != area_b) return area_a > area_b;
  if (a.refresh_millihz != b.refresh_millihz) return a.refresh_millihz > b.refresh_millihz;
  if (a.interlaced != b.interlaced) return !a.interlaced;
  return a.width > b.width;
}

}  // namespace

ArrayView<const MonitorMode> vgpu_standard_modes() { return ArrayView<const MonitorMode>(kStandard); }

uint32_t vgpu_build_modes(const VgpuScanout& scanout, ArrayView<MonitorMode> out) {
  Work work;
  // 1. EDID modes, else the standard modes.
  if (scanout.edid_bytes > 0) {
    const uint32_t bytes = scanout.edid_bytes < sizeof(scanout.edid) ? scanout.edid_bytes : static_cast<uint32_t>(sizeof(scanout.edid));
    EdidInfo info;
    if (parse_edid(ConstByteView(scanout.edid, bytes), &info) && info.valid) {
      const uint32_t timings = info.timing_count < EdidInfo::kMaxTimings ? info.timing_count : EdidInfo::kMaxTimings;
      for (uint32_t i = 0; i < timings; ++i) {
        const EdidTiming& t = info.timings[i];
        work.add({t.width, t.height, t.refresh_millihz, t.interlaced, t.preferred});
      }
    }
  }
  if (work.count == 0)
    for (const MonitorMode& m : kStandard) work.add(m);
  // 2. The preferred mode of the reported size (or 1024x768).
  const bool reported = scanout.width != 0 && scanout.height != 0 && vgpu_mode_size_ok(scanout.width, scanout.height);
  if (reported) work.prefer(scanout.width, scanout.height);
  else work.prefer(VgpuModeLimits::kFallbackWidth, VgpuModeLimits::kFallbackHeight);
  // 3. The preferred-mode filter, then the order (insertion sort: at most kMaxModes entries).
  const uint32_t reported_width = reported ? scanout.width : 0, reported_height = reported ? scanout.height : 0;
  uint32_t kept = 0;
  for (uint32_t i = 0; i < work.count; ++i)
    if (keep(work.modes[i], reported_width, reported_height)) work.modes[kept++] = work.modes[i];
  work.count = kept;
  for (uint32_t i = 1; i < work.count; ++i) {
    const MonitorMode mode = work.modes[i];
    uint32_t j = i;
    for (; j > 0 && before(mode, work.modes[j - 1]); --j) work.modes[j] = work.modes[j - 1];
    work.modes[j] = mode;
  }
  const uint32_t n = work.count < out.size() ? work.count : static_cast<uint32_t>(out.size());
  for (uint32_t i = 0; i < n; ++i) out[i] = work.modes[i];
  return n;
}

}  // namespace hardware::virtio_gpu
