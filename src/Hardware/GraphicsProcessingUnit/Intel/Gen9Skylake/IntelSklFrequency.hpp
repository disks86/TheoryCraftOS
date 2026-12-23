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

// Clocks and frequencies of a Gen9 GT (docs/Hardware/Intel/Gen9Skylake.md 6.4, 15.3, 15.5):
//
//  - the command-streamer timestamp clock (15.5) through IntelMemClock, with the check against what user mode expects (12 MHz on big
//    core, 19.2 MHz on LP);
//  - the frequency units: every Gen9 part counts in 16.667 MHz units (MHz = value * 50 / 3); big core's RP_STATE_CAP fields and the
//    pcode replies are in 50 MHz units (times 3);
//  - the two pcode commands the GT part uses (6.4): 0x08 writes one entry of the ring/IA frequency table (big core), 0x1A reads the
//    efficient frequency (big core);
//  - the ring frequency table of 15.3: one 0x08 command per GPU frequency from the maximum down to the minimum.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

// 15.5.
struct IntelSklTimestamp {
  intel_mem::GtClock clock;       // the frequency the counters run at
  bool divide_logic = false;      // CTC_MODE bit 0: the display reference instead of the crystal
  bool as_expected = false;       // the frequency user mode's tables assume (features_of().expected_timestamp_khz)
};
// NoWake / Dead when CTC_MODE or TIMESTAMP_OVERRIDE cannot be read.
[[nodiscard]] intel_mem::MemStatus read_timestamp_clock(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity,
                                                        IntelSklTimestamp* out);

// 15.3: frequency units.
inline constexpr uint32_t kFrequencyScaler = 3;   // 50 MHz units to 16.667 MHz units
constexpr uint32_t frequency_mhz(uint32_t units) { return units * 50u / 3u; }
constexpr uint32_t units_from_50mhz(uint32_t value) { return value * kFrequencyScaler; }
constexpr uint32_t units_to_50mhz(uint32_t units) { return units / kFrequencyScaler; }

// 6.4: the two commands.
inline constexpr uint8_t kPcodeWriteMinFrequencyTable = 0x08;
inline constexpr uint8_t kPcodeReadEfficientFrequency = 0x1A;
// DATA0 of command 0x08: (ring << 16) | (ia << 8) | gpu, each in 50 MHz units.
constexpr uint32_t ring_frequency_entry(uint32_t gpu, uint32_t ia, uint32_t ring) {
  return ((ring & 0xFFu) << 16) | ((ia & 0xFFu) << 8) | (gpu & 0xFFu);
}

// Reads the efficient ("RPe") frequency with command 0x1A: bits 15:8 of the reply times 3, clamped to [min_units, max_units] (16.667 MHz
// units). Unsupported on LP (the command is big core's), IllegalData for min above max; the pcode status of a failed command otherwise.
[[nodiscard]] intel_mem::PcodeStatus read_efficient_frequency(intel_mem::IntelMemPcode& pcode, const IntelSklIdentity& identity,
                                                              uint32_t min_units, uint32_t max_units, uint32_t* rpe_units);

// The ring frequency table (big core only, 15.3): for each GPU frequency from max down to min in 50 MHz units (the 16.667 MHz limits
// divided by 3), command 0x08 with gpu = ring = that value and ia = 0. Stops at the first failure and returns its status; `*written`
// gets the number of entries sent. Unsupported on LP; IllegalData for min above max.
[[nodiscard]] intel_mem::PcodeStatus write_ring_frequency_table(intel_mem::IntelMemPcode& pcode, const IntelSklIdentity& identity,
                                                                uint32_t min_units, uint32_t max_units, uint32_t* written = nullptr);

}  // namespace hardware::intel_skl
