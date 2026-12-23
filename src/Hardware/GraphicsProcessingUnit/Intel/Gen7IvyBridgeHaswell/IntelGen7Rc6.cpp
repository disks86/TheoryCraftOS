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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Rc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemRc6;
using intel_mem::MemStatus;
using intel_mem::Rc6Counter;
using intel_mem::Rc6ForcedState;

intel_mem::Rc6Config IntelGen7Rc6::config_of(const Gen7Variant& variant, uint64_t power_context) {
  intel_mem::Rc6Config config;
  config.engines = engine_set(variant);
  config.power_context = variant.byt() ? power_context : 0;
  return config;
}

IntelGen7Rc6::IntelGen7Rc6(intel_mem::IntelMemUncore& uncore, const Gen7Variant& variant, uint64_t power_context)
    : uncore_(uncore), variant_(variant), rc6_(uncore, nullptr, config_of(variant, power_context)) {
  if (variant.byt()) {
    counters_[0] = {Rc6Counter::VlvRender, (uint64_t{1} << 40) - 1};
    counter_count_ = 1;
  } else {
    counters_[0] = {Rc6Counter::Rc6, 0xFFFFFFFFu};
    counters_[1] = {Rc6Counter::Rc6p, 0xFFFFFFFFu};
    counters_[2] = {Rc6Counter::Rc6pp, 0xFFFFFFFFu};
    counter_count_ = 3;
  }
}

uint32_t IntelGen7Rc6::control_value() const {
  if (variant_.byt()) return IntelMemRc6::kTimeoutMode | IntelMemRc6::kVlvParallelReset;
  return IntelMemRc6::kHwControl | IntelMemRc6::kEiMode | IntelMemRc6::kRc6Enable | (variant_.ivb() ? IntelMemRc6::kRc6pEnable : 0u);
}

Rc6ForcedState IntelGen7Rc6::park_target() const { return variant_.ivb() ? Rc6ForcedState::Rc6p : Rc6ForcedState::Rc6; }

MemStatus IntelGen7Rc6::enable() {
  enabled_ = false;
  parked_ = false;
  const MemStatus s = rc6_.enable();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  enabled_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rc6::disable() {
  enabled_ = false;
  parked_ = false;
  return rc6_.disable();
}

MemStatus IntelGen7Rc6::park() {
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (variant_.byt()) return MemStatus::Ok;
  const MemStatus s = rc6_.force(park_target());   // RC_CONTROL = bit 18, RC_STATE = target << 16
  if (s != MemStatus::Ok) [[unlikely]] return s;
  parked_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rc6::unpark() {
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (variant_.byt() || !parked_) return MemStatus::Ok;
  if (!uncore_.write32(reg::kGen6RcControl, control_value())) [[unlikely]] return MemStatus::NoWake;
  parked_ = false;
  return MemStatus::Ok;
}

void IntelGen7Rc6::set_cz_khz(uint32_t khz) {
  kernel::ScopedMutex lock(mutex_);
  cz_khz_ = khz;
}

MemStatus IntelGen7Rc6::sample_locked() {
  uint64_t raw[kMaxCounters] = {};
  for (uint32_t i = 0; i < counter_count_; ++i) {
    const MemStatus s = rc6_.read_counter(counters_[i].id, &raw[i]);
    if (s != MemStatus::Ok) [[unlikely]] return s;   // nothing taken from a partial sample
  }
  for (uint32_t i = 0; i < counter_count_; ++i) {
    Counter& c = counters_[i];
    if (c.based) c.ticks += (raw[i] - c.last) & c.mask;   // unsigned: a wrap since the last sample comes out right
    c.based = true;
    c.last = raw[i];
  }
  return MemStatus::Ok;
}

uint64_t IntelGen7Rc6::total_ns_locked() const {
  uint64_t ticks = 0;
  for (uint32_t i = 0; i < counter_count_; ++i) ticks += counters_[i].ticks;
  if (variant_.byt()) {
    const unsigned __int128 ns = static_cast<unsigned __int128>(ticks) * 1000000u / cz_khz_;
    return ns > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(ns);
  }
  return ticks * 1280;   // 1.28 us per count
}

MemStatus IntelGen7Rc6::residency_ns(uint64_t* ns) {
  kernel::ScopedMutex lock(mutex_);
  if (variant_.byt() && cz_khz_ == 0) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus s = sample_locked();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint64_t total = total_ns_locked();
  if (total > reported_ns_) reported_ns_ = total;
  *ns = reported_ns_;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rc6::suspend() {
  kernel::ScopedMutex lock(mutex_);
  MemStatus s = MemStatus::Ok;
  if (!variant_.byt() || cz_khz_ != 0) s = sample_locked();
  for (uint32_t i = 0; i < counter_count_; ++i) counters_[i].based = false;
  return s;
}

void IntelGen7Rc6::resume() {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < counter_count_; ++i) counters_[i].based = false;
}

}  // namespace hardware::intel_gen7
