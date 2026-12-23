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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Clocks.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IIntelMemSideband;
using intel_mem::MemStatus;

uint32_t byt_hpll_vco_khz(uint32_t cck_fuse) {
  static constexpr uint32_t kVco[4] = {800000, 1600000, 2000000, 2400000};
  return kVco[cck_fuse & 3u];
}

MemStatus byt_divided_clock_khz(uint32_t value, uint32_t reference_khz, uint32_t* khz) {
  if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  if (reference_khz == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t divider = value & kCckDividerMask;
  // A divider change is in progress: the frequency is the old one or the new one, neither can be trusted yet.
  if (((value >> kCckDividerStatusShift) & kCckDividerMask) != divider) return MemStatus::Busy;
  const uint64_t twice = uint64_t{reference_khz} * 2;
  const uint64_t d = uint64_t{divider} + 1;
  *khz = static_cast<uint32_t>((twice + d / 2) / d);   // round to nearest
  return MemStatus::Ok;
}

MemStatus byt_read_divided_clock(IIntelMemSideband& sideband, uint32_t reg, uint32_t reference_khz, uint32_t* khz) {
  uint32_t value = 0;
  if (!sideband.read(IIntelMemSideband::Unit::Cck, reg, &value)) [[unlikely]] return MemStatus::Timeout;
  return byt_divided_clock_khz(value, reference_khz, khz);
}

MemStatus byt_read_clocks(IIntelMemSideband& sideband, BytClocks* out) {
  uint32_t fuse = 0;
  if (!sideband.read(IIntelMemSideband::Unit::Cck, kCckHpllFuse, &fuse)) [[unlikely]] return MemStatus::Timeout;
  if (fuse == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  BytClocks clocks;
  clocks.hpll_khz = byt_hpll_vco_khz(fuse);
  MemStatus s = byt_read_divided_clock(sideband, kCckCzClock, clocks.hpll_khz, &clocks.cz_khz);
  if (s != MemStatus::Ok) return s;
  s = byt_read_divided_clock(sideband, kCckGpllReference, clocks.cz_khz, &clocks.gpll_reference_khz);
  if (s != MemStatus::Ok) return s;
  *out = clocks;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
