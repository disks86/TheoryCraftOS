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

// The clocks of the two latency watermarks (docs/Hardware/AMD/SouthernSeaIslands.md section 12.1): watermark A uses the highest DPM
// state's engine and memory clock, watermark B the lowest; the DPM clocks are in 10 kHz units and are multiplied by 10 to kHz; without
// DPM both use the current clocks. The result goes into BandwidthInputs::high / low of AmdSiDisplayBandwidth.
//
// The sources:
//   - a state given as its performance levels in the PowerPlay order (lowest first): A from the last level, B from the first, as the
//     drivers' get_sclk / get_mclk (low) take them;
//   - Kaveri / Kabini / Mullins (AmdSiKvDpm): the engine clocks of the adjusted state's levels; the APUs have no memory-clock levels, so
//     both watermarks use the boot UMA clock of IntegratedSystemInfo (Dpm.md section 6.1), the only system-memory clock the platform facts
//     give;
//   - GFX7 discrete (AmdSiCiDpm tables): the lowest and the highest enabled level of the engine and of the memory DPM table, the range
//     the SMC moves between;
//   - no DPM: the current clocks (the video BIOS's FirmwareInfo default engine and memory clock, the clocks ASIC_Init set).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDisplayBandwidth.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmLimits.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiKvDpm.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// One performance level's clocks, 10 kHz units: DpmLevelClocks of AmdSiDpmLimits.hpp.

// The two watermarks' clocks in kHz.
struct WatermarkClocks {
  BandwidthClocks high;   // watermark A
  BandwidthClocks low;    // watermark B
};

enum class BandwidthClockStatus : uint8_t {
  Ok,
  NoLevels,    // a state without levels, a KV state that was never set, a CI table with no enabled engine or memory level
  ZeroClock,   // a clock of 0 among those chosen (program_display_bandwidth would refuse it as BadClocks)
  TooLarge,    // a clock whose kHz value does not fit 32 bits (above 429 496 729 in 10 kHz units)
};
const char* bandwidth_clock_status_name(BandwidthClockStatus status);

// 10 kHz to kHz; false when the result does not fit 32 bits.
[[nodiscard]] bool dpm_clock_to_khz(uint32_t clock_10khz, uint32_t* khz);

// A state's levels, lowest first. `out` is written only on Ok.
[[nodiscard]] BandwidthClockStatus watermark_clocks_from_levels(ArrayView<const DpmLevelClocks> levels, WatermarkClocks* out);
// Without DPM: both watermarks from the current clocks (10 kHz units).
[[nodiscard]] BandwidthClockStatus watermark_clocks_current(uint32_t sclk_10khz, uint32_t mclk_10khz, WatermarkClocks* out);
// The APUs: the adjusted state's engine clocks (its first and last level) with the boot UMA clock for both.
[[nodiscard]] BandwidthClockStatus watermark_clocks_kv(const KvAdjustedState& state, const KvPlatform& platform, WatermarkClocks* out);
// GFX7 discrete: the lowest and highest enabled engine and memory levels of the DPM tables.
[[nodiscard]] BandwidthClockStatus watermark_clocks_ci(const CiTables& tables, WatermarkClocks* out);

// The BandwidthInputs of 12.1 from the display clock, MC_SHARED_CHMAP and the watermark clocks.
constexpr BandwidthInputs bandwidth_inputs(uint32_t dispclk_khz, uint32_t mc_shared_chmap, const WatermarkClocks& clocks) {
  BandwidthInputs in;
  in.dispclk_khz = dispclk_khz;
  in.mc_shared_chmap = mc_shared_chmap;
  in.high = clocks.high;
  in.low = clocks.low;
  return in;
}

}  // namespace hardware::amd_si
