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

// The clock limits and switching rules the dynamic power management applies to every requested state (docs/Hardware/AMD/
// SouthernSeaIslands.md section 16, "Clock limits applied by the dynamic power management code", and SouthernSeaIslands.Dpm.md 1.1 and
// 1.3 items 1 and 2):
//   - the board caps of Hainan and Oland (engine and memory clock, the amdgpu-only Oland 0x6611 revision 0x87 row with its TDP limits),
//     applied to every level that exceeds them;
//   - when memory-clock and engine-clock switching are disabled (several displays, a pixel clock above 297 MHz, a vertical blank too
//     short, Oland with more than one such display, UVD running);
//   - the memory-clock stutter threshold, with the Pitcairn 0x6819 GDDR5 quirk and the memory density it needs (MC_ARB_RAMCFG and MC I/O
//     debug register 0xB).
// Clocks are in 10 kHz units, as the PowerPlay tables and the drivers keep them. No state: pure functions, except the density read.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// Which driver's rules: the two differ only in the Oland 0x6611 revision 0x87 row (amdgpu's).
enum class DpmRules : uint8_t { Radeon, Amdgpu };

struct DpmBoardCaps {
  uint32_t max_sclk_10khz = 0;     // 0: no cap
  uint32_t max_mclk_10khz = 0;
  bool tdp_override = false;       // the TDP limits below replace the PowerPlay table's
  uint32_t tdp_limit_w = 0;
  uint32_t near_tdp_limit_w = 0;
};
// Section 16 rows in table order (a later row that matches replaces the earlier one's values). Every other chip: no cap.
DpmBoardCaps dpm_board_caps(Chip chip, uint16_t device, uint8_t revision, DpmRules rules);

// One performance level as the caps and switching rules see it.
struct DpmLevelClocks {
  uint32_t sclk_10khz = 0;
  uint32_t mclk_10khz = 0;
};
// Every level's engine and memory clock lowered to the caps where it exceeds them; returns how many levels changed.
uint32_t apply_board_caps(ArrayView<DpmLevelClocks> levels, const DpmBoardCaps& caps);

// Section 16: the display configuration at a state change.
inline constexpr uint32_t kHighPixelClockKhz = 297000;   // "a pixel clock above 297 MHz"
struct DpmDisplayConfig {
  uint32_t active_displays = 0;
  uint32_t high_pixel_clock_displays = 0;   // displays above kHighPixelClockKhz
  bool vblank_too_short = false;            // a vertical blank too short for a memory clock change
};
// The displays of a set of active pixel clocks (kHz; 0 = CRTC off) that count as high.
uint32_t high_pixel_clock_count(ArrayView<const uint32_t> pixel_clocks_khz);

struct DpmSwitching {
  bool mclk = true;   // memory clock switching allowed (otherwise the highest memory clock is kept)
  bool sclk = true;   // engine clock switching allowed
};
// Section 16 and Dpm.md 1.3 item 2: memory-clock switching off with more than one active display, any high-pixel-clock display or a
// short vertical blank; on Oland also engine-clock switching with more than one high-pixel-clock display; both off while UVD runs.
DpmSwitching dpm_switching(Chip chip, const DpmDisplayConfig& display, bool uvd_active);

// Dpm.md 1.1: the strobe / stutter threshold default.
inline constexpr uint32_t kMclkThreshold10khz = 40000;
// Section 16: the memory density (1 << (rows + columns - 20 + banks)) * width from MC_ARB_RAMCFG (rows bits 5:3 + 10, columns bits 7:6
// + 8, banks bits 1:0 + 2) and MC I/O debug register 0xB (bit 1: width 16, else 32).
inline constexpr uint32_t kMcIoDebugWidthIndex = 0xB;
uint32_t memory_density(uint32_t mc_arb_ramcfg, uint32_t io_debug_0b);
// Reads both registers (the I/O debug register through the MC_SEQ_IO_DEBUG pair). False when the pair is not available.
[[nodiscard]] bool read_memory_density(AmdSiRegisterAccess& access, uint32_t* density);
// The memory-clock stutter threshold: 0 when stutter mode is not used, or on device 0x6819 with GDDR5 (MC_SEQ_MISC0 bits 31:28 = 5),
// memory vendor 3 (bits 11:8), revision 1 (bits 15:12) and density 0x400; else 40000.
uint32_t mclk_stutter_threshold(uint16_t device, uint32_t mc_seq_misc0, uint32_t density, bool stutter_mode);

}  // namespace hardware::amd_si
