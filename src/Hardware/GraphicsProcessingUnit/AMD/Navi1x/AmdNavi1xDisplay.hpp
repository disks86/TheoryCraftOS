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

// The Navi1x side of the display (docs/Hardware/AMD/Navi1x.md section 12): the display-mode-library constants of the chip (the IP
// parameters and SoC bounding box of Navi1x.DisplayBoundingBox.md, chosen by chip) and their start-up adjustment with the clocks the SMU
// reports (steps 1 to 4 of section 12). The DCN 2.0 programming itself is DisplayCore's.
//
// Integer arithmetic only (the kernel has no floating point): parameters x 1000, clocks in kHz, the memory transfer rate in
// thousandths of MT/s (AmdNavi1xDisplayTables.hpp). Pure functions; nothing is kept.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplayTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// Section 12: display interrupts arrive through the IH ring with client id DCE.
inline constexpr uint32_t kDisplayIhClient = 0x04;

// Step 1: the SMU reports at most 8 memory-clock levels.
inline constexpr uint32_t kDisplayMaxMemoryLevels = 8;
// The clock states a bounding box can hold: one per memory level plus the extra copy of the highest (step 2).
inline constexpr uint32_t kDisplayMaxClockStates = kDisplayMaxMemoryLevels + 1;

// What the SMU reported (step 1), in kHz. `memory_levels` 0: the level query failed or was not made; `have_maxima` false: the
// maximum-sustainable query failed or was not made. A maximum of 0 is "not reported".
struct DisplaySmuClocks {
  uint32_t memory_levels = 0;
  uint32_t memory_level_khz[kDisplayMaxMemoryLevels] = {};
  bool have_maxima = false;
  uint32_t max_dcfclk_khz = 0, max_socclk_khz = 0, max_dispclk_khz = 0, max_dppclk_khz = 0, max_phyclk_khz = 0;
  uint32_t max_dscclk_khz = 0, max_fabricclk_khz = 0, max_memclk_khz = 0;
};

// How the clock states were made.
enum class DisplayClockSource : uint8_t {
  kDefaults,   // neither answer: the bounding box's default states as they are
  kRebuilt,    // step 2: one state per memory level (both answers)
  kCapped,     // step 3: the defaults capped at the maxima (maxima only)
};

// The adjusted constants of one chip.
struct DisplayBoundingBox {
  int64_t ip[dml::kIpParams] = {};
  int64_t soc[dml::kSocValues] = {};          // kNumStates follows num_states (x 1000)
  dml::ClockState states[kDisplayMaxClockStates] = {};
  uint32_t num_states = 0;                    // the library's state count; states[num_states] is the extra copy of the highest
  DisplayClockSource source = DisplayClockSource::kDefaults;

  int64_t ip_value(dml::IpParam p) const { return ip[static_cast<uint32_t>(p)]; }
  int64_t soc_value(dml::SocValue v) const { return soc[static_cast<uint32_t>(v)]; }
};

// Section 12: the minimum DCF clock of step 2 (310 MHz on Navi 12, 506 MHz otherwise), in kHz.
uint32_t display_min_dcfclk_khz(Chip chip);

// The bounding box of the chip with its default clock states (Navi 10: dcn2_0_ip/dcn2_0_soc, Navi 14: the nv14 sets, Navi 12:
// dcn2_0_ip/dcn2_0_nv12_soc), step 4 applied. Empty for Cyan Skillfish: the document gives no DCN 2.0.3 constants.
Optional<DisplayBoundingBox> display_default_bounding_box(const ChipInfo& chip);

// Steps 1 to 4: the bounding box adjusted with what the SMU reported. Empty for Cyan Skillfish, or when `smu` reports more memory
// levels than step 1 allows.
[[nodiscard]] Optional<DisplayBoundingBox> display_bounding_box(const ChipInfo& chip, const DisplaySmuClocks& smu);

// --- 7.2 step 14 (DisplayCore.md): the watermark-range sets told to the SMU at start-up.
//
// The document gives the table (Watermarks_t of Navi1x.Smu.md: WatermarkRow[WM_SOCCLK and WM_DCEFCLK][4]) but not its contents; they are
// taken from the reference driver as a fact (status file, open gaps): with one clock state, one reader set unconstrained on both clocks;
// otherwise one reader set per state (at most 4), each over the whole DCEF range and the memory clocks of its state, from just above the
// previous state's (dram_speed_mts / 16 + 1 MHz) to its own (dram_speed_mts / 16), the first starting at 0 and the last open-ended (0xFFFF).
// One writer set, unconstrained. Reader set i goes to row DCEFCLK i (MinClock/MaxClock = DCEF, MinUclk/MaxUclk = memory), writer set i
// to row SOCCLK i (the clocks the other way round); WmSetting = the set's instance. Rows not given stay 0.
inline constexpr uint16_t kWmUnconstrainedMin = 0, kWmUnconstrainedMax = 0xFFFF;
inline constexpr uint32_t kWmMaxSets = 4;
struct DisplayWatermarkSet {
  uint8_t instance = 0;
  uint16_t min_drain_mhz = 0, max_drain_mhz = 0;   // the consumer's clock (DCEF for readers)
  uint16_t min_fill_mhz = 0, max_fill_mhz = 0;     // the producer's clock (memory for readers)
};
struct DisplayWatermarkRanges {
  uint32_t readers = 0, writers = 0;
  DisplayWatermarkSet reader[kWmMaxSets];
  DisplayWatermarkSet writer[kWmMaxSets];
};
DisplayWatermarkRanges display_watermark_ranges(const DisplayBoundingBox& box);
// The Watermarks_t bytes of `ranges` (exactly smu::watermarks::kBytes). False for a wrong size or more sets than NUM_WM_RANGES.
[[nodiscard]] bool display_watermark_table(const DisplayWatermarkRanges& ranges, ByteView out);

// The clocks a lit display asks the SMU for a hard minimum of (DisplayCore.md 15.1: on DCN 2.0 the display's clock requests go through
// the SMU driver; PPCLK_DCEFCLK, _DISPCLK, _PIXCLK, _PHYCLK of Navi1x.Smu.md).
enum class DisplaySmuClock : uint8_t { kDcefclk, kDispclk, kPixclk, kPhyclk };

// What the SMU answers for the display (implemented by AmdNavi1xPower).
class IAmdNavi1xDisplaySmu {
 public:
  [[nodiscard]] virtual amd_fw::SmuStatus display_clocks(DisplaySmuClocks* out) = 0;
  [[nodiscard]] virtual amd_fw::SmuStatus write_watermarks(ConstByteView table) = 0;
  // SetHardMinByFreq (clock id << 16 | MHz). NotSupported when the clock's DPM feature does not run: the clock then stays at its boot
  // frequency and no minimum can be asked for.
  [[nodiscard]] virtual amd_fw::SmuStatus display_hard_min(DisplaySmuClock clock, uint32_t mhz) = 0;
  // NumOfDisplays: the number of lit displays (the SMU avoids memory-clock switches that a display cannot hide).
  [[nodiscard]] virtual amd_fw::SmuStatus display_count(uint32_t displays) = 0;

 protected:
  IAmdNavi1xDisplaySmu() = default;
  ~IAmdNavi1xDisplaySmu() = default;
};

}  // namespace hardware::amd_navi1x
