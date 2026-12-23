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

// Performance counters of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md section 5 and 18 item 14; the countable lists of
// AdrenoA6xx.CpAndDescriptors.md, generated into AdrenoA6xxPerfCounterTable.hpp): the groups and their countables, an allocator that hands
// out the counters of each group (one counter per countable, shared by everyone counting the same thing), and the command-stream writes that
// select a countable and copy a counter to memory.
//
// The counters run once RBBM_PERFCTR_CNTL = 1 (hw_init step 18). CP counter 0 belongs to the kernel: hw_init selects PERF_CP_ALWAYS_COUNT
// there and every submit reads it as the CP cycle stamp (10.2), so it is pinned to that countable; it can be shared for reading but never
// re-selected.
//
// The allocator is owned by one user (one command-stream builder); it takes no lock. A selection made through the command stream survives
// until another selection of that counter; the counter SRAM is reinitialised on a page-table switch unless the switch keeps counters (10.4),
// which is the kernel's decision, not this file's.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPerfCounterTable.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a6xx {

inline constexpr uint32_t kPerfGroupCount = static_cast<uint32_t>(perf::GroupId::Count);
inline constexpr uint16_t kPerfCpAlwaysCount = 0;   // PERF_CP_ALWAYS_COUNT

// The group's table row. Null for an id outside the table.
const perf::Group* perf_group(perf::GroupId id);
// The group whose block name (CP, RBBM, ... as perf::Group::name) is `name`.
[[nodiscard]] Optional<perf::GroupId> perf_group_by_name(StringView name);
// The countable with this value or this name in the group; null when the group has none.
const perf::Countable* perf_countable(perf::GroupId id, uint16_t value);
const perf::Countable* perf_countable_by_name(perf::GroupId id, StringView name);
// Dword offsets of counter `counter`'s select register and of its 64-bit counter (low dword; high = low + 1). Empty for a counter beyond the
// group.
[[nodiscard]] Optional<uint32_t> perf_select_register(perf::GroupId id, uint32_t counter);
[[nodiscard]] Optional<uint32_t> perf_counter_register(perf::GroupId id, uint32_t counter);

class PerfCounterAllocator {
 public:
  PerfCounterAllocator();

  // A counter of the group counting `countable`: the one already counting it (its user count goes up), otherwise a free one, lowest first.
  // Empty when the countable is not in the group's list, the group has no free counter, or the counter's user count would overflow.
  [[nodiscard]] Optional<uint32_t> acquire(perf::GroupId id, uint16_t countable);
  // Drops one user. False for a counter that is not in use or beyond the group; the pinned CP counter 0 is never freed (its extra users are).
  [[nodiscard]] bool release(perf::GroupId id, uint32_t counter);
  // What the counter counts, when it is in use.
  [[nodiscard]] Optional<uint16_t> countable_of(perf::GroupId id, uint32_t counter) const;
  uint32_t users(perf::GroupId id, uint32_t counter) const;
  uint32_t free_counters(perf::GroupId id) const;

  static constexpr uint32_t kTotalCounters = 125;   // the sum of the groups' counters (checked in the source)

 private:
  struct Slot {
    uint16_t countable = 0;
    uint16_t users = 0;   // 0: free
  };
  Slot* slot(perf::GroupId id, uint32_t counter);
  const Slot* slot(perf::GroupId id, uint32_t counter) const;

  Slot slots_[kTotalCounters];
};

// The select write of a counter in a command stream: CP_WAIT_FOR_IDLE (so draws in flight are counted under the old selection), then the
// select register. Refused (BadArgument): a counter beyond the group, a countable not in its list, CP counter 0 with anything other than
// PERF_CP_ALWAYS_COUNT.
void emit_perf_select(StreamWriter& out, perf::GroupId id, uint32_t counter, uint16_t countable);
// CP_REG_TO_MEM of the 64-bit counter to `address` (8-byte aligned; low dword first), with `accumulate` adding to what is there. Refused: a
// counter beyond the group, an unaligned or zero address.
void emit_perf_read(StreamWriter& out, perf::GroupId id, uint32_t counter, uint64_t address, bool accumulate = false);

}  // namespace hardware::adreno_a6xx
