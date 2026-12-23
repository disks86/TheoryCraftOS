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

// The Ethos-U performance counters (docs/Hardware/Arm/EthosU.md 5.3, 15.3): a cycle counter of 48 bits and 4 (U55, U65) or 8 (U85) event counters of
// 32 bits, in a block at the register base (U55, U65) or base + 0x1000 (U85).
//
// A counter set is checked against the device (event numbers from the device's own list in EthosU.Registers.md section 4, at most PMCR.NUM_EVENT_CNT
// counters), started with the 15.3 sequence, and read into 64-bit software totals. Unlike Linux (section 16) the set is programmed again after every
// reset, which clears the PMU with every other register: EthosUCore::reset() calls restore().
//
// Not synchronized: the owner (EthosUDevice, or EthosUCore's caller) serializes the calls; none of them may run in the interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUIdentity.hpp"

namespace hardware::ethos_u {

inline constexpr uint32_t kMaxPmuCounters = 8;
// What the 15.3 sequence puts in PMCCNTR_CFG: start on event 0x11 (CYCLE, so the counter runs from the first cycle), stop on 0 (none).
inline constexpr uint32_t kPmuCycleConfig = 0x11;

enum class PmuError : uint8_t {
  None,
  TooManyCounters,   // more events than the device has counters
  UnknownEvent,      // an event number the device does not define (Linux checks only the highest number; this is stricter)
  NotAttached,
};

struct PmuCounterSet {
  uint16_t events[kMaxPmuCounters] = {};
  uint8_t count = 0;
};

class EthosUPmu {
 public:
  EthosUPmu() = default;
  EthosUPmu(const EthosUPmu&) = delete;
  EthosUPmu& operator=(const EthosUPmu&) = delete;

  // After identification: where the block is and how many counters the device has (PMCR.NUM_EVENT_CNT, read by the caller after a reset).
  void attach(driver::IRegisterSpace& registers, const Identity& identity, uint32_t counters);
  uint32_t counters() const { return counters_; }
  // Whether `event` is one of the device's event numbers.
  bool event_defined(uint16_t event) const;

  // Checks the set and makes it the one to count; the hardware is programmed by start(). The totals start from 0.
  [[nodiscard]] PmuError configure(const PmuCounterSet& set);
  // The 15.3 start sequence for the configured set: PMCR = CNT_EN, PMCCNTR_CFG = 0x11, PMEVTYPER[i], PMCNTENSET, then (P3, beyond Linux) PMOVSCLR and
  // PMINTSET with the same mask, and PMCR = CNT_EN | both resets.
  void start();
  // Reads every counter into the totals and resets the hardware counters, which keep counting. A counter that wrapped since the last collect (its
  // PMOVSSET flag, read before and after the counters) adds 2^32 (cycle counter: 2^48); the flags are cleared. start() enables the overflow interrupt of
  // every counter of the set, so the owner calls collect() when an interrupt shows STATUS.pmu_irq_raised, before a counter can wrap twice.
  void collect();
  // Overflows folded since configure().
  uint32_t overflows() const { return overflows_; }
  // The 15.3 stop: collect, PMCNTENCLR with the set's mask, PMINTCLR with it, PMCR = 0.
  void stop();
  // After a reset cleared the PMU: start() again if a set was running. The counts since the last collect() are gone with the reset.
  void restore();
  bool active() const { return active_; }

  uint64_t event_total(uint32_t index) const { return index < set_.count ? totals_[index] : 0; }
  uint64_t cycle_total() const { return cycles_; }
  const PmuCounterSet& set() const { return set_; }

  // The 48-bit cycle counter as it is now (high, low, high again: a carry between the two halves is not torn).
  uint64_t read_cycles();

 private:
  uint32_t offset(uint32_t u65_offset) const { return u65_offset + base_; }
  uint32_t enable_mask() const;

  driver::IRegisterSpace* registers_ = nullptr;
  Product product_ = Product::U65;
  uint32_t base_ = 0;
  uint32_t counters_ = 0;
  PmuCounterSet set_;
  uint64_t totals_[kMaxPmuCounters] = {};
  uint64_t cycles_ = 0;
  uint32_t overflows_ = 0;
  bool active_ = false;
};

}  // namespace hardware::ethos_u
