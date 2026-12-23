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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr int32_t kMaxStep = 1 << 16;   // (the doubling never needs more than the ratio range)
// The PM events the step algorithm uses, delivered by the GT interrupt (15.3).
constexpr uint16_t kRpsEvents = intel_mem::kPmUpThreshold | intel_mem::kPmDownThreshold | intel_mem::kPmDownTimeout | intel_mem::kPmUpEiExpired;

// ceil(ns x hz / (10^9 x 16)), saturated to 32 bits.
uint32_t rps_units(uint64_t ns, uint64_t hz) {
  const unsigned __int128 product = static_cast<unsigned __int128>(ns) * hz;
  const unsigned __int128 divisor = static_cast<unsigned __int128>(1'000'000'000u) * 16u;
  const unsigned __int128 units = (product + divisor - 1) / divisor;
  return units > kAllOnes ? kAllOnes : static_cast<uint32_t>(units);
}

intel_mem::RpsConfig wave1_config(const intel_mem::GtClock& clock, bool guc_submission) {
  intel_mem::RpsConfig c;
  c.clock = clock;
  c.guc_submission = guc_submission;
  return c;
}

}  // namespace

XeLpRpsThresholds rps_thresholds(XeLpPowerMode mode, const intel_mem::GtClock& clock) {
  XeLpRpsThresholds t;
  if (!clock.valid()) [[unlikely]] return t;
  const uint64_t hz = clock.hz();
  const uint64_t up_us = rps::kUpEiUs[static_cast<uint32_t>(mode)];
  t.up_ei = rps_units(up_us * 1000, hz);
  t.up_threshold = rps_units(up_us * rps::kUpPercent * 10, hz);
  t.down_ei = rps_units(uint64_t{rps::kDownEiUs} * 1000, hz);
  t.down_threshold = rps_units(uint64_t{rps::kDownEiUs} * rps::kDownPercent * 10, hz);
  return t;
}

uint32_t pmintrmsk_value(uint32_t v, uint32_t soft_min, uint32_t soft_max, bool guc_submission) {
  uint32_t unmasked = rps::kRedirectToGuc;
  if (v < soft_max) unmasked |= rps::kUpEiExpired | rps::kUpThreshold;
  if (v > soft_min) unmasked |= rps::kUpEiExpired | rps::kDownThreshold | rps::kDownTimeout;
  if (guc_submission) unmasked |= rps::kAratExpired;
  return ~unmasked;
}

uint32_t interrupt_limits_value(uint32_t v, uint32_t soft_min, uint32_t soft_max) {
  uint32_t limits = soft_max << 23;
  if (v <= soft_min) limits |= soft_min << 14;
  return limits;
}

XeLpPowerMode next_power_mode(XeLpPowerMode from, uint32_t current, uint32_t v, const intel_mem::RpsLimits& limits, uint32_t soft_min,
                              uint32_t soft_max, bool interactive) {
  XeLpPowerMode mode = from;
  const bool rising = v > current, falling = v < current;
  switch (from) {
    case XeLpPowerMode::Low:
      if (v > limits.efficient + 1 && rising) mode = XeLpPowerMode::Between;
      break;
    case XeLpPowerMode::Between:
      if (v <= limits.efficient && falling) mode = XeLpPowerMode::Low;
      else if (v >= limits.rp0 && rising) mode = XeLpPowerMode::High;
      break;
    case XeLpPowerMode::High:
      if (v < (limits.rp1 + limits.rp0) / 2 && falling) mode = XeLpPowerMode::Between;
      break;
  }
  if (v <= soft_min) mode = XeLpPowerMode::Low;
  if (v >= soft_max) mode = XeLpPowerMode::High;
  if (interactive) mode = XeLpPowerMode::High;
  return mode;
}

IntelXeLpRps::IntelXeLpRps(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemPcode* pcode, intel_mem::IntelMemInterrupts* interrupts,
                           const XeLpIdentity& identity, const intel_mem::GtClock& clock, bool guc_submission)
    : uncore_(uncore),
      interrupts_(interrupts),
      clock_(clock),
      guc_submission_(guc_submission),
      local_memory_(features_of(identity).local_memory),
      wave1_(uncore, pcode, interrupts, wave1_config(clock, guc_submission)) {}

