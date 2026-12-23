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
// Connectors, modes and display limits of a VMware SVGA device (Svga.md 12.1, 5.3 NO_BB_RESTRICTION).
//
// The device has display units, not monitors: 8 for screen objects and screen targets, 8 for the legacy unit with SVGA_CAP_MULTIMON, else 1. A unit
// counts as connected when its index is below SVGA_REG_NUM_DISPLAYS. A device that reads 0 there (QEMU, which has no topology registers, Svga.md 16)
// has its unit 0 taken as connected, or there would be no display at all.
//
// Modes are virtual: the timings are made up as Linux does (sync start and end and the total each 50 past the visible size, pixel clock htotal *
// vtotal / 100 * 6 kHz, about 60 Hz). The mode list is the unit's own table of common sizes within the limits, plus the device's initial mode (7.1
// step 4), which is the preferred one.
//
// Limits (12.1): all screens together at 4 bytes per pixel within SVGA_REG_MAX_PRIMARY_MEM; their bounding box at 4 bytes per pixel within it too,
// except for screen targets on a device with SVGA_CAP_NO_BB_RESTRICTION; every edge of the topology at most SVGA_SCREEN_ROOT_LIMIT; screens within
// SVGA_REG_MAX_WIDTH/HEIGHT (legacy unit, screen objects) or SVGA_REG_SCREENTARGET_MAX_WIDTH/HEIGHT (screen targets).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/Monitor/MonitorTypes.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

inline constexpr uint32_t kMaxDisplayUnits = 8;   // Linux's display unit count for all three back ends (12.1)
inline constexpr uint32_t kDisplayBytesPerPixel = 4;

// One display unit's place in the virtual desktop.
struct VmwSvgaScreen {
  bool active = false;
  int32_t x = 0, y = 0;
  uint32_t width = 0, height = 0;
};

struct VmwSvgaTiming {
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  uint32_t clock_khz = 0;
  uint32_t refresh_millihz = 0;
};

// The made-up timing of 12.1. All zero for a size of 0 or one whose totals do not fit 32 bits.
VmwSvgaTiming made_up_timing(uint32_t width, uint32_t height);

struct VmwSvgaDisplayLimits {
  DisplayBackend backend = DisplayBackend::LegacyUnit;
  uint32_t units = 1;
  uint32_t max_width = 0, max_height = 0;   // per screen
  uint64_t max_primary_bytes = 0;
  uint64_t vram_bytes = 0;
  bool bounding_box_limited = true;         // false: screen targets with SVGA_CAP_NO_BB_RESTRICTION
};

VmwSvgaDisplayLimits display_limits(const VmwSvgaDeviceInfo& info);

// Display units reported as connectors, and whether unit `index` is connected for a SVGA_REG_NUM_DISPLAYS of `num_displays`.
uint32_t display_unit_count(const VmwSvgaDeviceInfo& info);
bool unit_connected(uint32_t index, uint32_t num_displays);

enum class LayoutStatus : uint8_t {
  Ok,
  Empty,             // no active screen
  TooManyScreens,    // an active screen at or above the unit count
  BadSize,           // a screen of zero size, or above the per-screen maximum
  BadPosition,       // a negative position, or an edge beyond SVGA_SCREEN_ROOT_LIMIT
  OverPrimaryMemory, // all screens together above MAX_PRIMARY_MEM
  OverBoundingBox,   // the bounding box above MAX_PRIMARY_MEM
};
const char* layout_status_name(LayoutStatus status);

// `screens` is indexed by unit.
[[nodiscard]] LayoutStatus check_layout(const VmwSvgaDisplayLimits& limits, ArrayView<const VmwSvgaScreen> screens);
// The bounding box of the active screens (from the desktop origin): max(x + width), max(y + height). 0 x 0 without one.
void bounding_box(ArrayView<const VmwSvgaScreen> screens, uint32_t* width, uint32_t* height);

// Whether one screen of width x height at the origin passes check_layout().
bool single_mode_fits(const VmwSvgaDisplayLimits& limits, uint32_t width, uint32_t height);

inline constexpr uint32_t kMaxListedModes = 32;
// The modes offered for a unit: the preferred size first (marked preferred), then the table's sizes that fit, largest first, each with the refresh
// of its made-up timing. Returns how many were written (at most `capacity`).
uint32_t list_modes(const VmwSvgaDisplayLimits& limits, uint32_t preferred_width, uint32_t preferred_height, MonitorMode* out, uint32_t capacity);

}  // namespace hardware::vmw_svga
