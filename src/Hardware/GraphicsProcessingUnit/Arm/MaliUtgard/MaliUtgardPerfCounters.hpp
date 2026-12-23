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

// The hardware performance counters of the GP, the PPs and the L2 caches (docs/Hardware/Arm/MaliUtgard.md 5.1, 5.2, 5.4, 16 and 18 item 11;
// the events in MaliUtgard.Counters.md). Each of those units has two counters.
//
//   GP and PP: select the event in PERF_CNT_n_SRC, then write 1 to PERF_CNT_n_ENABLE (5.1); VALUE is read after the job. The device programs the two
//   counters of the job's processors before each start and reads and switches them off when the job ends, so the value read is the job's count (the
//   vendor driver reads it the same way; whether the hardware restarts the count at the start or at the enable is not documented, see the status file).
//   L2: PERFCNT_SRCn selects the event, 0 is "off"; writing 0 to PERFCNT_VALn restarts the count (5.4). The L2 counters run freely: the device reads
//   them, adds them to 64-bit totals and restarts them.
//
// Counter limits are never programmed: the limit-enable bit's position is unknown (19), and a counter with no limit is switched off by its enable alone.
// The two-write order of GX525 erratum 548681 (limit enable first, then enable) only concerns a counter whose limit is enabled, which this driver never
// does; switch_off() writes the enable only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::mali_utgard {

enum class CounterUnit : uint8_t { Gp, Pp, L2 };

inline constexpr uint16_t kCounterOff = 0x100;   // no event on this counter (event numbers are 8 bits)

// The two counters of one kind of unit: an event number from MaliUtgard.Counters.md, or kCounterOff.
struct CounterPair {
  uint16_t event[2] = {kCounterOff, kCounterOff};
  bool any() const { return event[0] != kCounterOff || event[1] != kCounterOff; }
};

// What every GP, PP and L2 counter counts.
struct CounterSelection {
  CounterPair gp, pp, l2;
};

// Whether `event` is one of the unit's events in MaliUtgard.Counters.md (L2: the two clock counts, or a port event at the master port, all slave
// ports or one of the five slave ports, where hit, miss and invalidate events exist for slave ports only). kCounterOff is always valid.
bool counter_event_valid(CounterUnit unit, uint16_t event);
// Every event of the selection valid.
bool counter_selection_valid(const CounterSelection& selection);

// The GP's or a PP's counter registers (5.1, 5.2).
class MaliUtgardProcessorCounters {
 public:
  // `unit` is the GP's window or a PP's own window.
  MaliUtgardProcessorCounters(driver::IRegisterSpace& unit, CounterUnit kind) : unit_(unit), kind_(kind) {}
  // For each counter: an event is selected (SRC) and then enabled (ENABLE = 1); a counter that is off is disabled (ENABLE = 0).
  void program(const CounterPair& pair);
  // The values of the enabled counters (0 for a counter that is off).
  void read(const CounterPair& pair, uint32_t out[2]);
  // ENABLE = 0 for every counter of `pair` that was on.
  void switch_off(const CounterPair& pair);

 private:
  uint32_t enable_register(uint32_t n) const;
  uint32_t source_register(uint32_t n) const;
  uint32_t value_register(uint32_t n) const;
  driver::IRegisterSpace& unit_;
  CounterUnit kind_;
};

// An L2 cache's counter registers (5.4).
class MaliUtgardL2Counters {
 public:
  explicit MaliUtgardL2Counters(driver::IRegisterSpace& l2) : l2_(l2) {}
  // PERFCNT_SRCn = the event (0 for kCounterOff), then PERFCNT_VALn = 0 (the count restarts).
  void program(const CounterPair& pair);
  // Reads the enabled counters into `out` and restarts them (VAL = 0); 0 for a counter that is off.
  void take(const CounterPair& pair, uint32_t out[2]);

 private:
  driver::IRegisterSpace& l2_;
};

}  // namespace hardware::mali_utgard
