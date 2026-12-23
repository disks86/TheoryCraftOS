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

// The command-streamer clock (docs/Hardware/Intel/MemoryAndSubmission.md 15.5): the frequency RING_TIMESTAMP, RING_CTX_TIMESTAMP and the
// RPS intervals count at, per generation, from the fixed values of the older parts or from CTC_MODE, GEN9_TIMESTAMP_OVERRIDE and RPM_CONFIG0.
//
// Frequencies are carried in millihertz so that G4x's 1024 ns tick (976562.5 Hz) is exact; nothing here uses floating point (the AArch64
// kernel has none).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

struct GtClock {
  uint64_t millihertz = 0;   // 0: not known

  bool valid() const { return millihertz != 0; }
  uint64_t hz() const { return millihertz / 1000; }
  // Clock ticks to nanoseconds and back (rounded down; no overflow for any tick count below 2^64).
  uint64_t ticks_to_ns(uint64_t ticks) const;
  uint64_t ns_to_ticks(uint64_t ns) const;
  // The RPS interval registers count in units of 16 ticks (15.5): microseconds to such units, rounded down.
  uint32_t us_to_rps_units(uint64_t us) const;
};

class IntelMemClock {
 public:
  static constexpr uint32_t kCtcMode = 0xa26c;
  static constexpr uint32_t kTimestampOverride = 0x44074;
  static constexpr uint32_t kRpmConfig0 = 0xd00;
  static constexpr uint32_t kCtcSourceDivide = 1u << 0;       // CTC_MODE bit 0: 1 = divide logic, 0 = crystal
  static constexpr uint64_t kIceLakeContextTimestampMilliHz = 13'750'000'000;

  // The clock of RING_TIMESTAMP and of the RPS intervals. `fsb_hz` is the front-side-bus frequency, needed on the 965G/GM only (it comes
  // from the host bridge, per-generation documents). Unsupported on gen 2 and 3 (the table starts at gen 4); BadArgument on the 965 without
  // `fsb_hz`; Invalid if RPM_CONFIG0 names a crystal the table does not list; Dead / NoWake if the registers cannot be read.
  [[nodiscard]] static MemStatus read(IntelMemUncore& uncore, GtClock* out, uint64_t fsb_hz = 0);
  // The clock of RING_CTX_TIMESTAMP: the same, except on gen 11 (Ice Lake: a fixed 13.75 MHz).
  [[nodiscard]] static MemStatus read_context(IntelMemUncore& uncore, GtClock* out, uint64_t fsb_hz = 0);

  // The gen 9+ decodes, for callers that already hold the register values.
  static uint64_t divide_logic_millihertz(uint32_t timestamp_override);
  // Crystal frequency in millihertz for RPM_CONFIG0 bits 5:3 (gen 11+); 0 for a value the table does not list.
  static uint64_t gen11_crystal_millihertz(uint32_t rpm_config0);
};

}  // namespace hardware::intel_mem
