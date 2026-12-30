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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmLimits.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {

namespace g6 = reg::gfx6;

namespace {

bool any_of(uint32_t value, ArrayView<const uint32_t> set) {
  bool found = false;
  for (const uint32_t candidate : set) found |= candidate == value;
  return found;
}

constexpr uint32_t kHainanCapDevices[] = {0x6660, 0x6664, 0x6665, 0x6667, 0x666F};
constexpr uint32_t kHainanCapRevisions[] = {0x81, 0xC3};
constexpr uint32_t kOlandCapRevisions[] = {0xC7, 0x80, 0x81, 0x83, 0x87};
constexpr uint32_t kOlandCapDevices[] = {0x6604, 0x6605};

// Section 16's values (10 kHz).
constexpr uint32_t k750Mhz = 75000, k600Mhz = 60000, k800Mhz = 80000, k950Mhz = 95000, k780Mhz = 78000;
constexpr uint32_t kOland6611TdpW = 32, kOland6611NearTdpW = 28;

constexpr uint32_t kMemoryGddr5 = 5;
constexpr uint32_t kStutterQuirkDevice = 0x6819, kStutterQuirkVendor = 3, kStutterQuirkRevision = 1, kStutterQuirkDensity = 0x400;

}  // namespace

DpmBoardCaps dpm_board_caps(Chip chip, uint16_t device, uint8_t revision, DpmRules rules) {
  DpmBoardCaps caps;
  if (chip == Chip::Hainan) {
    if (any_of(revision, ArrayView<const uint32_t>(kHainanCapRevisions)) || any_of(device, ArrayView<const uint32_t>(kHainanCapDevices))) {
      caps.max_sclk_10khz = k750Mhz;
    }
    if (revision == 0xC3 || device == 0x6665) {
      caps.max_sclk_10khz = k600Mhz;
      caps.max_mclk_10khz = k800Mhz;
    }
    if (device == 0x666F && revision == 0x00) {
      caps.max_sclk_10khz = k800Mhz;
      caps.max_mclk_10khz = k950Mhz;
    }
  } else if (chip == Chip::Oland) {
    const bool amdgpu_6611 = rules == DpmRules::Amdgpu && device == 0x6611 && revision == 0x87;
    if (amdgpu_6611) {
      caps.max_sclk_10khz = k780Mhz;
      caps.tdp_override = true;
      caps.tdp_limit_w = kOland6611TdpW;
      caps.near_tdp_limit_w = kOland6611NearTdpW;
    } else if (any_of(revision, ArrayView<const uint32_t>(kOlandCapRevisions)) || any_of(device, ArrayView<const uint32_t>(kOlandCapDevices))) {
      caps.max_sclk_10khz = k750Mhz;
    }
  }
  return caps;
}

uint32_t apply_board_caps(ArrayView<DpmLevelClocks> levels, const DpmBoardCaps& caps) {
  // 0 means "no cap": the ternary turns it into the largest value so the compare below never lowers a clock (branch-free min).
  const uint32_t sclk_cap = caps.max_sclk_10khz != 0 ? caps.max_sclk_10khz : 0xFFFFFFFFu;
  const uint32_t mclk_cap = caps.max_mclk_10khz != 0 ? caps.max_mclk_10khz : 0xFFFFFFFFu;
  uint32_t changed = 0;
  for (DpmLevelClocks& level : levels) {
    const bool over = (level.sclk_10khz > sclk_cap) | (level.mclk_10khz > mclk_cap);
    changed += over;
    level.sclk_10khz = level.sclk_10khz < sclk_cap ? level.sclk_10khz : sclk_cap;
    level.mclk_10khz = level.mclk_10khz < mclk_cap ? level.mclk_10khz : mclk_cap;
  }
  return changed;
}

uint32_t high_pixel_clock_count(ArrayView<const uint32_t> pixel_clocks_khz) {
  uint32_t count = 0;
  for (const uint32_t clock : pixel_clocks_khz) count += clock > kHighPixelClockKhz;
  return count;
}

DpmSwitching dpm_switching(Chip chip, const DpmDisplayConfig& display, bool uvd_active) {
  DpmSwitching switching;
  const bool mclk_off = display.active_displays > 1 || display.high_pixel_clock_displays > 0 || display.vblank_too_short || uvd_active;
  const bool sclk_off = (chip == Chip::Oland && display.high_pixel_clock_displays > 1) || uvd_active;
  switching.mclk = !mclk_off;
  switching.sclk = !sclk_off;
  return switching;
}

uint32_t memory_density(uint32_t mc_arb_ramcfg, uint32_t io_debug_0b) {
  const uint32_t banks = (mc_arb_ramcfg & 0x3) + 2;
  const uint32_t rows = ((mc_arb_ramcfg >> 3) & 0x7) + 10;
  const uint32_t columns = ((mc_arb_ramcfg >> 6) & 0x3) + 8;
  const uint32_t width = (io_debug_0b & 0x2) != 0 ? 16 : 32;
  // rows + columns + banks is 20 to 33, so the shift is 0 to 13: no underflow, no overflow.
  return (1u << (rows + columns + banks - 20)) * width;
}

bool read_memory_density(AmdSiRegisterAccess& access, uint32_t* density) {
  if (!density) [[unlikely]] return false;
  uint32_t io_debug = 0;
  if (!access.indirect_read(IndirectSpace::McIoDebug, kMcIoDebugWidthIndex, &io_debug)) [[unlikely]] return false;
  *density = memory_density(access.read(g6::kMcArbRamcfg), io_debug);
  return true;
}

uint32_t mclk_stutter_threshold(uint16_t device, uint32_t mc_seq_misc0, uint32_t density, bool stutter_mode) {
  const bool quirk = device == kStutterQuirkDevice && (mc_seq_misc0 >> 28) == kMemoryGddr5 &&
                     ((mc_seq_misc0 >> 8) & 0xF) == kStutterQuirkVendor && ((mc_seq_misc0 >> 12) & 0xF) == kStutterQuirkRevision &&
                     density == kStutterQuirkDensity;
  return stutter_mode && !quirk ? kMclkThreshold10khz : 0;
}

}  // namespace hardware::amd_si
