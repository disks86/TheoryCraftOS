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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklFormat.hpp"

namespace hardware::intel_skl {

using format::ChannelType;
using format::FormatInfo;

const FormatInfo* find_format(uint32_t value) {
  uint32_t lo = 0;
  uint32_t hi = format::kFormatCount;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    const uint32_t v = format::kFormats[mid].value;
    if (v == value) return &format::kFormats[mid];
    if (v < value) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return nullptr;
}

uint16_t format_caps(const FormatInfo& info, bool low_power) {
  (void)low_power;   // see the header: no HDR ASTC row exists to add
  uint16_t caps = info.caps;
  // 11.3: ASTC 5x5 (LDR, sRGB and linear) renders wrongly on Gen9 and is not exposed.
  if (info.value == format::kAstcLdr2d5x5U8srgb || info.value == format::kAstcLdr2d5x5Flt16) caps = 0;
  return caps;
}

bool format_is_integer(const FormatInfo& info) {
  bool any = false;
  bool all = true;
  for (const format::Channel& c : info.channels) {
    if (c.type == ChannelType::None || c.type == ChannelType::Void) continue;
    const bool integer = c.type == ChannelType::Uint || c.type == ChannelType::Sint;
    any = true;
    all = all && integer;
  }
  return any && all;
}

}  // namespace hardware::intel_skl