MemStatus IntelXeLpRps::write(uint32_t offset, uint32_t value) {
  if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

uint32_t IntelXeLpRps::clamp(int64_t ratio) const {
  const int64_t lo = soft_min_, hi = soft_max_;
  return static_cast<uint32_t>(ratio < lo ? lo : ratio > hi ? hi : ratio);
}

MemStatus IntelXeLpRps::read_limits() {
  kernel::ScopedMutex lock(mutex_);
  if (MemStatus s = wave1_.read_limits(); s != MemStatus::Ok) [[unlikely]] return s;
  const intel_mem::RpsLimits& l = wave1_.limits();
  if (l.rp0 == 0 || l.rpn > l.rp0) [[unlikely]] return MemStatus::Invalid;
  limits_ = l;
  // 15.3: the software limits start at the hardware limits, the boost frequency at the maximum, the idle one at the minimum.
  soft_min_ = l.rpn;
  soft_max_ = l.rp0;
  current_ = l.rpn;
  last_step_ = 0;
  have_limits_ = true;
  return MemStatus::Ok;
}

MemStatus IntelXeLpRps::program_ring_table() {
  if (local_memory_) [[unlikely]] return MemStatus::Unsupported;   // DG1: no shared LLC
  {
    kernel::ScopedMutex lock(mutex_);
    if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  }
  return wave1_.program_ring_frequencies(0);
}

MemStatus IntelXeLpRps::write_mode(XeLpPowerMode mode) {
  const XeLpRpsThresholds t = rps_thresholds(mode, clock_);
  MemStatus s = write(rps::kRpUpEi, t.up_ei);
  if (s == MemStatus::Ok) s = write(rps::kRpUpThreshold, t.up_threshold);
  if (s == MemStatus::Ok) s = write(rps::kRpDownEi, t.down_ei);
  if (s == MemStatus::Ok) s = write(rps::kRpDownThreshold, t.down_threshold);
  if (s == MemStatus::Ok) s = write(rps::kRpControl, rps::kRpControlValue);
  return s;
}

MemStatus IntelXeLpRps::request_locked(uint32_t ratio, bool force_mode) {
  const uint32_t v = clamp(ratio);
  // (enable: the mode starts low and is written whatever it becomes)
  const XeLpPowerMode from = force_mode ? XeLpPowerMode::Low : mode_;
  const XeLpPowerMode mode = next_power_mode(from, current_, v, limits_, soft_min_, soft_max_, interactive_);
  if (force_mode || !mode_written_ || mode != mode_) {
    if (MemStatus s = write_mode(mode); s != MemStatus::Ok) [[unlikely]] return s;
    mode_ = mode;
    mode_written_ = true;
  }
  if (MemStatus s = write(rps::kRpnSwReq, v << 23); s != MemStatus::Ok) [[unlikely]] return s;
  if (MemStatus s = write(rps::kRpInterruptLimits, interrupt_limits_value(v, soft_min_, soft_max_)); s != MemStatus::Ok) [[unlikely]] return s;
  if (MemStatus s = write(rps::kPmIntrMsk, pmintrmsk_value(v, soft_min_, soft_max_, guc_submission_)); s != MemStatus::Ok) [[unlikely]] return s;
  current_ = v;
  return MemStatus::Ok;
}

MemStatus IntelXeLpRps::enable() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  if (!clock_.valid()) [[unlikely]] return MemStatus::BadArgument;
  if (MemStatus s = write(rps::kRpIdleHysteresis, rps::kIdleHysteresis); s != MemStatus::Ok) [[unlikely]] return s;
  last_step_ = 0;
  if (MemStatus s = request_locked(soft_min_, true); s != MemStatus::Ok) [[unlikely]] return s;
  if (interrupts_ != nullptr) {
    if (MemStatus s = interrupts_->set_pm_events(kRpsEvents); s != MemStatus::Ok) [[unlikely]] return s;
  }
  enabled_ = true;
  return MemStatus::Ok;
}

MemStatus IntelXeLpRps::disable() {
  kernel::ScopedMutex lock(mutex_);
  enabled_ = false;
  mode_written_ = false;
  MemStatus s = MemStatus::Ok;
  if (interrupts_ != nullptr) s = interrupts_->set_pm_events(0);
  const MemStatus control = write(rps::kRpControl, 0);
  const uint32_t keep = rps::kRedirectToGuc | (guc_submission_ ? rps::kAratExpired : 0u);
  const MemStatus mask = write(rps::kPmIntrMsk, ~keep);
  if (s == MemStatus::Ok) s = control;
  if (s == MemStatus::Ok) s = mask;
  return s;
}

MemStatus IntelXeLpRps::request(uint32_t ratio) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  last_step_ = 0;
  return request_locked(ratio, false);
}

MemStatus IntelXeLpRps::on_events(uint16_t events) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  int64_t target = current_;
  int32_t step = 0;
  if (events & intel_mem::kPmUpThreshold) {
    if (current_ >= soft_max_) {
      step = 0;
    } else {
      step = last_step_ > 0 ? last_step_ * 2 : 1;
      step = step > kMaxStep ? kMaxStep : step;
    }
    target = int64_t{current_} + step;
  } else if (events & intel_mem::kPmDownTimeout) {
    target = current_ > limits_.efficient ? limits_.efficient : soft_min_;
  } else if (events & intel_mem::kPmDownThreshold) {
    if (current_ <= soft_min_) {
      step = 0;
    } else {
      step = last_step_ < 0 ? last_step_ * 2 : -1;
      step = step < -kMaxStep ? -kMaxStep : step;
    }
    target = int64_t{current_} + step;
  } else {
    return MemStatus::Ok;
  }
  last_step_ = step;
  return request_locked(clamp(target), false);
}

MemStatus IntelXeLpRps::boost() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  last_step_ = 0;
  return request_locked(soft_max_, false);
}

MemStatus IntelXeLpRps::idle() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  last_step_ = 0;
  return request_locked(soft_min_, false);
}

MemStatus IntelXeLpRps::set_soft_limits(uint32_t min, uint32_t max) {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  if (min > max || min < limits_.rpn || max > limits_.rp0) [[unlikely]] return MemStatus::BadArgument;
  soft_min_ = min;
  soft_max_ = max;
  if (!enabled_) {
    current_ = clamp(current_);
    return MemStatus::Ok;
  }
  last_step_ = 0;
  return request_locked(current_, false);
}

void IntelXeLpRps::set_interactive(bool interactive) {
  kernel::ScopedMutex lock(mutex_);
  interactive_ = interactive;
}

MemStatus IntelXeLpRps::actual(uint32_t* ratio) {
  if (ratio == nullptr) [[unlikely]] return MemStatus::BadArgument;
  uint32_t value = 0;
  if (!uncore_.read32(rps::kRpStat1, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  *ratio = (value >> 11) & 0x1FFu;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_xelp
