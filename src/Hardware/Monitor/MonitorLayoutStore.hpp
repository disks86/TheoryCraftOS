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

// The monitor layout kept from one start to the next: for every monitor in the layout, who it is (its EDID's maker, product and serial numbers,
// else the connector it hangs on), its resolution and refresh rate, its scale, how it stands (rotation), its place on the desktop and whether it is
// the primary. encode_monitor_layout() writes it as text (what the desktop keeps in the system settings, "display"/"layout"); restore_monitor_layout()
// puts it back on the monitors that are there now.
//
// The text: a header line, a line per monitor of space-separated name=value fields, and a CRC-32 of everything before it, so that a value damaged on
// the disk is refused whole instead of giving a monitor a mode it cannot show:
//
//   tcos-monitor-layout 1
//   m id=DEL.A0C7.12345678.1A2B3C4D port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1
//   crc=89ABCDEF
//
// Putting it back goes through SystemMonitors' own checks: a resolution, rate or scale that the monitor or the device no longer offers is left as it
// is (the rest is restored). Places are put back only when every monitor in use now was in the saved layout (the same set of monitors, as on
// Windows) and they still touch without overlapping; otherwise the monitors keep the default row. The caller applies the result (apply()).
#pragma once
#include "Hardware/Monitor/SystemMonitors.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace hardware {

inline constexpr const char* kMonitorLayoutHeader = "tcos-monitor-layout 1";

// One monitor's saved settings, as read back.
struct SavedMonitor {
  char identity[48] = {};      // "DEL.A0C7.12345678.1A2B3C4D", or "port.HDMI-1" for a monitor without EDID
  char port[24] = {};          // the connector's name ("" when it had none)
  int32_t x = 0, y = 0;
  uint32_t width = 0, height = 0, refresh_millihz = 0, scale_percent = 100;
  MonitorRotation rotation = MonitorRotation::Rotate0;
  bool primary = false;
};

struct SavedLayout {
  SavedMonitor monitors[MonitorLayout::kMaxMonitors];
  uint32_t count = 0;
};

// Who a monitor is, as the layout keeps it ("" for an unknown id). Writes at most `out` bytes, NUL included; false if it does not fit.
[[nodiscard]] bool monitor_identity(const Monitor& monitor, ArrayView<char> out);

// The layout of the monitors as it is now (every monitor in the layout, plugged in or not). False if memory ran out.
[[nodiscard]] bool encode_monitor_layout(const SystemMonitors& monitors, String* out);

enum class LayoutParse : uint8_t { Ok, Empty, Damaged };
// Reads a saved layout. Damaged: a wrong header, a checksum that does not match, a line or field that does not read, a value out of range, too
// many monitors or one twice. Nothing of a damaged text is used.
[[nodiscard]] LayoutParse parse_monitor_layout(StringView text, SavedLayout* out);

struct LayoutRestore {
  enum class Status : uint8_t {
    Restored,   // every monitor in use was in it: all of it is back (places included)
    Partial,    // some monitors were known: their modes, scales and rotations are back, the places are the default row
    NoMatch,    // none of the monitors there now was in it: nothing changed
    Damaged,    // the text did not read: nothing changed
  };
  Status status = Status::NoMatch;
  uint32_t matched = 0;   // monitors in the layout that were found in the saved one
  uint32_t refused = 0;   // settings a monitor or the device would not take (a mode it no longer offers, ...)
};

// Puts a saved layout back on `monitors` (call apply() after). Changes nothing when the text is damaged or names none of the monitors.
LayoutRestore restore_monitor_layout(SystemMonitors& monitors, StringView text);

}  // namespace hardware
