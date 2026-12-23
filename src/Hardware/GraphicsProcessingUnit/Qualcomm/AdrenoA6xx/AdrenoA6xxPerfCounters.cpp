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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPerfCounters.hpp"

namespace hardware::adreno_a6xx {

using adreno_cs::WriterError;

namespace {

constexpr uint32_t kCounterStride = 2;   // 64-bit counters: low, high

// The first slot of each group in PerfCounterAllocator::slots_.
struct SlotBases {
  uint32_t base[kPerfGroupCount] = {};
  uint32_t total = 0;
};
constexpr SlotBases slot_bases() {
  SlotBases b;
  for (uint32_t i = 0; i < kPerfGroupCount; ++i) {
    b.base[i] = b.total;
    b.total += perf::kGroups[i].counters;
  }
  return b;
}
constexpr SlotBases kSlotBases = slot_bases();
static_assert(kSlotBases.total == PerfCounterAllocator::kTotalCounters, "kTotalCounters must match the generated groups");

constexpr uint32_t index_of(perf::GroupId id) { return static_cast<uint32_t>(id); }

bool counter_valid(perf::GroupId id, uint32_t counter) {
  const perf::Group* g = perf_group(id);
  return g != nullptr && counter < g->counters;
}

}  // namespace

const perf::Group* perf_group(perf::GroupId id) {
  const uint32_t i = index_of(id);
  return i < kPerfGroupCount ? &perf::kGroups[i] : nullptr;
}

Optional<perf::GroupId> perf_group_by_name(StringView name) {
  for (uint32_t i = 0; i < kPerfGroupCount; ++i) {
    if (StringView(perf::kGroups[i].name).equals(name)) return static_cast<perf::GroupId>(i);
  }
  return {};
}

const perf::Countable* perf_countable(perf::GroupId id, uint16_t value) {
  const perf::Group* g = perf_group(id);
  if (g == nullptr) [[unlikely]] return nullptr;
  // The lists are in value order: a binary search.
  uint64_t lo = 0, hi = g->countables.size();
  while (lo < hi) {
    const uint64_t mid = lo + (hi - lo) / 2;
    const uint16_t v = g->countables[mid].value;
    if (v == value) return &g->countables[mid];
    if (v < value) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return nullptr;
}

const perf::Countable* perf_countable_by_name(perf::GroupId id, StringView name) {
  const perf::Group* g = perf_group(id);
  if (g == nullptr) [[unlikely]] return nullptr;
  for (const perf::Countable& c : g->countables) {
    if (StringView(c.name).equals(name)) return &c;
  }
  return nullptr;
}

Optional<uint32_t> perf_select_register(perf::GroupId id, uint32_t counter) {
  if (!counter_valid(id, counter)) [[unlikely]] return {};
  return perf_group(id)->select_reg + counter;
}

Optional<uint32_t> perf_counter_register(perf::GroupId id, uint32_t counter) {
  if (!counter_valid(id, counter)) [[unlikely]] return {};
  return perf_group(id)->counter_reg + counter * kCounterStride;
}

// ---- Allocator ----

PerfCounterAllocator::PerfCounterAllocator() {
  // CP counter 0: the kernel's always-count cycle stamp, pinned with one user that is never released.
  Slot* cp0 = slot(perf::GroupId::Cp, 0);
  cp0->countable = kPerfCpAlwaysCount;
  cp0->users = 1;
}

PerfCounterAllocator::Slot* PerfCounterAllocator::slot(perf::GroupId id, uint32_t counter) {
  if (!counter_valid(id, counter)) [[unlikely]] return nullptr;
  return &slots_[kSlotBases.base[index_of(id)] + counter];
}

const PerfCounterAllocator::Slot* PerfCounterAllocator::slot(perf::GroupId id, uint32_t counter) const {
  if (!counter_valid(id, counter)) [[unlikely]] return nullptr;
  return &slots_[kSlotBases.base[index_of(id)] + counter];
}

Optional<uint32_t> PerfCounterAllocator::acquire(perf::GroupId id, uint16_t countable) {
  const perf::Group* g = perf_group(id);
  if (g == nullptr || perf_countable(id, countable) == nullptr) [[unlikely]] return {};
  Slot* base = &slots_[kSlotBases.base[index_of(id)]];
  // A counter already counting it is shared.
  for (uint32_t c = 0; c < g->counters; ++c) {
    if (base[c].users != 0 && base[c].countable == countable) {
      if (base[c].users == UINT16_MAX) [[unlikely]] return {};
      ++base[c].users;
      return c;
    }
  }
  for (uint32_t c = 0; c < g->counters; ++c) {
    if (base[c].users == 0) {
      base[c].countable = countable;
      base[c].users = 1;
      return c;
    }
  }
  return {};   // every counter of the group is taken: a normal outcome when user space asks for too many
}

bool PerfCounterAllocator::release(perf::GroupId id, uint32_t counter) {
  Slot* s = slot(id, counter);
  if (s == nullptr || s->users == 0) [[unlikely]] return false;
  const bool pinned = id == perf::GroupId::Cp && counter == 0;
  if (pinned && s->users == 1) [[unlikely]] return false;
  --s->users;
  return true;
}

Optional<uint16_t> PerfCounterAllocator::countable_of(perf::GroupId id, uint32_t counter) const {
  const Slot* s = slot(id, counter);
  if (s == nullptr || s->users == 0) return {};
  return s->countable;
}

uint32_t PerfCounterAllocator::users(perf::GroupId id, uint32_t counter) const {
  const Slot* s = slot(id, counter);
  return s == nullptr ? 0 : s->users;
}

uint32_t PerfCounterAllocator::free_counters(perf::GroupId id) const {
  const perf::Group* g = perf_group(id);
  if (g == nullptr) [[unlikely]] return 0;
  const Slot* base = &slots_[kSlotBases.base[index_of(id)]];
  uint32_t n = 0;
  for (uint32_t c = 0; c < g->counters; ++c) n += base[c].users == 0;
  return n;
}

// ---- Command stream ----

void emit_perf_select(StreamWriter& out, perf::GroupId id, uint32_t counter, uint16_t countable) {
  if (!out.ok()) [[unlikely]] return;
  const Optional<uint32_t> reg = perf_select_register(id, counter);
  const bool pinned = id == perf::GroupId::Cp && counter == 0;
  if (!reg || perf_countable(id, countable) == nullptr || (pinned && countable != kPerfCpAlwaysCount)) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  out.wait_for_idle();
  out.write_register(*reg, countable);
}

void emit_perf_read(StreamWriter& out, perf::GroupId id, uint32_t counter, uint64_t address, bool accumulate) {
  if (!out.ok()) [[unlikely]] return;
  const Optional<uint32_t> reg = perf_counter_register(id, counter);
  if (!reg || address == 0 || (address & 7) != 0) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.reg_to_mem(*reg, kCounterStride, address, true, accumulate);
}

}  // namespace hardware::adreno_a6xx
