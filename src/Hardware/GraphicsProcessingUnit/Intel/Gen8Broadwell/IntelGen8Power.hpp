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

// Power and frequency facts of docs/Hardware/Intel/Gen8Broadwell.md 4.3 and 15.2 that the Gen8 unit hands to the memory-and-submission
// unit: the 12.5 MHz command-streamer clock (the RPS evaluation intervals count in units of 16 of its ticks), and the RPS configuration
// of a Gen8 part (Cherryview: the IOSF sideband and the total EU count that selects the RP0 field of Punit register 0x136).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"

namespace hardware::intel_gen8 {

inline constexpr uint64_t kGen8TimestampMilliHz = 12'500'000'000ull;   // 12.5 MHz, 80 ns (4.3)
inline constexpr uint8_t kPcodeReadEfficientFrequency = 0x1a;           // 6.4: the only pcode command the render side needs

constexpr intel_mem::GtClock gen8_timestamp_clock() { return intel_mem::GtClock{kGen8TimestampMilliHz}; }

// The RPS configuration of 15.2 for `device`: the clock above, 95 % / 85 % thresholds, idle at the minimum. Cherryview needs `sideband`
// (the Punit and the CCK) and `eu_count`, the total EUs from the fuses (8, 12 or 16 select RP0's field; anything else the 16-EU field).
intel_mem::RpsConfig gen8_rps_config(const Gen8DeviceInfo& device, uint32_t eu_count, intel_mem::IIntelMemSideband* sideband);

}  // namespace hardware::intel_gen8
