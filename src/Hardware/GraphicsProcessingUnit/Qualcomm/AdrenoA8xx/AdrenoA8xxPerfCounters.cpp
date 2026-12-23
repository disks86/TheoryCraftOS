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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPerfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

namespace hardware::adreno_a8xx {

namespace {

using ListStatus = adreno_gmu::AdrenoGmuPowerUpList::Status;

// Every group's counters fit the record.
constexpr bool groups_fit() {
  for (const perf::PerfGroup& group : perf::kGroups)
    if (group.counters > AdrenoA8xxPerfCounters::kMaxCounters || group.countables >= sizeof(perf::kCountables) / sizeof(perf::kCountables[0]))
      return false;
  return true;
}
static_assert(groups_fit());

uint32_t select_register(const perf::PerfGroup& group, uint32_t counter) { return group.select + group.select_offset + counter; }

}  // namespace

const char* perf_status_name(PerfStatus status) {
  switch (status) {
    case PerfStatus::Ok: return "ok";
    case PerfStatus::BadGroup: return "no such counter group";
    case PerfStatus::BadCounter: return "no such counter in the group";
    case PerfStatus::Reserved: return "counter reserved by the kernel";
    case PerfStatus::BadCountable: return "countable not listed for the group";
    case PerfStatus::NotProgrammed: return "counter not programmed";
    case PerfStatus::ListFailed: return "power-up list edit failed";
    case PerfStatus::FlushTimeout: return "perf-counter flush timed out";
  }
  return "unknown";
}

Optional<uint32_t> find_perf_group(StringView name) {
  for (uint32_t i = 0; i < perf::kGroupCount; ++i)
    if (StringView(perf::kGroups[i].name) == name) return i;
  return {};
}

bool countable_valid(const perf::PerfGroup& group, uint32_t countable) {
  if (countable >= 256) [[unlikely]] return false;
  return ((perf::kCountables[group.countables].valid[countable / 64] >> (countable % 64)) & 1u) != 0;
}

PerfStatus AdrenoA8xxPerfCounters::check(uint32_t group, uint32_t counter) const {
  if (group >= perf::kGroupCount) [[unlikely]] return PerfStatus::BadGroup;
  const perf::PerfGroup& g = perf::kGroups[group];
  if (counter >= g.counters) [[unlikely]] return PerfStatus::BadCounter;
  if (((g.reserved_mask >> counter) & 1u) != 0) [[unlikely]] return PerfStatus::Reserved;
  return PerfStatus::Ok;
}

void AdrenoA8xxPerfCounters::write_selects(AdrenoA8xxAperture::Scope& scope, const perf::PerfGroup& group, uint32_t counter, uint32_t countable) {
  if (group.pipe == Pipe::None)
    scope.clear();
  else
    scope.select(group.pipe);
  scope.write(select_register(group, counter), countable);
  for (uint32_t i = 0; i < group.slice_select_count && i < 2; ++i) scope.write(group.slice_select[i] + group.select_offset + counter, countable);
}

PerfStatus AdrenoA8xxPerfCounters::program(uint32_t group, uint32_t counter, uint32_t countable) {
  const PerfStatus status = check(group, counter);
  if (status != PerfStatus::Ok) [[unlikely]] return status;
  const perf::PerfGroup& g = perf::kGroups[group];
  if (!countable_valid(g, countable)) [[unlikely]] return PerfStatus::BadCountable;
  const uint32_t aperture = perf_aperture(g);
  AdrenoA8xxAperture::Scope scope(aperture_);
  scope.clear();   // the list writes RBBM_PERFCTR_CNTL (global) with the first counter
  // The main select and each slice select are listed for replay after IFPC; the list's own register write is not used, so that this object
  // selects the aperture.
  const uint32_t selects = 1 + (g.slice_select_count < 2 ? g.slice_select_count : 2u);
  for (uint32_t i = 0; i < selects; ++i) {
    const uint32_t reg = i == 0 ? select_register(g, counter) : g.slice_select[i - 1] + g.select_offset + counter;
    list_status_ = list_.set_perfcounter(map_, time_, aperture, reg, countable, false);
    if (list_status_ != ListStatus::Ok) [[unlikely]] {
      // Undo what this call added, so the list and the record agree.
      for (uint32_t j = 0; j < i && record_[group][counter] == 0; ++j) {
        const uint32_t undo = j == 0 ? select_register(g, counter) : g.slice_select[j - 1] + g.select_offset + counter;
        (void)list_.remove_perfcounter(map_, time_, aperture, undo);
      }
      scope.clear();
      return PerfStatus::ListFailed;
    }
  }
  write_selects(scope, g, counter, countable);
  scope.clear();
  programmed_count_ += record_[group][counter] == 0;
  record_[group][counter] = static_cast<uint16_t>(countable + 1);
  return PerfStatus::Ok;
}

PerfStatus AdrenoA8xxPerfCounters::release(uint32_t group, uint32_t counter) {
  const PerfStatus status = check(group, counter);
  if (status != PerfStatus::Ok) [[unlikely]] return status;
  if (record_[group][counter] == 0) [[unlikely]] return PerfStatus::NotProgrammed;
  const perf::PerfGroup& g = perf::kGroups[group];
  const uint32_t aperture = perf_aperture(g);
  const uint32_t selects = 1 + (g.slice_select_count < 2 ? g.slice_select_count : 2u);
  PerfStatus result = PerfStatus::Ok;
  for (uint32_t i = 0; i < selects; ++i) {
    const uint32_t reg = i == 0 ? select_register(g, counter) : g.slice_select[i - 1] + g.select_offset + counter;
    const ListStatus s = list_.remove_perfcounter(map_, time_, aperture, reg);
    if (s != ListStatus::Ok) [[unlikely]] {
      list_status_ = s;
      result = PerfStatus::ListFailed;
    }
  }
  record_[group][counter] = 0;
  --programmed_count_;
  return result;
}

PerfStatus AdrenoA8xxPerfCounters::read(uint32_t group, uint32_t counter, uint64_t* value) {
  if (group >= perf::kGroupCount) [[unlikely]] return PerfStatus::BadGroup;
  const perf::PerfGroup& g = perf::kGroups[group];
  if (counter >= g.counters) [[unlikely]] return PerfStatus::BadCounter;
  AdrenoA8xxAperture::Scope scope(aperture_);
  if (!flush_perfcounters(scope, time_)) [[unlikely]] return PerfStatus::FlushTimeout;
  scope.clear();
  const uint32_t reg = g.counter + counter * 2;
  const uint32_t low = scope.read(reg);
  const uint32_t high = scope.read(reg + 1);
  *value = (uint64_t{high} << 32) | low;
  return PerfStatus::Ok;
}

uint32_t AdrenoA8xxPerfCounters::restore_after_power_up() {
  if (programmed_count_ == 0) return 0;
  uint32_t restored = 0;
  AdrenoA8xxAperture::Scope scope(aperture_);
  for (uint32_t group = 0; group < perf::kGroupCount; ++group) {
    const perf::PerfGroup& g = perf::kGroups[group];
    for (uint32_t counter = 0; counter < g.counters; ++counter) {
      if (record_[group][counter] == 0) continue;
      write_selects(scope, g, counter, record_[group][counter] - 1u);
      ++restored;
    }
  }
  scope.clear();
  scope.write(reg::gpu::kRbbmPerfctrCntl, 1);
  return restored;
}

Optional<uint32_t> AdrenoA8xxPerfCounters::programmed(uint32_t group, uint32_t counter) const {
  if (group >= perf::kGroupCount || counter >= kMaxCounters || record_[group][counter] == 0) return {};
  return uint32_t{record_[group][counter]} - 1u;
}

}  // namespace hardware::adreno_a8xx
