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
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaModes.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint32_t kTimingStep = 50;   // 12.1: each of sync start, sync end and total 50 past the previous

struct Size {
  uint32_t width, height;
};
// Common sizes, largest first (the unit's own choice: no source lists the modes a VMware host offers).
constexpr Size kModeTable[] = {
    {5120, 2880}, {3840, 2400}, {3840, 2160}, {3200, 1800}, {2880, 1800}, {2560, 1600}, {2560, 1440}, {2048, 1536}, {1920, 1440}, {1920, 1200},
    {1920, 1080}, {1680, 1050}, {1600, 1200}, {1600, 900},  {1440, 900},  {1400, 1050}, {1366, 768},  {1280, 1024}, {1280, 960},  {1280, 800},
    {1280, 768},  {1280, 720},  {1152, 864},  {1024, 768},  {800, 600},   {640, 480},
};
}  // namespace

VmwSvgaTiming made_up_timing(uint32_t width, uint32_t height) {
  VmwSvgaTiming t;
  if (width == 0 || height == 0 || width > UINT32_MAX - 3 * kTimingStep || height > UINT32_MAX - 3 * kTimingStep) [[unlikely]] return t;
  t.hdisplay = width;
  t.hsync_start = width + kTimingStep;
  t.hsync_end = t.hsync_start + kTimingStep;
  t.htotal = t.hsync_end + kTimingStep;
  t.vdisplay = height;
  t.vsync_start = height + kTimingStep;
  t.vsync_end = t.vsync_start + kTimingStep;
  t.vtotal = t.vsync_end + kTimingStep;
  const uint64_t pixels = uint64_t{t.htotal} * t.vtotal;
  const uint64_t clock = pixels / 100 * 6;   // kHz, in Linux's order of operations
  if (clock > UINT32_MAX) [[unlikely]] return VmwSvgaTiming{};
  t.clock_khz = static_cast<uint32_t>(clock);
  // refresh = clock * 1000 / pixels Hz; in millihertz clock * 10^6 / pixels (clock < 2^32, so the product fits 64 bits).
  t.refresh_millihz = static_cast<uint32_t>(clock * 1'000'000 / pixels);
  return t;
}

VmwSvgaDisplayLimits display_limits(const VmwSvgaDeviceInfo& info) {
  VmwSvgaDisplayLimits l;
  l.backend = info.backend;
  l.units = display_unit_count(info);
  l.vram_bytes = info.vram_bytes;
  l.max_primary_bytes = info.max_primary_bytes != 0 ? info.max_primary_bytes : info.vram_bytes;
  if (info.backend == DisplayBackend::ScreenTargets) {
    l.max_width = info.screen_target_max_width;
    l.max_height = info.screen_target_max_height;
    l.bounding_box_limited = !info.has(reg::kCapNoBbRestriction);
  } else {
    l.max_width = info.max_width;
    l.max_height = info.max_height;
  }
  return l;
}

uint32_t display_unit_count(const VmwSvgaDeviceInfo& info) {
  if (info.backend != DisplayBackend::LegacyUnit) return kMaxDisplayUnits;
  return info.has(reg::kCapMultimon) ? kMaxDisplayUnits : 1;
}

bool unit_connected(uint32_t index, uint32_t num_displays) { return index < num_displays || (num_displays == 0 && index == 0); }

const char* layout_status_name(LayoutStatus status) {
  switch (status) {
    case LayoutStatus::Ok: return "ok";
    case LayoutStatus::Empty: return "no active screen";
    case LayoutStatus::TooManyScreens: return "more screens than display units";
    case LayoutStatus::BadSize: return "screen size not supported";
    case LayoutStatus::BadPosition: return "screen position outside the topology limit";
    case LayoutStatus::OverPrimaryMemory: return "screens above the scan-out memory";
    case LayoutStatus::OverBoundingBox: return "bounding box above the scan-out memory";
  }
  return "?";
}

void bounding_box(ArrayView<const VmwSvgaScreen> screens, uint32_t* width, uint32_t* height) {
  uint64_t w = 0, h = 0;
  for (const VmwSvgaScreen& s : screens) {
    if (!s.active || s.x < 0 || s.y < 0) continue;
    const uint64_t right = uint64_t(uint32_t(s.x)) + s.width, bottom = uint64_t(uint32_t(s.y)) + s.height;
    w = right > w ? right : w;
    h = bottom > h ? bottom : h;
  }
  *width = w > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(w);
  *height = h > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(h);
}

LayoutStatus check_layout(const VmwSvgaDisplayLimits& limits, ArrayView<const VmwSvgaScreen> screens) {
  uint64_t pixels = 0;
  uint32_t active = 0;
  for (uint64_t i = 0; i < screens.size(); ++i) {
    const VmwSvgaScreen& s = screens[i];
    if (!s.active) continue;
    ++active;
    if (i >= limits.units) [[unlikely]] return LayoutStatus::TooManyScreens;
    if (s.width == 0 || s.height == 0 || s.width > limits.max_width || s.height > limits.max_height) [[unlikely]] return LayoutStatus::BadSize;
    if (s.x < 0 || s.y < 0) [[unlikely]] return LayoutStatus::BadPosition;
    if (uint64_t(uint32_t(s.x)) + s.width > reg::kScreenRootLimit || uint64_t(uint32_t(s.y)) + s.height > reg::kScreenRootLimit) [[unlikely]]
      return LayoutStatus::BadPosition;
    pixels += uint64_t{s.width} * s.height;   // each below 2^34, eight of them: no overflow
  }
  if (active == 0) [[unlikely]] return LayoutStatus::Empty;
  if (pixels > limits.max_primary_bytes / kDisplayBytesPerPixel) [[unlikely]] return LayoutStatus::OverPrimaryMemory;
  if (limits.bounding_box_limited) {
    uint32_t w = 0, h = 0;
    bounding_box(screens, &w, &h);
    if (uint64_t{w} * h > limits.max_primary_bytes / kDisplayBytesPerPixel) [[unlikely]] return LayoutStatus::OverBoundingBox;
  }
  return LayoutStatus::Ok;
}

bool single_mode_fits(const VmwSvgaDisplayLimits& limits, uint32_t width, uint32_t height) {
  VmwSvgaScreen one;
  one.active = true;
  one.width = width;
  one.height = height;
  return check_layout(limits, ArrayView<const VmwSvgaScreen>(&one, 1)) == LayoutStatus::Ok;
}

uint32_t list_modes(const VmwSvgaDisplayLimits& limits, uint32_t preferred_width, uint32_t preferred_height, MonitorMode* out, uint32_t capacity) {
  if (out == nullptr) [[unlikely]] return 0;
  ArrayView<MonitorMode> modes(out, capacity);
  uint32_t n = 0;
  auto add = [&](uint32_t w, uint32_t h, bool preferred) {
    if (n >= capacity || !single_mode_fits(limits, w, h)) return;
    for (uint32_t i = 0; i < n; ++i)
      if (modes[i].width == w && modes[i].height == h) return;
    MonitorMode& m = modes[n++];
    m.width = w;
    m.height = h;
    m.refresh_millihz = made_up_timing(w, h).refresh_millihz;
    m.interlaced = false;
    m.preferred = preferred;
  };
  add(preferred_width, preferred_height, true);
  for (const Size& s : kModeTable) add(s.width, s.height, false);
  return n;
}

}  // namespace hardware::vmw_svga
