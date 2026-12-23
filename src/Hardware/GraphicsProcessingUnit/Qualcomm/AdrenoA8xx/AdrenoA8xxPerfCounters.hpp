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

// Performance counters of the A8xx (docs/Hardware/Qualcomm/AdrenoA8xx.PerfCounters.md, and AdrenoA8xx.md sections 8 "Power-up list" and 15
// "Performance counter flush"): counter n of a group is programmed by writing a countable to its select register (plus the group's select
// offset; BV groups share the BR array) through the group's pipe aperture, and to the same index of each per-slice select array; it is read as
// a 64-bit pair low word first, after a flush.
//
// Selects survive IFPC because each one is also appended to the dynamic part of the power-up list as a (PIPEID << 12, register, countable)
// triple, which the CP replays when GX comes back (AdrenoGmuPowerUpList::set_perfcounter, under the CP/host Peterson lock, with
// RBBM_PERFCTR_CNTL = 1 kept last). The CP does not replay the list after slumber: restore_after_power_up() writes every programmed select again
// from this object's record, then RBBM_PERFCTR_CNTL.
//
// The kernel keeps CP counter 0 (it counts cycles, select 1); it is refused here. Countables are checked against the companion's enumeration.
//
// Locking: the device serializes the calls (one perf-counter request at a time, from its thread); the aperture lock is taken inside.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPerfCounterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPowerUpList.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a8xx {

enum class PerfStatus : uint8_t {
  Ok,
  BadGroup,       // no such group
  BadCounter,     // counter index past the group's counters
  Reserved,       // a counter the kernel keeps
  BadCountable,   // not a countable of the group's enumeration
  NotProgrammed,  // release of a counter that holds no countable
  ListFailed,     // the power-up list refused the edit (see list_status())
  FlushTimeout,   // the counters did not flush within 100 ms
};
const char* perf_status_name(PerfStatus status);

// The index of the group named `name` (as in the companion: "CP", "BV_SP", ...).
Optional<uint32_t> find_perf_group(StringView name);
// Whether `countable` is listed for `group`.
bool countable_valid(const perf::PerfGroup& group, uint32_t countable);
// The CP_APERTURE_CNTL_HOST value a group's selects are written through, and the first word of its power-up-list triples.
constexpr uint32_t perf_aperture(const perf::PerfGroup& group) { return aperture_value(group.pipe, 0, false); }

class AdrenoA8xxPerfCounters {
 public:
  static constexpr uint32_t kMaxCounters = 32;   // per group, the generated table's largest is 24
  AdrenoA8xxPerfCounters(AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& map, adreno_gmu::AdrenoGmuPowerUpList& list,
                         driver::ITimeSource& time)
      : aperture_(aperture), map_(map), list_(list), time_(time) {}

  // Programs counter `counter` of group `group` with `countable` now and in the power-up list (GX must be on: the OOB GPU vote held).
  [[nodiscard]] PerfStatus program(uint32_t group, uint32_t counter, uint32_t countable);
  // Drops the counter from the power-up list (the select keeps its value until the next power collapse, which is harmless).
  [[nodiscard]] PerfStatus release(uint32_t group, uint32_t counter);
  // Flushes the per-slice deltas and reads the 64-bit value (low word first).
  [[nodiscard]] PerfStatus read(uint32_t group, uint32_t counter, uint64_t* value);
  // After a GPU power-up from slumber (hw_init done): every programmed select written again, then RBBM_PERFCTR_CNTL = 1. Returns the number of
  // counters restored.
  uint32_t restore_after_power_up();

  // The countable programmed in a counter, empty when none.
  Optional<uint32_t> programmed(uint32_t group, uint32_t counter) const;
  uint32_t programmed_count() const { return programmed_count_; }
  adreno_gmu::AdrenoGmuPowerUpList::Status list_status() const { return list_status_; }

 private:
  PerfStatus check(uint32_t group, uint32_t counter) const;
  void write_selects(AdrenoA8xxAperture::Scope& scope, const perf::PerfGroup& group, uint32_t counter, uint32_t countable);

  AdrenoA8xxAperture& aperture_;
  adreno_gmu::AdrenoGmuRegisterMap& map_;
  adreno_gmu::AdrenoGmuPowerUpList& list_;
  driver::ITimeSource& time_;
  // countable + 1 per counter, 0: not programmed.
  uint16_t record_[perf::kGroupCount][kMaxCounters] = {};
  uint32_t programmed_count_ = 0;
  adreno_gmu::AdrenoGmuPowerUpList::Status list_status_ = adreno_gmu::AdrenoGmuPowerUpList::Status::Ok;
};

}  // namespace hardware::adreno_a8xx
